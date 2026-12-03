// SPDX-License-Identifier: GPL-2.0-or-later
// atlan-session LIBRARY DATA_ROOT [GL_TRACE_FILE] — runs the guest session headless with a GL call recorder.
// LIBRARY is an ARM32 .so, an APK or an encoded atlan.dat; "" runs the package found in DATA_ROOT/ATLAN.
#include "atlan/gl_context.hpp"
#include "atlan/gl_recorder.hpp"
#include "atlan/gl_margin.hpp"
#include "shell/session.hpp"
#include "adapters/atlan/atlan_adapter.hpp"
#include "preview_sink.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#if ATLAN_HAVE_GLES
#include "egl_host.hpp"
#include "gles_backend.hpp"
#endif

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: atlan-session LIBRARY DATA_ROOT [GL_TRACE_FILE [--sources]]\n"; return 2; }
    std::FILE* trace = argc > 3 ? std::fopen(argv[3], "w") : nullptr;
    atlan::RecordingGlBackend recorder(trace ? trace : stderr, argc > 4);
    atlan::LoggingGlSink sink(trace ? trace : stderr);
    // ATLAN_PREVIEW=DIR: also write a rough software picture of every ATLAN_PREVIEW_EVERY-th frame (default 1) as
    // DIR/frame_NNNNN.ppm, ATLAN_PREVIEW_SIZE=WxH pixels (default 800x480). See preview_sink.hpp for what it shows.
    unsigned preview_width = 800, preview_height = 480;
    if (const char* size = std::getenv("ATLAN_PREVIEW_SIZE")) std::sscanf(size, "%ux%u", &preview_width, &preview_height);
    const char* preview_directory = std::getenv("ATLAN_PREVIEW");
    const char* preview_every = std::getenv("ATLAN_PREVIEW_EVERY");
    atlan::tools::PreviewGlSink preview(preview_width, preview_height, preview_directory ? preview_directory : "",
                                        preview_every ? static_cast<std::uint32_t>(std::atoi(preview_every)) : 1, &sink);
    atlan::GlContext context(preview_directory ? static_cast<atlan::GlSink&>(preview) : static_cast<atlan::GlSink&>(sink));
    context.set_log([](const std::string& line) { std::cout << "gl: " << line << std::endl; });
    const bool raw = std::getenv("ATLAN_RAW_GL") != nullptr;
    atlan::shell::SessionConfig config;
    atlan::shell::AtlanAdapter::Config adapter_config;
    adapter_config.exhaustive_native_checks = std::getenv("ATLAN_NATIVE_CHECK_ALL") != nullptr;  // slow; new app builds
    // ATLAN_LOG_MESSAGES=1: print every message the app sends to the other apps of its car unit, with its data as text.
    if (std::getenv("ATLAN_LOG_MESSAGES")) {
        adapter_config.on_message = [](std::uint32_t id, std::int32_t param, const std::vector<std::uint8_t>& data) {
            std::string text;
            for (auto byte : data) {
                if (byte == 0) break;
                text += byte >= 0x20 && byte < 0x7f ? static_cast<char>(byte) : '.';
            }
            std::cout << "message from the app " << id << " param=" << param << " size=" << data.size()
                      << (text.empty() ? "" : " text=" + text) << std::endl;
        };
    }
    auto atlan_adapter = std::make_shared<atlan::shell::AtlanAdapter>(std::move(adapter_config));
    config.adapter = atlan_adapter;
    config.library_path = argv[1];
    config.data_root = argv[2];
    if (raw) config.gl_backend = &recorder;
    else config.gl_backend = &context;
