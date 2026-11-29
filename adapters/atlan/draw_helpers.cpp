// SPDX-License-Identifier: GPL-2.0-or-later
// Compiled with -ffp-contract=off (CMakeLists.txt): the plane sums must round as the guest's separate multiplies
// and adds do.
#include "adapters/atlan/draw_helpers.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <string>

namespace atlan::shell::draw {
namespace {
// ---- guest memory ----
[[nodiscard]] bool load32(Memory& memory, std::uint32_t at, std::uint32_t& out) noexcept {
    std::array<std::byte, 4> bytes{};
    if (!memory.read(at, bytes)) return false;
    std::memcpy(&out, bytes.data(), 4);  // the hosts are little endian, as the guest is
    return true;
}
// memcmp over guest memory as the runtime's own service computes it: the difference of the first two bytes that
// differ. false: a byte that would be read does not translate.
[[nodiscard]] bool compare(Memory& memory, std::uint32_t first, std::uint32_t second, std::uint32_t count, std::int32_t& result) noexcept {
    for (std::uint64_t i = 0; i < count;) {
        if (std::uint64_t{first} + i > 0xffffffffULL || std::uint64_t{second} + i > 0xffffffffULL) return false;
        const auto left = memory.page_span(static_cast<std::uint32_t>(first + i), MemoryAccess::read);
        const auto right = memory.page_span(static_cast<std::uint32_t>(second + i), MemoryAccess::read);
        if (left.empty() || right.empty()) return false;
        const auto piece = static_cast<std::size_t>(std::min<std::uint64_t>({left.size(), right.size(), count - i}));
        for (std::size_t k = 0; k < piece; ++k)
            if (left[k] != right[k]) {
                result = std::to_integer<int>(left[k]) - std::to_integer<int>(right[k]);
                return true;
            }
        i += piece;
    }
    result = 0;
    return true;
}
// The guest's own code for anything the host cannot serve (a fault): the trap declines and the guest faults itself.
ImportService serving(InlineRun run) {
    return [run](ImportCall& call) -> std::optional<std::string> {
        if (!run(call.runtime().cpu, call.runtime().memory)) call.decline();
        return std::nullopt;
    };
}
struct Random {
    std::uint32_t state{0x9e3779b9U};
    std::uint32_t next() noexcept { state = state * 1664525U + 1013904223U; return state >> 8; }
    std::uint32_t below(std::uint32_t n) noexcept { return next() % n; }
};

// ---- cache_find ----
// The cache object, as the search reads it: the key length, the number of blocks and the table of block addresses
// (sorted by key); a block's key address.
constexpr std::uint32_t key_bytes_at = 12, block_count_at = 24, block_table_at = 32, block_key_at = 36;
constexpr std::uint32_t longest_key = 4096;  // longer keys are left to the guest

// block* find(cache, key): a binary search; the middle of [low, high] is (low + high) / 2 rounded towards zero.
bool find_inline(CpuState& cpu, Memory& memory) noexcept {
    const auto self = static_cast<std::uint32_t>(cpu.registers[0]), key = static_cast<std::uint32_t>(cpu.registers[1]);
    std::uint32_t count = 0;
    if (!load32(memory, self + block_count_at, count)) return false;
    std::int32_t low = 0, high = static_cast<std::int32_t>(count - 1U);
    std::uint32_t found = 0;
    while (low <= high) {
        // The guest reads the table address and the key length again on every step; so does this.
        std::uint32_t table = 0, length = 0, block = 0, other = 0;
        const std::uint32_t sum = static_cast<std::uint32_t>(low) + static_cast<std::uint32_t>(high);
        const auto middle = static_cast<std::int32_t>(sum + (sum >> 31)) >> 1;
        if (!load32(memory, self + block_table_at, table) ||
            !load32(memory, table + (static_cast<std::uint32_t>(middle) << 2), block) ||
            !load32(memory, self + key_bytes_at, length) || !load32(memory, block + block_key_at, other))
            return false;
        std::int32_t order = 0;
        if (length > longest_key || !compare(memory, key, other, length, order)) return false;
        if (order == 0) { found = block; break; }
        if (order < 0) high = middle - 1;
        else low = middle + 1;
    }
    cpu.registers[0] = found;
    return true;
}

// Tables of zero to forty blocks with keys of one to twenty bytes in ascending order (now and then with equal
// neighbours), searched for every key in the table, for keys between them and for keys beyond both ends.
bool verify_find(NativeProbe& probe, const NativeSet::Call& guest, const NativeSet::Call& native) {
    Memory& memory = probe.memory();
    const std::uint32_t base = probe.scratch(), self = base, table = base + 0x400, blocks = base + 0x1000,
                        keys = base + 0x4000, wanted = base + 0x8000, arena = 0x9000;
    Random random;
    std::vector<std::uint8_t> bytes(arena);
    const auto put32 = [&](std::uint32_t at, std::uint32_t v) { for (unsigned i = 0; i < 4; ++i) bytes[at - base + i] = static_cast<std::uint8_t>(v >> (8 * i)); };
    for (unsigned round = 0; round < 60; ++round) {
        for (auto& b : bytes) b = static_cast<std::uint8_t>(random.next());
        const std::uint32_t count = round < 3 ? round : random.below(41), length = 1 + random.below(20);
        std::vector<std::vector<std::uint8_t>> sorted(count, std::vector<std::uint8_t>(length));
        for (auto& key : sorted)
            for (auto& b : key) b = static_cast<std::uint8_t>(random.below(4) == 0 ? random.next() : random.below(3));
        std::sort(sorted.begin(), sorted.end());
        if (count > 1 && random.below(3) == 0) sorted[random.below(count - 1) + 1] = sorted[0];  // equal keys, order kept
        std::sort(sorted.begin(), sorted.end());
        put32(self + key_bytes_at, length);
        put32(self + block_count_at, count);
        put32(self + block_table_at, table);
        for (std::uint32_t i = 0; i < count; ++i) {
            put32(table + 4 * i, blocks + 0x40 * i);
            put32(blocks + 0x40 * i + block_key_at, keys + 0x20 * i);
            std::copy(sorted[i].begin(), sorted[i].end(), bytes.begin() + (keys + 0x20 * i - base));
        }
        if (!memory.write(base, std::as_bytes(std::span(bytes)))) return false;
        for (std::uint32_t probe_index = 0; probe_index < count + 6; ++probe_index) {
            std::vector<std::uint8_t> key(length);
            if (probe_index < count) key = sorted[probe_index];
            else for (auto& b : key) b = static_cast<std::uint8_t>(probe_index == count ? 0 : probe_index == count + 1 ? 255 : random.below(4));
            if (!memory.write(wanted, std::as_bytes(std::span(key)))) return false;
            const std::array<std::uint32_t, 2> arguments{self, wanted};
            const auto g = guest("cache_find", arguments), n = native("cache_find", arguments);
            if (!g || !n || g->r0 != n->r0) return false;
        }
    }
    return true;
}

// ---- box_in_view ----
// The view object's three sets of six planes, chosen by the last argument (1, 2, anything else).
constexpr std::uint32_t planes_first_at = 704, planes_second_at = 800, planes_other_at = 608;
// The FPSCR modes the interpreter's VFP does not run under: the guest's own code then decides.
constexpr std::uint32_t unusual_float_modes = 0x03f70000U;

// int test(view, x1, y1, z1, x2, y2, z2, set): the floats arrive in core registers and on the stack.
bool box_inline(CpuState& cpu, Memory& memory) noexcept {
    if ((cpu.fpscr & unusual_float_modes) != 0) return false;
    const auto self = static_cast<std::uint32_t>(cpu.registers[0]), sp = static_cast<std::uint32_t>(cpu.registers[13]);
    std::array<std::uint32_t, 4> stack{};
    for (unsigned i = 0; i < 4; ++i)
        if (!load32(memory, sp + 4 * i, stack[i])) return false;
    const std::uint32_t at = self + (stack[3] == 1 ? planes_first_at : stack[3] == 2 ? planes_second_at : planes_other_at);
    std::array<float, 24> planes{};
    if (!memory.read(at, std::as_writable_bytes(std::span(planes)))) return false;
    const auto real = [](std::uint64_t bits) { return std::bit_cast<float>(static_cast<std::uint32_t>(bits)); };
    cpu.registers[0] = static_cast<std::uint32_t>(box_against_planes(
        planes, {real(cpu.registers[1]), real(cpu.registers[2]), real(cpu.registers[3])}, {real(stack[0]), real(stack[1]), real(stack[2])}));
    return true;
}

// Random planes and boxes: small integers (so sums land on zero), ordinary values, zeros of both signs, infinities
// and NaNs; every plane set.
bool verify_box(NativeProbe& probe, const NativeSet::Call& guest, const NativeSet::Call& native) {
    Memory& memory = probe.memory();
    const std::uint32_t self = probe.scratch();
    Random random;
    const auto value = [&](unsigned kind) -> float {
        switch (kind) {
        case 0: return static_cast<float>(static_cast<int>(random.below(7)) - 3);
        case 1: return (static_cast<float>(random.below(2000001)) - 1000000.0F) / 64.0F;
        case 2: return (static_cast<float>(random.below(2001)) - 1000.0F) / 1024.0F;
        default: {
            constexpr float special[] = {0.0F, -0.0F, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                                         std::numeric_limits<float>::quiet_NaN(), 1.0F, -1.0F, 16777216.0F};
            return special[random.below(8)];
        }
        }
    };
    for (unsigned round = 0; round < 600; ++round) {
        const unsigned kind = round < 200 ? 0 : round < 400 ? 1 : round < 550 ? 2 : random.below(4);
        std::array<float, 24 * 3> planes{};  // the three sets are adjacent: other, first, second
        for (auto& p : planes) p = value(round >= 550 && random.below(6) == 0 ? 3 : kind);
        if (!memory.write(self + planes_other_at, std::as_bytes(std::span(planes)))) return false;
        std::array<std::uint32_t, 6> box{};
        for (auto& b : box) b = std::bit_cast<std::uint32_t>(value(round >= 550 && random.below(6) == 0 ? 3 : kind));
        for (const std::uint32_t set : {0U, 1U, 2U, 7U}) {
            const std::array<std::uint32_t, 8> arguments{self, box[0], box[1], box[2], box[3], box[4], box[5], set};
            const auto g = guest("box_in_view", arguments), n = native("box_in_view", arguments);
            if (!g || !n || g->r0 != n->r0) return false;
        }
    }
    return true;
}
}

int box_against_planes(std::span<const float, 24> planes, std::array<float, 3> first, std::array<float, 3> second) noexcept {
    std::array<float, 3> low = first, high = second;
    for (unsigned axis = 0; axis < 3; ++axis)
        if (low[axis] > high[axis]) std::swap(low[axis], high[axis]);
    bool crosses = false;
    for (unsigned plane = 0; plane < 6; ++plane) {
        const float a = planes[4 * plane], b = planes[4 * plane + 1], c = planes[4 * plane + 2], d = planes[4 * plane + 3];
        // The corner furthest along the plane's normal, and the one opposite to it.
        const bool ax = a < 0.0F, by = b < 0.0F, cz = c < 0.0F;
        float far_side = b * (by ? low[1] : high[1]);
        far_side = far_side + a * (ax ? low[0] : high[0]);
        far_side = far_side + c * (cz ? low[2] : high[2]);
        far_side = far_side + d;
        if (far_side < 0.0F) return 0;
        float near_side = b * (by ? high[1] : low[1]);
        near_side = near_side + a * (ax ? high[0] : low[0]);
        near_side = near_side + c * (cz ? high[2] : low[2]);
        near_side = near_side + d;
        if (near_side <= 0.0F) crosses = true;
    }
    return crosses ? 2 : 1;
}

std::vector<NativeSet> draw_helper_sets() {
    std::vector<NativeSet> sets(2);
    sets[0].name = "cache block search";
    sets[0].members.push_back({"cache_find", {}, serving(find_inline), true, find_inline});
    sets[0].verify = verify_find;
    sets[1].name = "box in view";
    sets[1].members.push_back({"box_in_view", {}, serving(box_inline), true, box_inline});
    sets[1].verify = verify_box;
    return sets;
}
}
