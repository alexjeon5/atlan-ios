// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "atlan/native_functions.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Host versions of two small functions the app's drawing code calls thousands of times per frame. They reproduce
// the app's results exactly and were written from a description of the behaviour, not from its code.
//
// Located through the embedder's signature file ("NAME symbol EXPORTED" lines) under the member names below, and
// verified against the guest's own functions before they are replaced. Both run inside the block loop.
namespace atlan::shell::draw {
// How an axis-aligned box lies against six planes (a, b, c, d each; a point is inside a plane when
// a*x + b*y + c*z + d >= 0): 0 when it is wholly outside one of them, 2 when it crosses one, 1 when it is inside
// all. The corners are given in any order. Single precision, each product and sum rounded on its own, in the order
// b*y, + a*x, + c*z, + d: the result is the app's for every input, NaN included.
[[nodiscard]] int box_against_planes(std::span<const float, 24> planes, std::array<float, 3> first,
                                     std::array<float, 3> second) noexcept;

// Member names: "cache_find" (the block with a given key in a cache's sorted block table) and "box_in_view"
// (box_against_planes on one of the view's three plane sets).
[[nodiscard]] std::vector<NativeSet> draw_helper_sets();
}