#if ATLAN_HAVE_GLES
    // ATLAN_GLES=DIR: draw with the host's real GLES2 (platform/gles, the Android renderer; Mesa here) instead of the
    // state machine, and write every ATLAN_PREVIEW_EVERY-th presented frame as DIR/gles_NNNNN.ppm.
    // ATLAN_MARGIN=L,R with it: the frames are L + R pixels wider than the guest's surface (MarginGlBackend, as on a
    // notched iPhone).
    std::unique_ptr<atlan::EglHost> egl;
    std::unique_ptr<atlan::GlesBackend> gles;
    std::unique_ptr<atlan::MarginGlBackend> margin;
    std::uint64_t gles_frames = 0;
    if (const char* gles_directory = std::getenv("ATLAN_GLES")) {
        egl = std::make_unique<atlan::EglHost>();
        const std::string folder = gles_directory;
        const std::uint32_t every = preview_every ? std::max(1, std::atoi(preview_every)) : 1;
        egl->set_capture([folder, every, &gles_frames](const std::vector<std::uint8_t>& rgba, std::uint32_t w, std::uint32_t h) {
            if (gles_frames++ % every != 0) return;
            char name[32];
            std::snprintf(name, sizeof name, "/gles_%05llu.ppm", static_cast<unsigned long long>(gles_frames - 1));
            if (std::FILE* f = std::fopen((folder + name).c_str(), "wb")) {
                std::fprintf(f, "P6\n%u %u\n255\n", w, h);
                for (std::size_t i = 0; i < std::size_t{w} * h; ++i) std::fwrite(&rgba[i * 4], 1, 3, f);
                std::fclose(f);
            }
        });
        egl->set_log([](const std::string& line) { std::cout << "gl: " << line << std::endl; });
        gles = std::make_unique<atlan::GlesBackend>(*egl);
        gles->set_log([](const std::string& line) { std::cout << "gl: " << line << std::endl; });
        gles->set_surface_size(preview_width, preview_height);
        atlan::shell::AtlanAdapter::Config app;
        app.exhaustive_native_checks = std::getenv("ATLAN_NATIVE_CHECK_ALL") != nullptr;
        atlan::GlesBackend* backend = gles.get();
        unsigned margin_left = 0, margin_right = 0;
        if (const char* m = std::getenv("ATLAN_MARGIN")) {
            std::sscanf(m, "%u,%u", &margin_left, &margin_right);
            margin = std::make_unique<atlan::MarginGlBackend>(*gles);
            margin->set_scene_names(atlan::shell::AtlanAdapter::position_attribute, atlan::shell::AtlanAdapter::clip_matrix);
        }
        atlan::MarginGlBackend* margins = margin.get();
        app.on_set_surfaces = [backend, margins, margin_left, margin_right](std::int32_t w, std::int32_t h) {
            if (w <= 0 || h <= 0) return;
            backend->set_surface_size(static_cast<std::uint32_t>(w) + margin_left + margin_right, static_cast<std::uint32_t>(h));
            if (margins) margins->set_layout(static_cast<std::uint32_t>(w), margin_left, margin_right);
        };
        config.adapter = std::make_shared<atlan::shell::AtlanAdapter>(std::move(app));
        config.gl_backend = margins ? static_cast<atlan::GlBackend*>(margins) : gles.get();
    }
