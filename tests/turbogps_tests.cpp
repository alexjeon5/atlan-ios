// SPDX-License-Identifier: GPL-2.0-or-later
// Turbo GPS: the original screen code's calculations, and where the package is looked for.
#include "adapters/turbogps/turbogps_logic.hpp"
#include "adapters/turbogps/turbogps_package.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
using namespace atlan::turbogps;
namespace fs = std::filesystem;
unsigned checks{};
void check(bool result, const char* message) {
    ++checks;
    if (!result) throw std::runtime_error(message);
}

void logic() {
    check(speed_to_angle(0) == 270.0f && speed_to_angle(60) == 360.0f, "the needle up to 60 km/h");
    check(speed_to_angle(100) == 405.0f && speed_to_angle(140) == 450.0f, "the needle up to 140 km/h");
    check(speed_to_angle(200) == 495.0f, "the needle above 140 km/h");
    check(std::fabs(transform_speed(10, true) - 36) < 1e-9 && std::fabs(transform_speed(10, false) - 36 / 1.609) < 1e-9, "km/h and mph");
    check(level_value() == 4, "the level is always 4");
    check(distance_text(45, false) == "450m" && distance_text(100, false) == "1000m", "metres up to 1000");
    check(distance_text(101, false) == "1.01km" && distance_text(1234, true) == "12.34km", "kilometres above 1000 m");
    check(distance_text(-1, true).empty() && distance_text(-1, false) == "-10m", "a camera without a distance");
    check(point_two(3.14159f) == "3.14", "two decimals");
    check(gps_state(3, 0) == 5 && gps_state(2, 0) == 0 && gps_state(0, 1) == 1, "the GPS picture state");
    check(hdop_lcode_text(0, 0).empty(), "nothing to show");
    check(hdop_lcode_text(1.25f, 5932731375LL) == "HDOP : 1.2  LCODE : 5932731375", "the HDOP and LCODE line");
    check(safe_info_memory_index(-5) == 0 && safe_info_memory_index(50) == 12 && safe_info_memory_index(400) == 25, "the memory gauge");
    check(safe_info_file_index(102) == 25, "the file gauge");
}

void finding(const fs::path& scratch) {
    const fs::path card = scratch / "card", atlan = card / "ATLAN";
    fs::create_directories(atlan / "APP");
    check(find_package({atlan.string()}).empty(), "no package");
    fs::create_directories(card / "app");
    std::ofstream(card / "app" / "turbogps.DAT") << "x";
    check(find_package({atlan.string()}) == (card / "app" / "turbogps.DAT").string(), "beside the ATLAN folder, in any case");
    std::ofstream(atlan / "TurboGPS.dat") << "y";
    check(find_package({atlan.string()}) == (atlan / "TurboGPS.dat").string(), "inside the folder first");
    check(find_package({"", (scratch / "missing").string()}).empty(), "missing folders");
    bool threw = false;
    try { (void)Package::open((atlan / "TurboGPS.dat").string()); } catch (const std::runtime_error&) { threw = true; }
    check(threw, "a file that is no package is refused");
}
}

int main() {
    const fs::path scratch = fs::temp_directory_path() / ("atlan-turbogps-tests-" + std::to_string(::getpid()));
    try {
        logic();
        finding(scratch);
        fs::remove_all(scratch);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        fs::remove_all(scratch);
        return 1;
    }
    std::cout << "turbogps checks passed: " << checks << '\n';
    return 0;
}
