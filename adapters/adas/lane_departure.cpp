// SPDX-License-Identifier: GPL-2.0-or-later
#include "adapters/adas/lane_departure.hpp"
#include "adapters/atlan/app_package.hpp"
#include "atlan/abi.hpp"
#include "atlan/android_log.hpp"
#include "atlan/data_symbols.hpp"
#include "atlan/elf.hpp"
#include "atlan/heap.hpp"
#include "atlan/jni.hpp"
#include "atlan/libc_extra.hpp"
#include "atlan/libc_services.hpp"
#include "atlan/lifetime.hpp"
#include "atlan/runtime.hpp"
#include "atlan/string_services.hpp"
#include "atlan/system_services.hpp"
#include "atlan/threads.hpp"
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <vector>

namespace atlan::adas {
namespace {
namespace fs = std::filesystem;
// The app's names: its library, the JNI entry point and the output object's class.
constexpr const char* library_name = "libfinedigitalLDWS.so";
constexpr const char* entry_name = "Java_com_finedigital_adas_JNITest_hmLdwsFrameWork";
constexpr const char* caller_class = "com/finedigital/adas/JNITest";
constexpr const char* output_class = "com/finedigital/adas/struct/LdwsOutputStruct";
// Guest layout: one page for the stack guard, Bionic's __sF and errno; a 1 MiB stack.
constexpr std::uint32_t guard_page = 0x6ffff000, stack_base = 0x70000000, stack_size = 1024 * 1024;
constexpr std::uint32_t return_sentinel = 0xffff0000;
constexpr std::uint64_t call_budget = 400'000'000;  // instructions; a frame takes a few million

std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
std::optional<fs::path> child_named(const fs::path& folder, const std::string& name) {
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (lower(it->path().filename().string()) == name) return it->path();
    return std::nullopt;
}
}

LaneAlarm lane_alarm(const LaneResult& result) noexcept {
    if (result.status != 1) return LaneAlarm::none;
    if (result.warning == 1) return LaneAlarm::left;
    if (result.warning == 2) return LaneAlarm::right;
    return LaneAlarm::none;
}

struct LaneDeparture::Impl {
    Runtime runtime;
    ImportDispatcher dispatcher;
    ObjectLifetime lifetime;
    GuestHeap heap;
    std::optional<GuestThreads> threads;
    std::optional<MutexTable> mutexes;
    std::optional<ThreadKeys> keys;
    std::optional<AndroidLog> log;
    std::optional<JavaBootstrap> java;
    std::uint32_t entry{}, caller{}, output{}, frame{};

