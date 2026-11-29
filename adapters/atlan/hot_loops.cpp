// SPDX-License-Identifier: GPL-2.0-or-later
// Compiled with -ffp-contract=off (CMakeLists.txt): the distance test must round as the guest's separate multiplies
// and adds do.
#include "adapters/atlan/hot_loops.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <span>
#include <string>

namespace atlan::shell::loops {
namespace {
[[nodiscard]] bool load32(Memory& memory, std::uint32_t at, std::uint32_t& out) noexcept {
    std::array<std::byte, 4> bytes{};
    if (!memory.read(at, bytes)) return false;
    std::memcpy(&out, bytes.data(), 4);  // the hosts are little endian, as the guest is
    return true;
}
[[nodiscard]] bool store32(Memory& memory, std::uint32_t at, std::uint32_t value) noexcept {
    std::array<std::byte, 4> bytes{};
    std::memcpy(bytes.data(), &value, 4);
    return memory.write(at, bytes);
}
[[nodiscard]] std::uint32_t reg(const CpuState& cpu, unsigned n) noexcept { return static_cast<std::uint32_t>(cpu.registers[n]); }
// Whether [first, first + count) and [second, second + size) share a byte; 32-bit ranges that do not wrap.
[[nodiscard]] bool overlap(std::uint32_t first, std::uint64_t count, std::uint32_t second, std::uint64_t size) noexcept {
    return std::uint64_t{first} < std::uint64_t{second} + size && std::uint64_t{second} < std::uint64_t{first} + count;
}
[[nodiscard]] bool wraps(std::uint32_t first, std::uint64_t count) noexcept { return std::uint64_t{first} + count > (std::uint64_t{1} << 32); }

// A32 LDR Rt, [Rn, #+/-imm12] or LDR Rt, [Rn, Rm]: always executed, a word, no writeback, no PC.
struct Load {
    unsigned rt{}, rn{}, rm{};
    bool by_register{}, add{true};
    std::uint32_t offset{};
    [[nodiscard]] std::uint32_t address(const CpuState& cpu) const noexcept {
        const std::uint32_t by = by_register ? reg(cpu, rm) : offset;
        return add ? reg(cpu, rn) + by : reg(cpu, rn) - by;
    }
};
[[nodiscard]] std::optional<Load> decode_load(std::uint32_t encoding) noexcept {
    Load load;
    load.rt = encoding >> 12 & 15;
    load.rn = encoding >> 16 & 15;
    load.add = (encoding >> 23 & 1) != 0;
    if ((encoding & 0xff700000U) == 0xe5100000U) {
        load.offset = encoding & 0xfffU;
    } else if ((encoding & 0xff700ff0U) == 0xe7100000U) {
        load.by_register = true;
        load.rm = encoding & 15;
        if (load.rm == 15) return std::nullopt;
    } else {
        return std::nullopt;
    }
    if (load.rt == 15 || load.rn == 15) return std::nullopt;
    return load;
}
// The service of a loop's first instruction: `iterations` runs what it can of the loop, then the load itself.
using Iterations = void (*)(CpuState& cpu, Memory& memory, const Load& head, std::uint32_t head_address) noexcept;
ImportService loop_head(std::uint32_t encoding, Iterations iterations, bool (*fits)(const Load&)) {
    const auto load = decode_load(encoding);
    if (!load || !fits(*load)) return {};
    return [load = *load, iterations](ImportCall& call) -> std::optional<std::string> {
        auto& cpu = call.runtime().cpu;
        iterations(cpu, call.runtime().memory, load, call.runtime().pc());
        std::uint32_t value = 0;
        if (!load32(call.runtime().memory, load.address(cpu), value)) return "a replaced loop's first load faulted";
        cpu.registers[load.rt] = value;
        return std::nullopt;
    };
}
NativeSet loop_set(const char* set, const char* member, Iterations iterations, bool (*fits)(const Load&)) {
    NativeSet out;
    out.name = set;
    NativeSet::Member head;
    head.name = member;
    out.members.push_back(std::move(head));
    out.instructions[member] = [iterations, fits](std::uint32_t encoding) { return loop_head(encoding, iterations, fits); };
    return out;
}
// The FPSCR modes the interpreter's VFP does not run under: the guest's own code then decides.
constexpr std::uint32_t unusual_float_modes = 0x03f70000U;
[[nodiscard]] std::uint32_t single_bits(const CpuState& cpu, unsigned n) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, reinterpret_cast<const std::byte*>(cpu.vectors.data()) + 4 * n, 4);
    return bits;
}

