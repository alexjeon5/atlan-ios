// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "atlan/native_functions.hpp"
#include <cstdint>
#include <optional>
#include <vector>

// Loops of the app that only move bytes, run by the host instead of one guest instruction at a time: the pixel copy
// behind every menu and settings screen (two full-screen images per screen, some 58 million guest instructions),
// and three passes over the traffic pattern tables at start-up (some 30 million).
//
// Each is an instruction member (NativeSet::instructions): the located address is the first instruction of the
// loop, a load. Its service runs as many iterations as it can account for exactly - the registers, the bytes read
// and the bytes written are the guest's after the same number of iterations - and then performs that load, so the
// guest's own loop test runs next and ends the loop, or goes on with the iteration the host left alone (an
// address that does not translate, a pixel format the host does not take).
//
// The host code depends on the loop's exact shape: which registers and stack slots hold what. The signature in the
// embedder's file therefore spans the whole loop, and a build whose loop differs in one byte keeps its own code.
// The host versions were written from a description of what the loops do, not from their code.
namespace atlan::shell::loops {
// One source pixel as the app's reader delivers it, for 16, 24 or 32 bits per pixel; nullopt for another depth.
// 24 bits: opaque but for the colour key (255, 0, 255). 16 bits (5-6-5): the same for the key's 16-bit form.
struct Pixel {
    std::uint8_t red{}, green{}, blue{}, alpha{};
    friend bool operator==(const Pixel&, const Pixel&) = default;
};
[[nodiscard]] std::optional<Pixel> read_pixel(const std::uint8_t* bytes, std::uint32_t bits_per_pixel) noexcept;
// The class (four values and "none") of one traffic pattern byte; `coarse` selects the wider bands.
struct PatternClasses {
    std::uint8_t first{}, second{}, third{}, fourth{}, none{};
};
[[nodiscard]] std::uint8_t pattern_class(std::uint8_t value, bool coarse, const PatternClasses& classes) noexcept;

// Member names: "pixel_row_loop", "pattern_scale_loop", "pattern_scale_loop_2", "pattern_class_loop",
// "index_offset_loop", "vertex_copy_loop" (the two loops that take most of the road polygon merge).
[[nodiscard]] std::vector<NativeSet> hot_loop_sets();
}
