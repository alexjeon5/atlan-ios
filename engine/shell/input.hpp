// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "shell/render_config.hpp"
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// Host input (touch, location) on its way to the guest. The mechanism here is app-neutral: the embedder pushes
// events from its UI thread, the guest thread drains them, and an InputBindings value (the per-app adapter part)
// says which registered native method receives each event and how its arguments are built.
namespace atlan::shell {
enum class TouchPhase : std::uint8_t { down, move, up, cancel };
struct TouchEvent {
    TouchPhase phase{};
    std::uint32_t pointer{};   // stable index of the finger while it is down (0 for the first)
    float x{}, y{};            // guest surface pixels, origin top-left
    std::uint64_t time_ms{};   // monotonic host time
};
struct LocationFix {
    double latitude{}, longitude{};  // WGS84 degrees
    double altitude_m{};
    double speed_mps{};    // negative when unknown
    double course_deg{};   // clockwise from true north; negative when unknown
    double accuracy_m{};   // horizontal accuracy radius; negative when invalid
    std::uint64_t time_ms{};  // Unix epoch milliseconds of the fix
    // The host also delivers the receiver's own sentences (NmeaSentence): the fix is only reported to the app
    // adapter, no sentence is built from it and its absence is not taken for a lost signal.
    bool report_only{};
    double speed_accuracy_mps{-1};   // one standard deviation; negative when unknown
    double course_accuracy_deg{-1};  // likewise
};
// One NMEA 0183 sentence as the host's receiver produced it (a platform that hands them out), passed on unchanged
// through the location binding that takes a sentence, once.
struct NmeaSentence {
    std::string text;
};
using InputEvent = std::variant<TouchEvent, LocationFix, NmeaSentence>;

// Thread-safe queue from the UI thread to the guest thread. A move replaces a queued move of the same finger when it
// is the newest touch event, and a fix replaces a queued fix when it is the newest event, so a slow guest sees the
// latest position instead of a growing backlog. When full, new moves and fixes are dropped; down/up/cancel always
// enter so a press is never left stuck.
class InputQueue {
public:
    static constexpr std::size_t capacity = 256;
    void push(const TouchEvent& event);
    void push(const LocationFix& fix);
    void push(NmeaSentence sentence);  // dropped when the queue is full
    [[nodiscard]] std::vector<InputEvent> drain();
    // Blocks the guest thread until an event is queued or `deadline` passes; returns at once when one is queued.
    void wait_until(std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] std::uint64_t dropped() const;
private:
    mutable std::mutex lock_;
    std::condition_variable queued_;
    std::vector<InputEvent> events_;
    std::uint64_t dropped_{};
};

// Notices when location fixes stop coming. After the last real fix, once `silence_ms` has passed without another, lost()
// returns a "no fix" copy of it (accuracy_m = -1, time advanced by the elapsed host time) every `period_ms`, as a GPS
// receiver goes on reporting each second without a position. A fix with a negative accuracy is itself a lost fix.
class LocationWatch {
public:
    static constexpr std::uint64_t silence_ms = 3000, period_ms = 1000;
    void observe(const LocationFix& fix, std::uint64_t now_ms);
    [[nodiscard]] std::optional<LocationFix> lost(std::uint64_t now_ms);
private:
    std::optional<LocationFix> last_;
    std::uint64_t last_ms_{}, next_ms_{};
};

// A short account of the fixes the host delivered, for the log: summary() returns one line per `summary_ms` of fixes
// (how many, their accuracy, how many came without a speed or a course, the distance between fixes and how much of it
// was covered by fixes without a speed, how far the reported course was from the direction moved; no positions). The fixes themselves are passed on as they came: filling a
// missing speed from the distance between two fixes made the guest's position restless on a real road.
class LocationReport {
public:
    static constexpr std::uint64_t pair_ms = 3000, summary_ms = 60000;
    void observe(const LocationFix& fix, std::uint64_t now_ms);  // now_ms: when it arrived
    [[nodiscard]] std::optional<std::string> summary(std::uint64_t now_ms);
private:
    std::optional<LocationFix> previous_;
    std::uint64_t since_ms_{}, arrived_ms_{}, longest_gap_ms_{};
    unsigned fixes_{}, no_speed_{}, no_course_{}, lost_{};
    double accuracy_min_{}, accuracy_max_{}, accuracy_sum_{}, moved_m_{}, moved_no_speed_m_{}, speed_max_{};
    double course_off_sum_{}, course_off_max_{};  // |course - direction moved| of fixes driving faster than 5 m/s
    unsigned course_off_fixes_{};
};

// What a satellite receiver does for a standing vehicle and a location service does not: hold the position and the
// course. While a vehicle stands, a location service goes on reporting positions that wander by its error, at times
// with a small speed and a course that points anywhere; an app made for a receiver follows every fix that is fast
// enough. settle() returns the fix to deliver:
// - a standing fix (speed under `standing_mps`, or under `doubtful_mps` and no larger than its own accuracy) is held
//   at the position where the vehicle stopped, with speed 0 and the last trusted course; the hold moves along when
//   the position has crept further than `creep_m` (or 1.5 times the accuracy);
// - a fix without a speed keeps a hold until it lies further than `leave_m` (or twice the accuracy) from it;
// - a moving fix ends the hold at once when it is faster than `doubtful_mps`, otherwise on the second in a row;
// - a course is trusted from `course_mps` on, when its accuracy is unknown or within `course_trust_deg`; any other
//   course is replaced by the last trusted one;
// - a fix without a speed (a location service leaves it out for long stretches while the vehicle drives) gets one
//   from the distance to the fix `window_min_ms`..`window_max_ms` before it: when that distance is at least
//   `bearing_m` and the fix's accuracy, and the speed at least `estimate_moving_mps`, it is a moving fix with that
//   speed (the guest would otherwise see a standing vehicle and drop the fix) and its missing course is the
//   direction moved; otherwise it is a standing fix. Without an earlier fix to compare it says nothing, as before.
//   An estimate ends a hold only once the position has left it by `estimate_leave_m` (or the accuracy).
class LocationHold {
public:
    static constexpr double standing_mps = 1.0, doubtful_mps = 2.5, course_mps = 2.0, course_trust_deg = 30.0;
    static constexpr double creep_m = 20.0, leave_m = 30.0;
    static constexpr double estimate_moving_mps = 2.0, estimate_leave_m = 15.0, bearing_m = 10.0;
    static constexpr std::uint64_t window_min_ms = 1500, window_max_ms = 4500;
    [[nodiscard]] LocationFix settle(const LocationFix& fix);
    [[nodiscard]] bool holding() const noexcept { return holding_; }
private:
    bool holding_{};
    double latitude_{}, longitude_{}, course_{-1};
    unsigned moving_fixes_{};
    struct Past { double latitude{}, longitude{}; std::uint64_t time_ms{}; };
    std::array<Past, 6> past_{};  // the latest fixes as they came, oldest first
    std::size_t past_count_{};
};

// Tells a steady drive (straight, even speed) from one where the picture has to keep up: after `steps` fixes in a row
// that are faster than `min_mps` and differ from the one before by no more than `course_step_deg` and
// `speed_step_mps`, the drive is steady until a fix breaks the run or none comes for `stale_ms`. The session may then
// draw fewer frames (SessionConfig::steady_drive_interval_ms): on a straight road the map only slides.
class SteadyDrive {
public:
    static constexpr unsigned steps = 4;
    static constexpr double min_mps = 5.0, course_step_deg = 2.0, speed_step_mps = 1.0;
    static constexpr std::uint64_t pair_ms = 2500, stale_ms = 3000;
    void observe(const LocationFix& fix, std::uint64_t now_ms);
    [[nodiscard]] bool steady(std::uint64_t now_ms) const noexcept { return run_ >= steps && now_ms - seen_ms_ <= stale_ms; }
private:
    std::optional<LocationFix> previous_;
    unsigned run_{};
    std::uint64_t seen_ms_{};
};

// View point (origin top-left) to guest surface pixels, for a surface shown in `shown` (see fit_rect). Points outside
// `shown` clamp to the surface edge.
struct SurfacePoint { float x{}, y{}; };
[[nodiscard]] SurfacePoint to_surface(double x, double y, ViewRect shown, PixelSize surface) noexcept;

// Where one argument of a bound native method comes from. The value is multiplied by `scale` and then converted to
// the JNI type at that position of the signature (Z B C S I: rounded 32-bit integer, J: rounded 64-bit integer,
// F: float, D: double). The text sources (gga, gsa, gsv, rmc) fill a java/lang/String parameter with one NMEA 0183
// sentence built from the fix (see nmea_gga). gsv is several sentences: its binding is called once per sentence.
enum class InputSource : std::uint8_t {
    constant,       // `scale` itself
    action,         // touch: InputBindings::actions[phase]
    pointer, x, y,  // touch
    time,           // touch: monotonic ms; location: Unix epoch ms
    latitude, longitude, altitude, speed, course, accuracy,  // location
    gga, gsa, gsv, rmc  // location, text
};
struct InputArgument {
    InputSource source{InputSource::constant};
    double scale{1.0};
};
// A registered native method (class, name, JNI signature) and one argument per signature parameter.
struct NativeBinding {
    std::string class_name, name, signature;
    std::vector<InputArgument> arguments;
};
struct InputBindings {
    // Indexed by TouchPhase. Several rules for one phase are alternatives (builds of an app that take different
    // parameters): the first is called; choose_bindings() first drops those the app does not declare.
    std::array<std::vector<NativeBinding>, 4> touch;
    std::vector<NativeBinding> location;                // every rule is called for each fix, in order
    std::array<std::int32_t, 4> actions{0, 2, 1, 3};    // value of `action` per TouchPhase (down, move, up, cancel)
    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] std::vector<const NativeBinding*> matching(const InputEvent& event) const;
};
// The bindings for the running app: the rules for which `fits` holds (the session checks the app's declared
// signature), per touch phase only the first of them. A phase whose rules all fail has no rule.
[[nodiscard]] InputBindings choose_bindings(const InputBindings& all, const std::function<bool(const NativeBinding&)>& fits);