// ---- pixel_row_loop ----
// One row of an image conversion: for (x = r8; x < width && out <= limit; ++x) every source pixel goes to the
// output image as three or four bytes. The frame (offsets from sp) and the registers at the loop's first
// instruction, which loads the width:
constexpr std::uint32_t out_limit_at = 0x1c, out_depth_at = 0x20, width_at = 0x24, in_depth_at = 0x28, in_step_at = 0x30,
                        source_at = 0x34, flag_base_at = 0x44, pixel_at = 72, swap_at = 0xa0, round_at = 0xa4;
constexpr std::uint32_t image_buffer_at = 0x284;  // in the object in r4
constexpr std::uint32_t opaque_flag_at = 0x100;   // in the data the frame's flag base points at
constexpr unsigned object_r = 4, out_step_r = 5, out_r = 6, x_r = 8, in_r = 10, y_r = 11;
constexpr unsigned extent_s = 16, centre_x_s = 17, centre_y_s = 18, radius_factor_s = 19;

void pixel_rows(CpuState& cpu, Memory& memory, const Load& head, std::uint32_t) noexcept {
    const std::uint32_t sp = reg(cpu, 13);
    std::uint32_t limit = 0, out_depth = 0, width = 0, in_depth = 0, in_step = 0, source = 0, flag_base = 0, swap = 0, round = 0,
                  image = 0, opaque = 0;
    if (head.address(cpu) != sp + width_at) return;
    if (!load32(memory, sp + out_limit_at, limit) || !load32(memory, sp + out_depth_at, out_depth) ||
        !load32(memory, sp + width_at, width) || !load32(memory, sp + in_depth_at, in_depth) ||
        !load32(memory, sp + in_step_at, in_step) || !load32(memory, sp + source_at, source) ||
        !load32(memory, sp + flag_base_at, flag_base) || !load32(memory, sp + swap_at, swap) ||
        !load32(memory, sp + round_at, round) || !load32(memory, reg(cpu, object_r) + image_buffer_at, image) ||
        !load32(memory, flag_base + opaque_flag_at, opaque))
        return;
    if (source == 0 || (in_depth != 16 && in_depth != 24 && in_depth != 32)) return;
    if (round != 0 && (cpu.fpscr & unusual_float_modes) != 0) return;
    const std::uint32_t out_step = reg(cpu, out_step_r), in_bytes = in_depth / 8;
    const bool with_alpha = out_depth == 32 || out_step == 4;
    auto x = static_cast<std::int32_t>(reg(cpu, x_r));
    const auto y = static_cast<std::int32_t>(reg(cpu, y_r));
    std::uint32_t out = reg(cpu, out_r), in = reg(cpu, in_r);
    // Round images: pixels further from the centre than a share of the extent are transparent.
    const float centre_x = static_cast<float>(static_cast<std::int32_t>(single_bits(cpu, centre_x_s)));
    const float centre_y = static_cast<float>(static_cast<std::int32_t>(single_bits(cpu, centre_y_s)));
    float reach = static_cast<float>(static_cast<std::int32_t>(single_bits(cpu, extent_s)));
    reach = reach * std::bit_cast<float>(single_bits(cpu, radius_factor_s));
    float down = centre_y - static_cast<float>(y);
    down = down * down;
    Pixel last;
    bool any = false;
    while (x < static_cast<std::int32_t>(width) && static_cast<std::int32_t>(out) <= static_cast<std::int32_t>(limit)) {
        std::array<std::uint8_t, 4> bytes{};
        if (!memory.read(source + in, std::as_writable_bytes(std::span(bytes).first(in_bytes)))) break;
        Pixel pixel = *read_pixel(bytes.data(), in_depth);
        const Pixel read = pixel;
        if (opaque != 0) pixel.alpha = 255;
        if (round != 0) {
            const float across = centre_x - static_cast<float>(x);
            float square = down;
            square = square + across * across;
            if (std::sqrt(square) > reach) pixel.alpha = 0;
        }
        const std::array<std::uint8_t, 4> stored{swap != 0 ? pixel.blue : pixel.red, pixel.green, swap != 0 ? pixel.red : pixel.blue, pixel.alpha};
        if (!memory.write(image + out, std::as_bytes(std::span(stored).first(with_alpha ? 4 : 3)))) break;
        last = {read.red, read.green, read.blue, pixel.alpha};
        any = true;
        in += in_step;
        out += out_step;
        ++x;
    }
    if (!any) return;
    // What the last iteration left in the frame: the pixel, and the four addresses it was read into.
    const std::array<std::uint8_t, 4> pixel{last.red, last.green, last.blue, last.alpha};
    (void)memory.write(sp + pixel_at, std::as_bytes(std::span(pixel)));
    for (std::uint32_t i = 0; i < 4; ++i) (void)store32(memory, sp + 4 * i, sp + pixel_at + i);
    cpu.registers[x_r] = static_cast<std::uint32_t>(x);
    cpu.registers[out_r] = out;
    cpu.registers[in_r] = in;
}

