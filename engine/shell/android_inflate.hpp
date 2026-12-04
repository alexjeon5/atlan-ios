// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "shell/android_layout.hpp"
#include "shell/android_resources.hpp"
#include <functional>
#include <memory>

// A layout file's element tree as views to measure (shell/android_layout.hpp): sizes, margins, padding, gravity,
// weights, RelativeLayout rules, visibility and ids are read from the attributes; everything else stays with the
// embedder, which `decorate` gives every view together with its element (to set its content size, its own object,
// or to replace its children, e.g. for a custom view that inflates its own layout).
namespace atlan::shell::android {
using Decorate = std::function<void(View& view, const XmlElement& element)>;

std::unique_ptr<View> inflate(const XmlElement& element, const ResourceTable& resources, const Device& device, const Decorate& decorate);

// A dimension attribute in dp (sp count as dp, px are scaled from the baseline density); `fallback` when absent.
float dimension_dp(const XmlElement& element, std::string_view name, const ResourceTable& resources, const Device& device, float fallback);
// An integer, flag or boolean attribute (references resolved); `fallback` when absent.
std::uint32_t integer(const XmlElement& element, std::string_view name, const ResourceTable& resources, const Device& device, std::uint32_t fallback);
}
