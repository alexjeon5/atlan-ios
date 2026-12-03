// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>

// The calculations of Turbo GPS's own screen code (its MainFragment), carried over unchanged so the port draws what
// the original draws: the needle angle, the speed in the display unit, the distance texts of the turn and camera
// boxes, which GPS picture shows, and the HDOP/LCODE line.
namespace atlan::turbogps {

// MainFragment.speedToAngle: degrees the needle picture turns for a speed (the dial is not linear: 1.5 degrees per
// km/h up to 60, 1.125 up to 140, 0.75 above).
float speed_to_angle(int speed);

// MainFragment.transformSpeed: m/s to km/h (metric) or mph.
double transform_speed(double metres_per_second, bool metric);

// MainFragment.getLevelValue as compiled: its counter is always 0, so it always ends at level 4.
int level_value();

// The distance under the turn and camera pictures: Atlan's param is in units of 10 m. Above 1000 m "%.2fkm" of the
// param / 100, else the metres and "m". Empty for the camera box's "no distance" (-1).
std::string distance_text(std::int32_t param, bool camera);

// MainFragment.makeStringPointTwo: "%.2f".
std::string point_two(float value);

// The GPS state picture (MainFragment.changeGpsAniType): 5 = fix (speed dial shown) with more than two satellites
// in use, otherwise the shared "finegpxstate" value (0 = searching, the only value the units' other apps set here).
int gps_state(int satellites_in_use, int fine_gpx_state);

// MainFragment$8: the "HDOP : %.1f  LCODE : n" line, or empty when both are 0 (the original then leaves the line).
std::string hdop_lcode_text(float hdop, std::int64_t lcode);

// MainFragment.getSafeInfoMemory / getSafeInfoFile: the picture index (0..25) of the safety-data gauges from the
// shared values "sdimemory" (percent, clamped to 0..100) and "sdifile".
int safe_info_memory_index(int sdi_memory);
int safe_info_file_index(int sdi_file);
}