// Parses a bindings text. One rule per line, '#' starts a comment:
//   touch[.down|.move|.up|.cancel] CLASS METHOD SIGNATURE ARG...
//   location CLASS METHOD SIGNATURE ARG...
//   actions DOWN MOVE UP CANCEL
// ARG is a source name (action pointer x y time latitude longitude altitude speed course accuracy gga gsa gsv rmc),
// optionally followed by *FACTOR (speed*3.6), or a number (a constant). `touch` without a phase binds all four
// phases and `touch.PHASE` replaces it for that phase; several rules of the same form are alternatives for their
// phases, in file order (see InputBindings::touch); several `location` rules are all called. The argument count must equal the signature's parameter count.
// Parameters must be primitives, or Ljava/lang/String; for a text source.
// On failure returns nullopt and sets `error` to "line N: reason".
[[nodiscard]] std::optional<InputBindings> parse_input_bindings(const std::string& text, std::string& error);
// Reads and parses a bindings file. A missing file is not an error: the result is empty bindings.
[[nodiscard]] std::optional<InputBindings> load_input_bindings(const std::string& path, std::string& error);

// NMEA 0183 sentences for a fix, with checksum and trailing CR LF, as a GPS receiver reports them through Android's
// NMEA listener (one sentence per message). CoreLocation gives no satellite data, so the sky is derived from the
// fix's horizontal accuracy (see sky_for): the smaller the error, the more satellites in use and the stronger their
// signals. All four sentences describe the same sky. HDOP is 0.5 + accuracy x 0.045 (0.6 to 9.9: 0.95 at 10 m,
// 2 at 33 m, 5 at 100 m). A fix with an accuracy
// above 100 m reports no position fix (GGA quality 0, GSA fix type 1, RMC status V) with a few weak satellites in
// view; a negative accuracy (signal lost) reports no satellites at all. Without a fix the last position stays in the
// fields. Unknown speed is 0, unknown course is an empty field. Time is the fix time in UTC.
struct SkySatellite { int prn, elevation, azimuth, snr; bool used; };
struct Sky {
    bool fix{};                       // a position fix
    double hdop{};
    std::vector<SkySatellite> view;   // satellites in view, those in use first
    [[nodiscard]] int used() const noexcept;
};
[[nodiscard]] Sky sky_for(const LocationFix& fix);
[[nodiscard]] std::string nmea_gga(const LocationFix& fix);
[[nodiscard]] std::string nmea_gsa(const LocationFix& fix);
[[nodiscard]] std::vector<std::string> nmea_gsv(const LocationFix& fix);
[[nodiscard]] std::string nmea_rmc(const LocationFix& fix);

// How many calls `binding` takes for `event`: the number of sentences of its text argument (gsv), otherwise 1.
[[nodiscard]] std::size_t native_call_count(const NativeBinding& binding, const InputEvent& event);

// Returns the String object handle holding `text` for parameter `index` of the call (0 on failure).
using StringArgument = std::function<std::uint32_t(std::size_t index, const std::string& text)>;
// AAPCS32 (softfp) argument words of the JNI call `binding` for `event`: env, receiver, then the parameters, with
// 64-bit values (J, D) in an even-aligned word pair, low word first. The words go to Runtime::load_arguments as they
// are. `part` (below native_call_count) picks the sentence of a text argument. On failure returns nullopt and sets
// `error`.
[[nodiscard]] std::optional<std::vector<std::uint32_t>> native_call_words(
    const NativeBinding& binding, const InputEvent& event, const std::array<std::int32_t, 4>& actions,
    std::uint32_t env, std::uint32_t receiver, std::string& error, const StringArgument& strings = {},
    std::size_t part = 0);
}
