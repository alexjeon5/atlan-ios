// SPDX-License-Identifier: GPL-2.0-or-later
// Runs the ADAS app's lane departure library (adapters/adas) on frames and prints what it reports and what each frame
// costs. Frames come from a raw file of 704 x 480 luma frames, or a synthetic straight road on which the car first
// drives centred (for the auto calibration) and then weaves across both lane lines.
#include "adapters/adas/lane_departure.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {
constexpr int W = atlan::adas::lane_frame_width, H = atlan::adas::lane_frame_height;

// Horizon at y = 200, vanishing point (352, 200); `offset` moves the lane lines at the bottom (the car's lateral place).
std::vector<std::uint8_t> road(int index, double offset, std::mt19937& rng) {
    std::vector<std::uint8_t> frame(W * H);
    std::normal_distribution<double> noise(0, 6);
    constexpr double vx = 352, vy = 200;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            double v = y < vy ? 160 - 0.1 * y : 85 + 0.04 * (y - vy);
            if (y > vy + 4) {
                const double t = (y - vy) / (H - vy), half = 2 + 10 * t;
                const double left = vx + (60 + offset - vx) * t * 1.15, right = vx + (650 + offset - vx) * t * 1.15;
                const bool dash = std::fmod(std::log(1 + 30 * t) * 6 + index * 0.35, 2.0) < 1.0;
                if (std::abs(x - left) < half || (dash && std::abs(x - right) < half)) v = 215;
            }
            frame[static_cast<std::size_t>(y * W + x)] = static_cast<std::uint8_t>(std::clamp(v + noise(rng), 0.0, 255.0));
        }
    return frame;
}
}

int main(int argc, char* argv[]) {
    if (argc < 2 || std::string_view(argv[1]) == "--help") {
        std::cout << "atlan-adas-lane <ADAS package (.dat or .apk)> [--frames N] [--raw FILE]\n";
        return argc < 2 ? 1 : 0;
    }
    try {
        int frames = 340;
        std::string raw;
        for (int i = 2; i + 1 < argc; i += 2) {
            const std::string_view arg = argv[i];
            if (arg == "--frames") frames = std::stoi(argv[i + 1]);
            else if (arg == "--raw") raw = argv[i + 1];
            else throw std::invalid_argument("unknown option");
        }
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) throw std::runtime_error("cannot open the package");
        std::vector<char> chars((std::istreambuf_iterator<char>(input)), {});
        std::vector<std::byte> package(chars.size());
        std::transform(chars.begin(), chars.end(), package.begin(), [](char c) { return std::byte(static_cast<unsigned char>(c)); });
        atlan::adas::LaneDeparture lanes(package);
        std::ifstream raw_input;
        if (!raw.empty()) {
            raw_input.open(raw, std::ios::binary);
            if (!raw_input) throw std::runtime_error("cannot open the raw frames");
        }
        std::mt19937 rng(7);
        std::vector<std::uint64_t> costs;
        int left = 0, right = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < frames; ++i) {
            std::vector<std::uint8_t> frame(W * H);
            if (raw_input.is_open()) {
                if (!raw_input.read(reinterpret_cast<char*>(frame.data()), static_cast<std::streamsize>(frame.size()))) break;
            } else {
                frame = road(i, i < 90 ? 0.0 : 330 * std::sin((i - 90) / 25.0), rng);
            }
            const auto result = lanes.process(frame);
            costs.push_back(result.guest_instructions);
            const auto alarm = atlan::adas::lane_alarm(result);
            if (alarm == atlan::adas::LaneAlarm::left) ++left;
            if (alarm == atlan::adas::LaneAlarm::right) ++right;
            if (alarm != atlan::adas::LaneAlarm::none || i % 20 == 0)
                std::cout << "frame " << i << " status=" << result.status << " warning=" << result.warning
                          << " angles=" << result.left_angle << ',' << result.right_angle << " calibrated="
                          << result.calibrated_x << ',' << result.calibrated_y << " instructions=" << result.guest_instructions
                          << (alarm == atlan::adas::LaneAlarm::left ? " LEFT" : alarm == atlan::adas::LaneAlarm::right ? " RIGHT" : "") << '\n';
        }
        const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (costs.empty()) throw std::runtime_error("no frames");
        auto sorted = costs;
        std::sort(sorted.begin(), sorted.end());
        std::cout << "frames=" << costs.size() << " alarms left=" << left << " right=" << right
                  << " instructions median=" << sorted[sorted.size() / 2] << " p90=" << sorted[sorted.size() * 9 / 10]
                  << " max=" << sorted.back() << " host ms/frame=" << 1000 * seconds / static_cast<double>(costs.size()) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
