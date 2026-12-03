// SPDX-License-Identifier: GPL-2.0-or-later
#include "adapters/turbogps/turbogps_logic.hpp"
#include <cstdio>

namespace atlan::turbogps {
float speed_to_angle(int speed) {
    const float s = static_cast<float>(speed);
    if (s <= 60.0f) return s * 1.5f + 270.0f;
    if (s <= 140.0f) return 90.0f + (s - 60.0f) * 1.125f + 270.0f;
    return 180.0f + (s - 140.0f) * 0.75f + 270.0f;
}

double transform_speed(double metres_per_second, bool metric) {
    const double kmh = metres_per_second * 3.6;
    return metric ? kmh : kmh / 1.609;
}

int level_value() {
    // if (0 < 7) level = 1; ... then the shared exit sets level = 4 before returning.
    return 4;
}

std::string point_two(float value) {
    char text[32];
    std::snprintf(text, sizeof text, "%.2f", static_cast<double>(value));
    return text;
}

std::string distance_text(std::int32_t param, bool camera) {
    if (param * 10 > 1000) return point_two(static_cast<float>(param) / 100.0f) + "km";
    if (camera && param == -1) return {};
    return std::to_string(param * 10) + "m";
}

int gps_state(int satellites_in_use, int fine_gpx_state) { return satellites_in_use > 2 ? 5 : fine_gpx_state; }

std::string hdop_lcode_text(float hdop, std::int64_t lcode) {
    if (hdop == 0.0f && lcode == 0) return {};
    char text[64];
    std::snprintf(text, sizeof text, "%.1f", static_cast<double>(hdop));
    return std::string("HDOP : ") + text + "  LCODE : " + std::to_string(lcode);
}

int safe_info_memory_index(int sdi_memory) {
    if (sdi_memory < 0) sdi_memory = 0;
    if (sdi_memory > 100) sdi_memory = 100;
    return sdi_memory / 4;
}

int safe_info_file_index(int sdi_file) { return sdi_file / 4; }
}