    std::uint64_t call(std::uint32_t address, std::span<const std::uint32_t> args, const char* what) {
        const auto outcome = dispatcher.call(runtime, address, args, stack_base + stack_size, return_sentinel, call_budget);
        if (outcome.stop != Stop::returned)
            throw std::runtime_error(std::string("lane departure ") + what + " stopped" +
                                     (outcome.import.empty() ? "" : " at " + outcome.import) +
                                     (outcome.message.empty() ? "" : ": " + outcome.message));
        return outcome.cpu.retired;
    }
    int field(const char* name) const {
        const auto value = java->field_value(output, name);
        return value ? static_cast<int>(static_cast<std::int32_t>(*value)) : 0;
    }
};

LaneDeparture::LaneDeparture(std::span<const std::byte> package) : impl_(std::make_unique<Impl>()) {
    auto& s = *impl_;
    const auto library = shell::open_package_library(package, library_name);
    elf::Options options;
    options.unresolved = elf::UnresolvedImports::diagnostic_traps;  // error paths (abort, unwinding) stop by name
    options.resolve = [](std::string_view name, std::uint8_t) -> std::optional<std::uint32_t> {
        if (name == "__stack_chk_guard") return guard_page;
        if (name == "__sF") return guard_page + 0x100;
        return BionicData::symbol(name);
    };
    auto image = elf::load(library, options);
    if (const auto* symbol = image.find(entry_name); symbol && symbol->type == 2) s.entry = symbol->address;
    else throw std::runtime_error(std::string(library_name) + " has no lane departure entry point");

    s.lifetime.install(s.dispatcher);
    install_libc_services(s.dispatcher);
    install_time_services(s.dispatcher, guard_page + 0x400);
    install_libc_extra(s.dispatcher);
    install_system_services(s.dispatcher, guard_page + 0x200);
    install_heap_services(s.dispatcher, s.heap);
    install_string_services(s.dispatcher);
    install_printf_services(s.dispatcher);
    install_console_services(s.dispatcher, guard_page + 0x100, guard_page + 0x200, [](const std::string&) {});
    GuestThreads::Config thread_config;
    thread_config.errno_address = guard_page + 0x200;
    s.threads.emplace(thread_config);
    s.threads->install(s.dispatcher);
    s.mutexes.emplace(&*s.threads);
    s.mutexes->install(s.dispatcher);
    s.keys.emplace(&*s.threads);
    s.keys->install(s.dispatcher);
    s.log.emplace([](const LogEntry&) {});
    s.log->install(s.dispatcher);
    s.dispatcher.attach(image);
    s.runtime.memory = std::move(image.memory);
    s.runtime.memory.map(guard_page, Memory::page_size, Permissions::read_write);
    std::random_device entropy;
    const std::uint32_t canary = entropy() & 0xffffff00U;
    std::array<std::byte, 4> bytes{};
    for (unsigned i = 0; i < 4; ++i) bytes[i] = std::byte((canary >> (8 * i)) & 255);
    if (!s.runtime.memory.write(guard_page, bytes)) throw std::runtime_error("lane departure stack guard");
    s.runtime.memory.map(stack_base, stack_size, Permissions::read_write);
    s.java.emplace(s.runtime, s.dispatcher, JavaBootstrap::Config{});
    BionicData::map(s.runtime.memory);
    for (const auto initializer : image.initializers) s.call(initializer, {}, "initializer");
    s.caller = s.java->new_object(s.java->class_handle(caller_class));
    s.output = s.java->new_object(s.java->class_handle(output_class));
    s.frame = s.java->new_byte_array(std::vector<std::uint8_t>(lane_frame_width * lane_frame_height));
    if (!s.caller || !s.output || !s.frame) throw std::runtime_error("lane departure JNI objects");
}

LaneDeparture::~LaneDeparture() = default;

LaneResult LaneDeparture::process(std::span<const std::uint8_t> luma, int left_warning_angle, int right_warning_angle) {
    auto& s = *impl_;
    if (luma.size() != static_cast<std::size_t>(lane_frame_width * lane_frame_height))
        throw std::invalid_argument("lane departure frame must be 704 x 480 luma");
    if (!s.java->set_byte_array(s.frame, luma)) throw std::runtime_error("lane departure frame buffer");
    // Inputs the app's service fills before each call; the fields exist once the library has looked them up.
    s.java->set_field_value(s.output, "left_warning_angle", static_cast<std::uint32_t>(left_warning_angle));
    s.java->set_field_value(s.output, "right_warning_angle", static_cast<std::uint32_t>(right_warning_angle));
    // The two integers are the stored vanishing point; the library calibrates by itself, so the app passes 0 at first.
    const std::uint32_t args[] = {s.java->env(), s.caller, s.frame, 0, 0, s.output};
    LaneResult result;
    result.guest_instructions = s.call(s.entry, args, "frame");
    result.status = s.field("status");
    result.warning = s.field("warning");
    result.left_angle = s.field("Left_line_ang");
    result.right_angle = s.field("Right_line_ang");
    result.calibrated_x = s.field("cal_vanishing_point_x");
    result.calibrated_y = s.field("cal_vanishing_point_y");
    return result;
}

std::string find_package(const std::string& data_root) {
    if (data_root.empty()) return {};
    const auto app = child_named(data_root, "app");
    if (!app) return {};
    const auto dat = child_named(*app, "adas.dat");
    return dat ? dat->string() : std::string{};
}
}
