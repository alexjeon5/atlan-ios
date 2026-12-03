// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell/android_inflate.hpp"
#include <utility>

namespace atlan::shell::android {
namespace {
Container container_for(std::string_view kind) {
    if (kind == "LinearLayout" || kind == "RadioGroup") return Container::linear;
    if (kind == "RelativeLayout") return Container::relative;
    if (kind == "FrameLayout" || kind == "ViewFlipper" || kind == "ViewAnimator" || kind == "ScrollView" || kind == "merge")
        return Container::frame;
    // A custom view (a class name with a package) holds what it inflates into itself.
    if (kind.find('.') != std::string_view::npos) return Container::frame;
    return Container::none;
}

float to_dp(const Value& value, const Device& device) {
    if (value.type == ValueType::dimension) {
        Unit unit{};
        const float number = dimension(value.data, unit);
        switch (unit) {
        case Unit::px: return number * 160.0f / static_cast<float>(device.density ? device.density : 160);
        case Unit::pt: return number * 160.0f / 72.0f;
        case Unit::in: return number * 160.0f;
        case Unit::mm: return number * 160.0f / 25.4f;
        default: return number;  // dp, sp
        }
    }
    if (value.is_int()) return static_cast<float>(static_cast<std::int32_t>(value.data));
    return 0;
}
}

float dimension_dp(const XmlElement& element, std::string_view name, const ResourceTable& resources, const Device& device, float fallback) {
    const auto* a = element.attribute(name);
    if (!a) return fallback;
    const Value value = resources.resolve(a->value, device);
    if (value.type != ValueType::dimension && !value.is_int()) return fallback;
    return to_dp(value, device);
}

std::uint32_t integer(const XmlElement& element, std::string_view name, const ResourceTable& resources, const Device& device, std::uint32_t fallback) {
    const auto* a = element.attribute(name);
    if (!a) return fallback;
    const Value value = resources.resolve(a->value, device);
    return value.is_int() ? value.data : fallback;
}

std::unique_ptr<View> inflate(const XmlElement& element, const ResourceTable& resources, const Device& device, const Decorate& decorate) {
    auto view = std::make_unique<View>();
    view->kind = element.name;
    view->container = container_for(element.name);
    if (const auto* id = element.attribute("id"); id && id->value.type == ValueType::reference) view->id = id->value.data;
    auto size = [&](std::string_view name) {
        const auto* a = element.attribute(name);
        if (!a) return View::wrap_content;
        const Value value = resources.resolve(a->value, device);
        if (value.is_int()) {
            const auto n = static_cast<std::int32_t>(value.data);
            if (n == -1) return View::match_parent;  // fill_parent / match_parent
            if (n == -2) return View::wrap_content;
        }
        return to_dp(value, device);
    };
    view->width = size("layout_width");
    view->height = size("layout_height");
    const float margin = dimension_dp(element, "layout_margin", resources, device, 0);
    view->margin_left = dimension_dp(element, "layout_marginLeft", resources, device, dimension_dp(element, "layout_marginStart", resources, device, margin));
    view->margin_right = dimension_dp(element, "layout_marginRight", resources, device, dimension_dp(element, "layout_marginEnd", resources, device, margin));
    view->margin_top = dimension_dp(element, "layout_marginTop", resources, device, margin);
    view->margin_bottom = dimension_dp(element, "layout_marginBottom", resources, device, margin);
    const float padding = dimension_dp(element, "padding", resources, device, 0);
    view->padding_left = dimension_dp(element, "paddingLeft", resources, device, padding);
    view->padding_right = dimension_dp(element, "paddingRight", resources, device, padding);
    view->padding_top = dimension_dp(element, "paddingTop", resources, device, padding);
    view->padding_bottom = dimension_dp(element, "paddingBottom", resources, device, padding);
    view->gravity = static_cast<int>(integer(element, "gravity", resources, device, 0));
    if (element.attribute("layout_gravity")) view->layout_gravity = static_cast<int>(integer(element, "layout_gravity", resources, device, 0));
    if (const auto* w = element.attribute("layout_weight"); w && w->value.type == ValueType::floating) view->weight = floating(w->value.data);
    view->vertical = integer(element, "orientation", resources, device, 0) == 1;
    switch (integer(element, "visibility", resources, device, 0)) {
    case 1: view->visibility = Visibility::invisible; break;
    case 2: view->visibility = Visibility::gone; break;
    default: break;
    }
    static const std::pair<const char*, Rule> anchors[] = {
        {"layout_toLeftOf", Rule::left_of}, {"layout_toRightOf", Rule::right_of}, {"layout_above", Rule::above},
        {"layout_below", Rule::below}, {"layout_alignLeft", Rule::align_left}, {"layout_alignRight", Rule::align_right},
        {"layout_alignTop", Rule::align_top}, {"layout_alignBottom", Rule::align_bottom},
        {"layout_toStartOf", Rule::left_of}, {"layout_toEndOf", Rule::right_of},
    };
    for (const auto& [name, rule] : anchors)
        if (const auto* a = element.attribute(name); a && a->value.type == ValueType::reference) view->rules[rule] = a->value.data;
    static const std::pair<const char*, Rule> flags[] = {
        {"layout_alignParentLeft", Rule::align_parent_left}, {"layout_alignParentRight", Rule::align_parent_right},
        {"layout_alignParentTop", Rule::align_parent_top}, {"layout_alignParentBottom", Rule::align_parent_bottom},
        {"layout_alignParentStart", Rule::align_parent_left}, {"layout_alignParentEnd", Rule::align_parent_right},
        {"layout_centerInParent", Rule::center_in_parent}, {"layout_centerHorizontal", Rule::center_horizontal},
        {"layout_centerVertical", Rule::center_vertical},
    };
    for (const auto& [name, rule] : flags)
        if (integer(element, name, resources, device, 0) != 0) view->rules[rule] = 1;
    for (const auto& child : element.children) view->children.push_back(inflate(child, resources, device, decorate));
    if (decorate) decorate(*view, element);
    return view;
}
}
