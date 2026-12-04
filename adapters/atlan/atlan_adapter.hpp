// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "adapters/atlan/cached_lookup.hpp"
#include "adapters/atlan/speed_readout.hpp"
#include "shell/app_adapter.hpp"
#include "shell/http_client.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The Atlan app: its package in the data folder, its settings file and folder aliases, its Java side (surface size,
// GL thread frame requests, network services, logged UI callbacks) and its native start and frame entry points.
namespace atlan { class AudioStream; }
namespace atlan::shell {
class JavaServices;
class AtlanAdapter final : public AppAdapter {
public:
    // The guest's shaders compute gl_Position = clip_matrix * position_attribute (MarginGlBackend::set_scene_names).
    static constexpr const char* position_attribute = "a_position";
    static constexpr const char* clip_matrix = "word_view_projection";
    struct Config {
        // Called on the guest thread when the guest reports MainActivity.setSurfaces(a, b). Arguments are passed
        // through unchanged; the embedder decides what they mean.
        std::function<void(std::int32_t, std::int32_t)> on_set_surfaces;
        // Called on the guest thread when the user presses the app's own home button. The car units the app was
        // made for answer it with their launcher's home screen; the embedder shows its own. nullptr: logged only.
        std::function<void()> on_home;
        // Called on the guest thread for every message the app sends to the other apps of its car unit (on Android a
        // broadcast): its id, param and data (empty without). nullptr: logged only.
        std::function<void(std::uint32_t, std::int32_t, const std::vector<std::uint8_t>&)> on_message;
        // Network for the Java side (adapters/atlan/java_services.hpp): HTTP requests (nullptr: plain http:// only) and
        // whether a network is available (nullptr: always). Called from host threads and the guest thread.
        HttpFetch http;
        std::function<bool()> network_available;
        // The ATLAN folder when it is not the data root's ATLAN (another data set beside it, or a folder the user
        // picked elsewhere), read in place. Empty: the data root's ATLAN folder.
        std::string map_root;
        // Where the app's own state (its NAND folder) is kept when `map_root` is set. Empty: the data root's
        // ATLAN/NAND.
        std::string state_root;
        // Native replacements of the app's own functions compare every input class one by one before they are
        // installed instead of a sample. Takes far longer; for checking a new build of the app once.
        bool exhaustive_native_checks{};
    };
    AtlanAdapter();
    explicit AtlanAdapter(Config config);
    ~AtlanAdapter() override;

    // A message to the app as another app of its car unit would send it; delivered on the guest thread before the
    // next frame. Any thread. Messages sent before the Java side is installed wait for it.
    void send_message(std::uint32_t id, std::int32_t param, std::vector<std::uint8_t> data = {});

    [[nodiscard]] std::string find_library(const std::string& data_root) const override;
    [[nodiscard]] std::string missing_library() const override;
    void unpack_library(std::vector<std::byte>& bytes, const SessionLog& log) override;
    [[nodiscard]] std::vector<JavaMethod> java_methods() const override { return java_methods_; }
    void configure_files(GuestStdio& stdio, const SessionLog& log) override;
    void install_java(AppHost& host, bool frame_requests) override;
    void uninstall_java() override;
    [[nodiscard]] AppStartup startup() const override;
    [[nodiscard]] std::vector<NativeSet> native_sets() const override;
    bool deliver(AppHost& host) override;
    void location_delivered(const LocationFix& fix) override;
    [[nodiscard]] bool frames_on_request() const override { return on_demand_; }
    [[nodiscard]] bool frame_requested() const override { return render_requested_; }
    void frame_drawn() override { render_requested_ = false; }
    std::uint64_t take_frame_request_count() override;
    std::optional<bool> frame_ready(AppHost& host) override;

private:
    Config config_;
    std::vector<JavaMethod> java_methods_;  // from the package's classes.dex
    bool use_connection_manager_{true};  // system.ini USECONNECTIONMANAGER (the stock value is 1)
    std::unique_ptr<JavaServices> java_services_;
    struct OutgoingMessage { std::uint32_t id; std::int32_t param; std::vector<std::uint8_t> data; };
    std::mutex outbox_mutex_;
    std::vector<OutgoingMessage> outbox_;  // send_message() until deliver() hands them to the Java side
    // The start-up sound the Java side plays with a MediaPlayer while its splash screen shows. It runs to its end
    // unless the guest stops it or the session ends.
    std::filesystem::path splash_sound_;
    std::unique_ptr<AudioStream> splash_stream_;
    // AtlanGLThread natives behind the frame request protocol; all three or on-demand frames are off.
    std::uint32_t is_state_ready_{}, is_gl_init_{}, set_state_{};
    bool on_demand_{};
    bool render_requested_{};
    std::uint64_t render_requests_{};
    // Speed of the latest fix, for the screens that show speeds above the app's 255 km/h (speed_readout.hpp).
    speed::FixSpeed fix_speed_ = speed::make_fix_speed();
    // The map mode kept between file changes (cached_lookup.hpp).
    cached_lookup::Shared map_mode_ = cached_lookup::make_state();
};
}
