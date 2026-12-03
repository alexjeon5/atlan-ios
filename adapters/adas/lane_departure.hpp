// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

// Lane departure warning from the FineDrive ADAS app's own ARM32 library, run in a guest runtime of its own (separate
// from the navigation session, so a caller can give it its own thread). The library is taken out of the user's ADAS
// package on every start; nothing of it is part of this repository.
namespace atlan::adas {
// The original unit's front camera: 704 x 480 luma, row-major, no padding.
inline constexpr int lane_frame_width = 704, lane_frame_height = 480;

struct LaneResult {
    int status{};    // 2 while auto-calibrating, 1 once lanes are tracked
    int warning{};   // 1 left departure, 2 right departure (one frame each); bits 0x10/0x20 mark a crossing in progress
    int left_angle{}, right_angle{};  // lane line angles in degrees, 0 when a line is not found
    int calibrated_x{}, calibrated_y{};  // vanishing point the calibration settled on (160 x 120 grid), 0 before
    std::uint64_t guest_instructions{};  // cost of the call
};

enum class LaneAlarm : std::uint8_t { none, left, right };
[[nodiscard]] LaneAlarm lane_alarm(const LaneResult& result) noexcept;

class LaneDeparture {
public:
    // `package` is the ADAS app's package file (its .dat or APK). Throws std::runtime_error naming what is wrong.
    explicit LaneDeparture(std::span<const std::byte> package);
    ~LaneDeparture();
    LaneDeparture(const LaneDeparture&) = delete;
    LaneDeparture& operator=(const LaneDeparture&) = delete;
    // One frame of lane_frame_width x lane_frame_height luma. The warning angles are the app's sensitivity settings
    // (its defaults). Throws std::runtime_error when the guest stops. One calling thread at a time.
    LaneResult process(std::span<const std::uint8_t> luma, int left_warning_angle = 65, int right_warning_angle = 115);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The ADAS package of a data set: App/ADAS.dat beside the ATLAN folder (names in any case). Empty when there is none.
[[nodiscard]] std::string find_package(const std::string& data_root);
}
