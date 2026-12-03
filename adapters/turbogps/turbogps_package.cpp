// SPDX-License-Identifier: GPL-2.0-or-later
#include "adapters/turbogps/turbogps_package.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace atlan::turbogps {
namespace {
namespace fs = std::filesystem;
using shell::android::Value;
using shell::android::ValueType;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// A child of `folder` whose name matches `name` in any case.
std::optional<fs::path> child_named(const fs::path& folder, std::string_view name) {
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(folder, error))
        if (lower(entry.path().filename().string()) == lower(std::string(name))) return entry.path();
    return std::nullopt;
}

int state_flag(const shell::android::XmlElement& item, std::string_view name) {
    const auto* a = item.attribute(name);
    if (!a) return -1;
    return a->value.data != 0 ? 1 : 0;
}
}

std::string find_package(const std::vector<std::string>& folders) {
    for (const auto& folder : folders) {
        if (folder.empty()) continue;
        const fs::path base(folder);
        for (const fs::path& place : {base, base.parent_path()}) {
            if (auto app = child_named(place, "App"))
                if (auto dat = child_named(*app, "TurboGPS.dat")) return dat->string();
            if (auto dat = child_named(place, "TurboGPS.dat")) return dat->string();
        }
    }
    return {};
}

std::unique_ptr<Package> Package::open(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path);
    const std::vector<char> raw((std::istreambuf_iterator<char>(in)), {});
    std::unique_ptr<Package> package(new Package());
    package->files_ = shell::open_package_files(std::span<const std::byte>(reinterpret_cast<const std::byte*>(raw.data()), raw.size()));
    const auto table = shell::package_file(package->files_, "resources.arsc");
    if (!table) throw std::runtime_error(path + " has no resources");
    package->resources_ = shell::android::ResourceTable::parse(*table);
    // The units have 800 x 480 screens at the baseline density; pictures for higher densities are taken when present.
    package->device_.density = 320;
    package->device_.width_dp = 800;
    package->device_.height_dp = 480;
    return package;
}

shell::android::XmlElement Package::xml(std::uint32_t id) const {
    const auto* entry = resources_.find(id, device_);
    if (!entry) throw std::runtime_error("no resource " + std::to_string(id));
    const Value value = resources_.resolve(entry->value, device_);
    const auto bytes = file(value.string);
    if (!bytes) throw std::runtime_error("no file " + value.string);
    return shell::android::parse_xml(*bytes);
}

shell::android::XmlElement Package::xml(std::string_view type_and_name) const {
    const auto found = resources_.id(type_and_name);
    if (!found) throw std::runtime_error("no resource " + std::string(type_and_name));
    return xml(*found);
}

std::optional<std::vector<std::byte>> Package::file(std::string_view name) const { return shell::package_file(files_, name); }

std::uint32_t Package::id(std::string_view type_and_name) const { return resources_.id(type_and_name).value_or(0); }

std::string Package::text(const Value& value) const {
    const Value resolved = resources_.resolve(value, device_);
    return resolved.string;
}

std::shared_ptr<const Drawable> Package::drawable(std::uint32_t id) const {
    if (id == 0) return nullptr;
    if (const auto found = cache_.find(id); found != cache_.end()) return found->second;
    Value reference;
    reference.type = ValueType::reference;
    reference.data = id;
    auto built = build(reference, 0);
    cache_[id] = built;
    return built;
}

std::shared_ptr<const Drawable> Package::drawable(const Value& value) const {
    if (value.type == ValueType::reference) return drawable(value.data);
    return build(value, 0);
}

std::shared_ptr<const Drawable> Package::build(const Value& value, int depth) const {
    if (depth > 8) return nullptr;
    auto out = std::make_shared<Drawable>();
    std::uint16_t density = 160;
    Value resolved = value;
    if (value.type == ValueType::reference) {
        density = resources_.density_of(value.data, device_);
        resolved = resources_.resolve(value, device_);
    }
    if (resolved.is_color()) {
        out->kind = Drawable::Kind::color;
        out->argb = shell::android::argb(resolved);
        return out;
    }
    if (resolved.type != ValueType::string || resolved.string.empty()) return nullptr;
    const std::string& path = resolved.string;
    if (!path.ends_with(".xml")) {
        auto bytes = file(path);
        if (!bytes) return nullptr;
        out->kind = Drawable::Kind::bitmap;
        out->image = std::move(*bytes);
        out->density = density == 0 || density == 0xffff ? 160 : density;
        return out;
    }
    const auto bytes = file(path);
    if (!bytes) return nullptr;
    const auto root = shell::android::parse_xml(*bytes);
    auto item_drawable = [&](const shell::android::XmlElement& item) -> std::shared_ptr<const Drawable> {
        const auto* d = item.attribute("drawable");
        if (!d) return nullptr;
        return d->value.type == ValueType::reference ? drawable(d->value.data) : build(d->value, depth + 1);
    };
    if (root.name == "animation-list") {
        out->kind = Drawable::Kind::animation;
        if (const auto* oneshot = root.attribute("oneshot")) out->oneshot = oneshot->value.data != 0;
        for (const auto& item : root.children) {
            if (item.name != "item") continue;
            const auto* duration = item.attribute("duration");
            out->frames.push_back({item_drawable(item), duration ? static_cast<int>(duration->value.data) : 0});
        }
        return out;
    }
    if (root.name == "selector") {
        out->kind = Drawable::Kind::selector;
        for (const auto& item : root.children) {
            if (item.name != "item") continue;
            Drawable::State state;
            state.pressed = state_flag(item, "state_pressed");
            state.enabled = state_flag(item, "state_enabled");
            state.selected = state_flag(item, "state_selected");
            state.checked = state_flag(item, "state_checked");
            state.focused = state_flag(item, "state_focused");
            state.drawable = item_drawable(item);
            out->states.push_back(std::move(state));
        }
        return out;
    }
    if (root.name == "bitmap" || root.name == "nine-patch") {
        if (const auto* src = root.attribute("src")) return src->value.type == ValueType::reference ? drawable(src->value.data) : nullptr;
    }
    return nullptr;  // shapes, layer lists and the like are not used by the screen
}
}