// ---- pattern_scale_loop, pattern_scale_loop_2 ----
// for (i; i < count; ++i) if (table[i] != 0) table[i] <<= 7; the object is found through the first load, the count
// and the table through offsets into it. The first loop keeps the table's offset in a register, the second loads
// it from the literal pool in its fifth instruction.
constexpr unsigned count_offset_r = 8, table_offset_r = 9, first_index_r = 5, second_index_r = 7;
constexpr std::uint32_t literal_load_after = 16;  // bytes from the loop's first instruction to that load

void scale(CpuState& cpu, Memory& memory, const Load& head, unsigned index_r, std::uint32_t table_offset) noexcept {
    std::uint32_t object = 0, count = 0, table = 0;
    if (!load32(memory, head.address(cpu), object) || !load32(memory, object + reg(cpu, count_offset_r), count) ||
        !load32(memory, object + table_offset, table))
        return;
    std::uint32_t i = reg(cpu, index_r);
    if (i >= count || wraps(table, count)) return;
    // The loop reads these three words again on every pass: they must not be among the bytes it changes.
    for (const std::uint32_t word : {head.address(cpu), object + reg(cpu, count_offset_r), object + table_offset})
        if (overlap(table + i, count - i, word, 4)) return;
    while (i < count) {
        const auto page = memory.page_span(table + i, MemoryAccess::write);
        if (page.empty()) break;
        const auto piece = static_cast<std::size_t>(std::min<std::uint64_t>(page.size(), count - i));
        for (std::size_t k = 0; k < piece; ++k)
            if (const auto value = std::to_integer<std::uint8_t>(page[k]); value != 0) page[k] = std::byte(static_cast<std::uint8_t>(value << 7));
        i += static_cast<std::uint32_t>(piece);
    }
    cpu.registers[index_r] = i;
}
void scale_first(CpuState& cpu, Memory& memory, const Load& head, std::uint32_t) noexcept {
    scale(cpu, memory, head, first_index_r, reg(cpu, table_offset_r));
}
void scale_second(CpuState& cpu, Memory& memory, const Load& head, std::uint32_t head_address) noexcept {
    // LDR Rt, [PC, #imm12]: the offset is the word at the instruction's address + 8 +/- imm12.
    std::uint32_t literal_load = 0, table_offset = 0;
    const std::uint32_t at = head_address + literal_load_after;
    if (!load32(memory, at, literal_load) || (literal_load & 0xff7f0000U) != 0xe51f0000U) return;
    const std::uint32_t imm = literal_load & 0xfffU;
    if (!load32(memory, (literal_load >> 23 & 1) != 0 ? at + 8 + imm : at + 8 - imm, table_offset)) return;
    scale(cpu, memory, head, second_index_r, table_offset);
}

// ---- pattern_class_loop ----
// for (i = r3; i < count; ++i) classes[i] = pattern_class(values[i], bands[i] < 0, ...): three byte tables whose
// addresses, like the count, are words of the object in r4 at offsets held in registers; five registers hold the
// class values.
constexpr unsigned class_index_r = 3, values_offset_r = 5, bands_offset_r = 11, classes_offset_r = 2;
constexpr unsigned first_class_r = 8, second_class_r = 6, third_class_r = 12, fourth_class_r = 0, no_class_r = 9;