#endif
    config.block_cache = std::getenv("ATLAN_NO_BLOCK_CACHE") == nullptr;
    config.perf_log = std::getenv("ATLAN_PERF") != nullptr;
    config.perf_frames = config.perf_log && std::atoi(std::getenv("ATLAN_PERF")) >= 2;  // ATLAN_PERF=2: a line per interactive frame
    // ATLAN_NO_NATIVE=1: run every guest function interpreted; ATLAN_NATIVE_SKIP=a,b: only those sets;
    // ATLAN_NATIVE_SIGNATURES: byte signature file.
    config.native_functions = std::getenv("ATLAN_NO_NATIVE") == nullptr;
    if (const char* signatures = std::getenv("ATLAN_NATIVE_SIGNATURES")) config.native_signatures = signatures;
    if (const char* skip = std::getenv("ATLAN_NATIVE_SKIP")) {  // comma-separated set names
        std::string name;
        for (const char* c = skip;; ++c) {
            if (*c == ',' || *c == 0) { if (!name.empty()) config.native_skip.push_back(name); name.clear(); if (*c == 0) break; }
            else name += *c;
        }
    }
    if (const char* profile = std::getenv("ATLAN_PROFILE")) config.profile_path = profile;  // per-function profile files
    if (const char* budget = std::getenv("ATLAN_INIT_BUDGET")) config.native_init_budget = std::strtoull(budget, nullptr, 10);
    if (const char* frames = std::getenv("ATLAN_FRAMES")) config.render_frames = static_cast<std::uint32_t>(std::atoi(frames));
    // ATLAN_TAP=X,Y: where the test tap lands in guest screen pixels (default 400,240); ATLAN_TAP=none: no test tap.
    float tap_x = 400, tap_y = 240;
    const char* tap_setting = std::getenv("ATLAN_TAP");
    const bool test_tap = !tap_setting || std::string(tap_setting) != "none";
    if (tap_setting && test_tap) std::sscanf(tap_setting, "%f,%f", &tap_x, &tap_y);
    // ATLAN_INPUT_CFG: input bindings file (shell/input.hpp). With it, one location fix and one tap are queued before the first frame, to exercise the bound native methods headless.
    atlan::shell::InputQueue input;
    if (const char* path = std::getenv("ATLAN_INPUT_CFG")) {
        std::string why;
        auto bindings = atlan::shell::load_input_bindings(path, why);
        if (!bindings) { std::cerr << "input bindings: " << why << '\n'; return 2; }
        config.input_bindings = std::move(*bindings);
        config.input = &input;
        input.push(atlan::shell::LocationFix{37.5665, 126.9780, 38.0, 0.0, 0.0, 5.0, 1700000000000ULL});
        if (test_tap) {
            input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::down, 0, tap_x, tap_y, 1000});
            input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::up, 0, tap_x, tap_y, 1050});
        }
    }
    // ATLAN_INTERACTIVE_SECONDS=N: keep drawing after the first frames for N seconds (the interactive loop);
    // ATLAN_ON_DEMAND=1 draws those frames only when the guest asks for one.
    const char* interactive = std::getenv("ATLAN_INTERACTIVE_SECONDS");
    config.interactive = interactive != nullptr;
    config.render_on_demand = std::getenv("ATLAN_ON_DEMAND") != nullptr;
    // ATLAN_STILL_MS=N: frames that repeat the previous frame are spaced at least N ms apart (SessionConfig).
    if (const char* still = std::getenv("ATLAN_STILL_MS")) config.still_frame_interval_ms = static_cast<std::uint32_t>(std::atoi(still));
    // ATLAN_FRAME_MS=N: at most one frame per N ms (the iOS shell uses 50). ATLAN_STEADY_MS=N: a steady drive is drawn
    // no faster than one frame per N ms (SessionConfig::steady_drive_interval_ms).
    if (const char* frame = std::getenv("ATLAN_FRAME_MS")) config.frame_interval_ms = static_cast<std::uint32_t>(std::atoi(frame));
    // ATLAN_SLACK_MS=N: while the picture is still, the guest's short timers are served at most every N ms.
    if (const char* slack = std::getenv("ATLAN_SLACK_MS")) config.still_timer_slack_ms = static_cast<std::uint32_t>(std::atoi(slack));
    if (const char* steady = std::getenv("ATLAN_STEADY_MS")) config.steady_drive_interval_ms = static_cast<std::uint32_t>(std::atoi(steady));
    if (config.interactive && !config.input) config.input = &input;
    atlan::shell::GuestSession session(config, [](const std::string& line) { std::cout << line << std::endl; });
    session.start();
    if (interactive) {
        // ATLAN_TAPS="MS:X,Y;MS:X,Y;...": taps (down, up ATLAN_TAP_HOLD_MS later, default 80) at those times after the start, in guest pixels.
        const long hold_ms = std::getenv("ATLAN_TAP_HOLD_MS") ? std::atol(std::getenv("ATLAN_TAP_HOLD_MS")) : 80;  // down to up
        struct Tap { long ms; float x, y; };
        std::vector<Tap> taps;
        if (const char* list = std::getenv("ATLAN_TAPS")) {
            Tap tap{};
            int used = 0;
            while (std::sscanf(list, "%ld:%f,%f%n", &tap.ms, &tap.x, &tap.y, &used) == 3) {
                taps.push_back(tap);
                list += used;
                if (*list == ';') ++list;
            }
        }
        // ATLAN_DRAGS="MS:X1,Y1,X2,Y2,DURATION_MS;...": a finger down at X1,Y1 at that time after the start, moved in a
        // straight line (one move every 16 ms) to X2,Y2 and lifted after DURATION_MS, in guest pixels.
        struct Drag { long ms; float x1, y1, x2, y2; long duration_ms; };
        std::vector<Drag> drags;
        if (const char* list = std::getenv("ATLAN_DRAGS")) {
            Drag drag{};
            int used = 0;
            while (std::sscanf(list, "%ld:%f,%f,%f,%f,%ld%n", &drag.ms, &drag.x1, &drag.y1, &drag.x2, &drag.y2, &drag.duration_ms, &used) == 6) {
                drags.push_back(drag);
                list += used;
                if (*list == ';') ++list;
            }
        }
        std::size_t next_drag = 0;
        long drag_sent_ms = -1;  // time of the last event of the drag in progress; -1: none in progress
        // ATLAN_DRIVE="LAT,LON,COURSE,KMH[,FROM_MS[,TO_MS]]": from FROM_MS after the start (default 0) until TO_MS (default:
        // the end), one location fix per second driving straight from LAT,LON at COURSE degrees and KMH, stamped with the
        // wall clock (needs ATLAN_INPUT_CFG). Stopping before the end looks like losing the signal (a tunnel).
        struct Drive { double lat{}, lon{}, course{}, kmh{}; long from_ms{}, to_ms{-1}; bool on{}; } drive;
        if (const char* d = std::getenv("ATLAN_DRIVE"))
            drive.on = std::sscanf(d, "%lf,%lf,%lf,%lf,%ld,%ld", &drive.lat, &drive.lon, &drive.course, &drive.kmh, &drive.from_ms,
                                   &drive.to_ms) >= 4;
        long next_fix_ms = drive.from_ms;
        // ATLAN_MESSAGES="MS:ID,PARAM[,TEXT];...": messages to the app at those times after the start, as another app of
        // its car unit sends them (TEXT, if given, goes as NUL-terminated data).
        struct Message { long ms; unsigned id; int param; std::string text; };
        std::vector<Message> messages;
        if (const char* list = std::getenv("ATLAN_MESSAGES")) {
            std::string all = list;
            for (std::size_t at = 0; at < all.size();) {
                const auto end = std::min(all.find(';', at), all.size());
                const std::string item = all.substr(at, end - at);
                Message message{};
                char text[256] = {};
                if (std::sscanf(item.c_str(), "%ld:%i,%i,%255[^;]", &message.ms, &message.id, &message.param, text) >= 3) {
                    message.text = text;
                    messages.push_back(message);
                }
                at = end + 1;
            }
        }
        std::size_t next_message = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto deadline = start + std::chrono::seconds(std::atoi(interactive));
        std::size_t next_tap = 0;
        const char* tap_file = std::getenv("ATLAN_TAP_FILE");
        long tap_file_read = 0;
        while (session.state() == atlan::shell::SessionState::running && std::chrono::steady_clock::now() < deadline) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            while (next_message < messages.size() && elapsed >= messages[next_message].ms) {
                const auto& message = messages[next_message++];
                std::vector<std::uint8_t> data(message.text.begin(), message.text.end());
                if (!data.empty()) data.push_back(0);
                std::cout << "message to the app " << message.id << " param=" << message.param << std::endl;
                atlan_adapter->send_message(message.id, message.param, std::move(data));
            }
            if (drive.on && elapsed >= next_fix_ms && (drive.to_ms < 0 || next_fix_ms < drive.to_ms)) {
                // ATLAN_DRIVE_STOP=MS[,noisy]: from MS after the start the vehicle stands: the position stays, the speed is 0 and
                // there is no course (-1); with `noisy`, what a location service may say instead:
                // 1.8 m/s (accuracy 2 m/s) and a course that points anywhere (accuracy 120 degrees).
                // ATLAN_DRIVE_JITTER=METRES: every fix is displaced by up to that much in each direction (a receiver's noise).
                static const char* stop_text = std::getenv("ATLAN_DRIVE_STOP");
                static const long stop_ms = stop_text ? std::atol(stop_text) : -1;
                static const bool stop_noisy = stop_text && std::string(stop_text).find("noisy") != std::string::npos;
                static const double jitter = std::getenv("ATLAN_DRIVE_JITTER") ? std::atof(std::getenv("ATLAN_DRIVE_JITTER")) : 0.0;
                static std::uint32_t noise = 12345;
                const auto unit = [] { noise = noise * 1664525u + 1013904223u; return static_cast<double>(noise >> 8) / 8388608.0 - 1.0; };  // -1..1
                const bool standing = stop_ms >= 0 && next_fix_ms >= stop_ms;
                const long moving_ms = standing ? std::max(0L, stop_ms - drive.from_ms) : next_fix_ms - drive.from_ms;
                const double metres = drive.kmh / 3.6 * static_cast<double>(moving_ms) / 1000.0;
                const double rad = drive.course * 3.14159265358979323846 / 180.0;
                const double lat = drive.lat + metres * std::cos(rad) / 111320.0;
                const double lon = drive.lon + metres * std::sin(rad) / (111320.0 * std::cos(drive.lat * 3.14159265358979323846 / 180.0));
                const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                // ATLAN_DRIVE_ACCURACY=METRES (default 8): the horizontal accuracy the fixes report.
                // ATLAN_DRIVE_SIDE=METRES: the fixes lie that far to the right of the line driven (a receiver's offset).
                static const double accuracy = std::getenv("ATLAN_DRIVE_ACCURACY") ? std::atof(std::getenv("ATLAN_DRIVE_ACCURACY")) : 8.0;
                static const double side = std::getenv("ATLAN_DRIVE_SIDE") ? std::atof(std::getenv("ATLAN_DRIVE_SIDE")) : 0.0;
                const double side_lat = lat - side * std::sin(rad) / 111320.0;
                const double side_lon = lon + side * std::cos(rad) / (111320.0 * std::cos(drive.lat * 3.14159265358979323846 / 180.0));
                // ATLAN_DRIVE_UNKNOWN=course|speed|both: the fixes carry no course and/or speed (-1), as CoreLocation's do at times.
                static const std::string unknown = std::getenv("ATLAN_DRIVE_UNKNOWN") ? std::getenv("ATLAN_DRIVE_UNKNOWN") : "";
                double speed = unknown == "speed" || unknown == "both" ? -1.0 : drive.kmh / 3.6;
                double course = unknown == "course" || unknown == "both" ? -1.0 : drive.course;
                if (standing) {
                    if (speed >= 0) speed = stop_noisy ? 1.8 : 0.0;
                    course = stop_noisy ? (unit() + 1.0) * 180.0 : -1.0;
                }
                const double noisy_lat = side_lat + jitter * unit() / 111320.0;
                const double noisy_lon = side_lon + jitter * unit() / (111320.0 * std::cos(drive.lat * 3.14159265358979323846 / 180.0));
                atlan::shell::LocationFix fix{noisy_lat, noisy_lon, 38.0, speed, course, accuracy, static_cast<std::uint64_t>(now_ms)};
                if (standing && stop_noisy) { fix.speed_accuracy_mps = 2.0; fix.course_accuracy_deg = 120.0; }
                input.push(fix);
                next_fix_ms += 1000;
            }
            if (next_tap < taps.size() && elapsed >= taps[next_tap].ms) {
                const auto& tap = taps[next_tap++];
                input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::down, 0, tap.x, tap.y, static_cast<std::uint64_t>(elapsed)});
                std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
                input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::up, 0, tap.x, tap.y, static_cast<std::uint64_t>(elapsed + hold_ms)});
            }
            if (next_drag < drags.size() && elapsed >= drags[next_drag].ms) {
                const auto& drag = drags[next_drag];
                const long into = std::min<long>(static_cast<long>(elapsed) - drag.ms, drag.duration_ms);
                const float t = drag.duration_ms > 0 ? static_cast<float>(into) / static_cast<float>(drag.duration_ms) : 1.0F;
                const float x = drag.x1 + (drag.x2 - drag.x1) * t, y = drag.y1 + (drag.y2 - drag.y1) * t;
                const auto at = static_cast<std::uint64_t>(elapsed);
                if (drag_sent_ms < 0) {
                    input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::down, 0, drag.x1, drag.y1, at});
                    drag_sent_ms = static_cast<long>(elapsed);
                } else if (into >= drag.duration_ms) {
                    input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::move, 0, drag.x2, drag.y2, at});
                    input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::up, 0, drag.x2, drag.y2, at});
                    drag_sent_ms = -1;
                    ++next_drag;
                } else if (static_cast<long>(elapsed) - drag_sent_ms >= 16) {
                    input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::move, 0, x, y, at});
                    drag_sent_ms = static_cast<long>(elapsed);
                }
            }
            // ATLAN_TAP_FILE=PATH: every complete "X,Y[,HOLD_MS]" line appended to PATH while the session runs is one more tap.
            if (tap_file) {
                if (std::FILE* f = std::fopen(tap_file, "r")) {
                    std::fseek(f, tap_file_read, SEEK_SET);
                    char line[128];
                    while (std::fgets(line, sizeof line, f) && std::strchr(line, '\n')) {
                        tap_file_read += static_cast<long>(std::strlen(line));
                        float x{}, y{};
                        long hold = hold_ms;
                        if (std::sscanf(line, "%f,%f,%ld", &x, &y, &hold) < 2) continue;
                        std::cout << "tap " << x << "," << y << " at " << elapsed << " ms" << std::endl;
                        input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::down, 0, x, y, static_cast<std::uint64_t>(elapsed)});
                        std::this_thread::sleep_for(std::chrono::milliseconds(hold));
                        input.push(atlan::shell::TouchEvent{atlan::shell::TouchPhase::up, 0, x, y, static_cast<std::uint64_t>(elapsed + hold)});
                    }
                    std::fclose(f);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(drag_sent_ms >= 0 ? 4 : 20));
        }
        session.stop();
    }
    session.join();
    if (trace) std::fclose(trace);
    const auto& st = context.stats();
    std::cout << "context frames=" << st.frames << " draws=" << st.draws << " dropped=" << st.draws_dropped << " clears=" << st.clears
              << " programs=" << st.programs_linked << " link_failures=" << st.link_failures << " shader_failures=" << st.shader_failures
              << " uploads=" << st.texture_uploads << " unsupported=" << st.unsupported << '\n';
    for (const auto& [name, n] : recorder.counts) std::cout << "gl " << name << " " << n << '\n';
#if ATLAN_HAVE_GLES
    if (gles) {
        const auto g = gles->stats();
        std::cout << "gles frames=" << g.frames << " draws=" << g.draws << " skipped=" << g.draws_skipped
                  << " shader_failures=" << g.shader_failures << " link_failures=" << g.link_failures << '\n';
    }
#endif
    return session.state() == atlan::shell::SessionState::finished ? 0 : 1;
}
