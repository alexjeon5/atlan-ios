// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "shell/app_adapter.hpp"
#include "shell/input.hpp"
#include "shell/surface.hpp"

namespace atlan { class AudioSink; class GlBackend; }
namespace atlan::shell {
enum class SessionState : std::uint8_t { idle, running, finished, failed };

struct SessionConfig {
    // The app being run (shell/app_adapter.hpp): its package, folder layout, Java side and entry points. One adapter
    // per session. nullptr runs a bare ELF image: constructors and JNI_OnLoad, no surfaces or frames.
    std::shared_ptr<AppAdapter> adapter;
    // User-supplied ARM32 ELF32 shared object, or a package the adapter unpacks. Empty uses the library the adapter
    // finds in data_root.
    std::string library_path;
    std::uint64_t initializer_budget{3000000};  // retired instructions per initializer
    AudioSink* audio_sink{};                    // device sink; nullptr uses a silent recording sink
    std::string data_root;                      // guest-visible file root (the app Documents folder); empty disables stdio
    std::uint64_t native_init_budget{2000000000};  // retired instructions for the adapter's init entry point (a settings file read on later starts can take ~300M)
    std::uint64_t surface_call_budget{2000000000};  // retired instructions per surface, frame or other entry call
    std::uint32_t render_frames{3};               // frame calls after the surfaces are created
    GlBackend* gl_backend{};                      // GLES2/EGL sink (Metal on devices); nullptr uses a no-op backend
    const SurfaceState* surface{};                // host surface size in native pixels; nullptr means unknown
    // Host input. Events pushed to `input` (from any thread) are delivered on the guest thread before each rendered
    // frame, through the native methods named in `input_bindings`. An event without a binding, or whose method the
    // guest did not register or export, is reported once in the log and dropped.
    InputQueue* input{};
    InputBindings input_bindings;
    // Keep rendering frames (and delivering input) after the first `render_frames` until stop() or a guest stop.
    bool interactive{};
    // Called on the guest thread when the guest reports that the user chose to quit (the adapter's exit poll, asked
    // once a second). The interactive loop ends.
    std::function<void()> on_guest_exit;
    std::uint32_t frame_interval_ms{33};          // lower bound on the time per interactive frame
    // Frames that draw what the frame before them drew (the same GL calls and data, but for a few calls: a turning
    // landmark, a clock) are spaced further apart: when at most a fifth of the last `still_after_frames` (1-16) frames
    // changed, at least `still_frame_interval_ms`; when at most a quarter of the last four times as many changed, twice
    // that. A moving picture returns to `frame_interval_ms` within a few frames, a touch at once. 0: off.
    std::uint32_t still_frame_interval_ms{};
    std::uint32_t still_after_frames{10};
    // While the picture is still (frames spaced by `still_frame_interval_ms` or more), the guest's own short timers
    // (threads that poll every few milliseconds) are served no more often than this, so the processor can rest
    // between them. A touch or a changing picture returns to the guest's own pace. 0: off.
    std::uint32_t still_timer_slack_ms{};
    // A steady drive (SteadyDrive: straight, even speed, from the location fixes) is drawn no faster than this; a turn,
    // a change of speed or a touch returns to `frame_interval_ms` (a touch for `steady_touch_ms`). 0: off.
    std::uint32_t steady_drive_interval_ms{};
    std::uint32_t steady_touch_ms{5000};
    // Runs first on the guest thread (the host sets its scheduling class there).
    std::function<void()> on_thread_start;
    // Interactive frames are drawn only when the guest asks for one, as a GLSurfaceView in RENDERMODE_WHEN_DIRTY
    // would, if the adapter supports frame requests. Without a request the guest is asked once per `idle_redraw_ms`
    // whether it is ready and a frame is drawn only if so (a frame drawn while it is not ready shows just the clear
    // colour). false, or an adapter without frame requests: draw every interval.
    bool render_on_demand{};
    std::uint32_t idle_redraw_ms{1000};
    bool block_cache{true};  // false: single-step interpreter (comparison and diagnosis)
    // Replace run-time library functions inside the guest image by host implementations where the guest's own code
    // is found and agrees with them (atlan/native_functions.hpp). `native_signatures` optionally names a file of
    // byte signatures for functions the image does not export; a missing file is not an error.
    bool native_functions{true};
    std::string native_signatures;
    std::vector<std::string> native_skip;  // names of replacement sets to leave interpreted (diagnosis)
    // Non-empty: profile guest functions (atlan/profiler.hpp) and write `<profile_path>.<phase>.tsv` per phase:
    // init, each surface call, render (the first `render_frames` frames), frames (each interactive report
    // interval; repeated phases are numbered). Slows the guest down.
    std::string profile_path;
    bool perf_log{};         // log instructions, seconds and MIPS per surface/render call, and block cache coverage
    // With `perf_log`: one line per drawn interactive frame (time since the session started, instructions,
    // milliseconds), for the cost of a single screen change.
    bool perf_frames{};
};

// Loads the guest image and runs its constructors on one dedicated thread.
// `log` is called from that thread; the embedder must hop to its UI thread.
// stop() is cooperative and takes effect between initializers.
class GuestSession {
public:
    using Log = std::function<void(const std::string&)>;
    GuestSession(SessionConfig config, Log log);
    ~GuestSession();
    GuestSession(const GuestSession&) = delete;
    GuestSession& operator=(const GuestSession&) = delete;
    bool start();  // false if already started or the thread cannot be created
    void stop() noexcept { stop_.store(true); }
    void join() noexcept;
    [[nodiscard]] SessionState state() const noexcept { return state_.load(); }
    // A lower bound on the time per interactive frame on top of `frame_interval_ms`, from any thread (the host's
    // thermal or power state). 0: none.
    void set_frame_interval_floor_ms(std::uint32_t ms) noexcept { frame_floor_ms_.store(ms, std::memory_order_relaxed); }
private:
    struct Thread;
    void run();
    SessionConfig config_;
    Log log_;
    std::atomic<bool> stop_{false};
    std::atomic<std::uint32_t> frame_floor_ms_{0};
    std::atomic<SessionState> state_{SessionState::idle};
    std::unique_ptr<Thread> thread_;
};
}