void classify(CpuState& cpu, Memory& memory, const Load& head, std::uint32_t) noexcept {
    const std::uint32_t object = reg(cpu, head.rn);
    const std::array<std::uint32_t, 4> words{head.address(cpu), object + reg(cpu, values_offset_r), object + reg(cpu, bands_offset_r),
                                             object + reg(cpu, classes_offset_r)};
    std::uint32_t count = 0, values = 0, bands = 0, classes = 0;
    if (!load32(memory, words[0], count) || !load32(memory, words[1], values) || !load32(memory, words[2], bands) ||
        !load32(memory, words[3], classes))
        return;
    std::uint32_t i = reg(cpu, class_index_r);
    if (i >= count || wraps(values, count) || wraps(bands, count) || wraps(classes, count)) return;
    // What the loop writes must be apart from everything it reads.
    const std::uint64_t left = count - i;
    for (const std::uint32_t word : words)
        if (overlap(classes + i, left, word, 4)) return;
    if (overlap(classes + i, left, values + i, left) || overlap(classes + i, left, bands + i, left)) return;
    const auto low = [&](unsigned r) { return static_cast<std::uint8_t>(reg(cpu, r)); };
    const PatternClasses table{low(first_class_r), low(second_class_r), low(third_class_r), low(fourth_class_r), low(no_class_r)};
    while (i < count) {
        const auto from = memory.page_span(values + i, MemoryAccess::read), band = memory.page_span(bands + i, MemoryAccess::read);
        const auto to = memory.page_span(classes + i, MemoryAccess::write);
        if (from.empty() || band.empty() || to.empty()) break;
        const auto piece = static_cast<std::size_t>(std::min<std::uint64_t>({from.size(), band.size(), to.size(), count - i}));
        for (std::size_t k = 0; k < piece; ++k)
            to[k] = std::byte(pattern_class(std::to_integer<std::uint8_t>(from[k]), std::to_integer<std::int8_t>(band[k]) < 0, table));
        i += static_cast<std::uint32_t>(piece);
    }
    cpu.registers[class_index_r] = i;
}

[[nodiscard]] bool from_stack(const Load& load) { return !load.by_register && load.add && load.rn == 13; }
[[nodiscard]] bool from_object(const Load& load) { return !load.by_register && load.add && load.rn == object_r; }
[[nodiscard]] bool from_object_by_register(const Load& load) { return load.by_register && load.add && load.rn == object_r; }
}

std::optional<Pixel> read_pixel(const std::uint8_t* bytes, std::uint32_t bits_per_pixel) noexcept {
    Pixel pixel;
    if (bits_per_pixel == 32) return Pixel{bytes[0], bytes[1], bytes[2], bytes[3]};
    if (bits_per_pixel == 24) {
        pixel = {bytes[0], bytes[1], bytes[2], 255};
        if (pixel.red == 255 && pixel.green == 0 && pixel.blue == 255) pixel.alpha = 0;
        return pixel;
    }
    if (bits_per_pixel == 16) {
        const std::uint32_t value = bytes[0] | std::uint32_t{bytes[1]} << 8;
        pixel = {static_cast<std::uint8_t>(value >> 8 & ~7U), static_cast<std::uint8_t>(value >> 3 & ~3U),
                 static_cast<std::uint8_t>(value << 3), 255};
        if (pixel.green == 0 && ((pixel.red == 255 && pixel.blue == 255) || (pixel.red == 248 && pixel.blue == 248))) pixel.alpha = 0;
        return pixel;
    }
    return std::nullopt;
}

std::uint8_t pattern_class(std::uint8_t value, bool coarse, const PatternClasses& classes) noexcept {
    if (value == 0 || value == 255) return classes.none;
    const unsigned first = coarse ? 29 : 9, second = coarse ? 49 : 19, third = coarse ? 69 : 29;
    return value <= first ? classes.first : value <= second ? classes.second : value <= third ? classes.third : classes.fourth;
}

std::vector<NativeSet> hot_loop_sets() {
    std::vector<NativeSet> sets;
    sets.push_back(loop_set("image copy rows", "pixel_row_loop", pixel_rows, from_stack));
    sets.push_back(loop_set("pattern table scaling", "pattern_scale_loop", scale_first, from_object));
    sets.push_back(loop_set("pattern table scaling (second table)", "pattern_scale_loop_2", scale_second, from_object));
    sets.push_back(loop_set("pattern classes", "pattern_class_loop", classify, from_object_by_register));
    return sets;
}
}
