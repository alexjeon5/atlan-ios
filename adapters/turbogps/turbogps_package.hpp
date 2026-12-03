// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "adapters/atlan/app_package.hpp"
#include "shell/android_resources.hpp"
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Turbo GPS, the GPS screen of the car units the navigation app was made for, as the user's own copy of it: the
// unit's SD card keeps it as App/TurboGPS.dat beside the ATLAN folder (the same encoded APK as ATLAN/APP/atlan.dat).
// Nothing of it ships with this app; its layouts, pictures and words are read from that file when the screen opens.
namespace atlan::turbogps {

// The package file in these folders: each folder's App/TurboGPS.dat, its TurboGPS.dat, and the same beside it (a
// folder may be the ATLAN folder itself, whose parent is the SD card's root). Empty when there is none.
std::string find_package(const std::vector<std::string>& folders);

// A drawable resource as the Android framework would build it, reduced to what the screen uses.
struct Drawable {
    enum class Kind { none, bitmap, color, animation, selector };
    Kind kind{Kind::none};
    std::vector<std::byte> image;  // bitmap: the PNG (or other image) file
    std::uint16_t density{160};    // bitmap: the density it was made for
    std::uint32_t argb{};          // color
    struct Frame { std::shared_ptr<const Drawable> drawable; int duration_ms{}; };
    std::vector<Frame> frames;     // animation (animation-list)
    bool oneshot{};
    struct State {  // selector item: each state -1 (any), 0 (must be off) or 1 (must be on)
        int pressed{-1}, enabled{-1}, selected{-1}, checked{-1}, focused{-1};
        std::shared_ptr<const Drawable> drawable;
    };
    std::vector<State> states;
};

class Package {
public:
    // Throws std::runtime_error naming what is wrong.
    static std::unique_ptr<Package> open(const std::string& path);

    [[nodiscard]] const shell::android::ResourceTable& resources() const { return resources_; }
    [[nodiscard]] const shell::android::Device& device() const { return device_; }
    [[nodiscard]] const std::string& version() const { return files_.version; }
    // A layout or other XML file by resource id or "type/name". Throws when it is missing.
    [[nodiscard]] shell::android::XmlElement xml(std::uint32_t id) const;
    [[nodiscard]] shell::android::XmlElement xml(std::string_view type_and_name) const;
    // A drawable by resource id (cached); nullptr when there is none.
    [[nodiscard]] std::shared_ptr<const Drawable> drawable(std::uint32_t id) const;
    // A drawable attribute value (a reference, or a colour given inline).
    [[nodiscard]] std::shared_ptr<const Drawable> drawable(const shell::android::Value& value) const;
    // A string resource's text, or the value's own text.
    [[nodiscard]] std::string text(const shell::android::Value& value) const;
    // A file of the package (e.g. res/raw/touchok.wav).
    [[nodiscard]] std::optional<std::vector<std::byte>> file(std::string_view name) const;
    // Resource id of "type/name", 0 when the package has none.
    [[nodiscard]] std::uint32_t id(std::string_view type_and_name) const;

private:
    Package() = default;
    std::shared_ptr<const Drawable> build(const shell::android::Value& value, int depth) const;
    shell::PackageFiles files_;
    shell::android::ResourceTable resources_;
    shell::android::Device device_;
    mutable std::map<std::uint32_t, std::shared_ptr<const Drawable>> cache_;
};
}
