// SPDX-License-Identifier: GPL-2.0-or-later
#include "atlan/block_cache.hpp"
#include "atlan/vfp.hpp"
#include "cpu/arm64/aarch32/guest_key.hpp"
#include "cpu/arm64/aarch32/semantics.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <unordered_map>

namespace atlan {
namespace a32 = uml::cpu::arm64::aarch32;
namespace {
constexpr std::size_t max_block = 64;        // instructions per block
constexpr std::size_t initial_slots = std::size_t{1} << 16;  // lookup table size before it grows (a power of two)
// Cached instructions; everything is flushed beyond this. A block runs on past conditional branches, so code reached
// from several entry points is held once per entry: a map screen's working set exceeded 2^17 and rebuilt ~36,000
// blocks a second. At 2^19 one full cache is ~32 MB of FastOps.
constexpr std::size_t max_entries = 1U << 19;

// An instruction without a fast handler: its full decode, kept apart from the FastOps. The FastOp's `key` points here.
struct Entry {
    a32::Instruction insn;
    a32::PreparedInstruction prepared;  // resolved handler, null when execute_a32() must report
    std::uint64_t next_key;  // PC key after sequential execution
    std::uint32_t pc;
    std::uint32_t word;      // A32 word, for the VFP route
    bool route_vfp;          // offer the word to the VFP executor first
};

class Adapter final : public a32::A32Memory {
public:
    Adapter(Memory& memory, CpuState& cpu) : memory_(memory), cpu_(cpu) {}
    std::byte* translate(std::uint64_t address, MemoryAccess access) noexcept override {
        return memory_.translate(address, access);
    }
    void stored(std::byte*, std::size_t) noexcept override { cpu_.clear_exclusive_monitor(); }
private:
    Memory& memory_;
    CpuState& cpu_;
};

using a32::FastOp;
using a32::FastStop;
// The handler of an instruction without a fast one: hands it back to the block loop.
FastStop generic_marker(CpuState&, const FastOp* op, Memory&, std::int64_t credit) {
    return a32::fast_stop(op, a32::fast_generic, credit);
}
// UDF #0, the instruction the import dispatcher writes over the start of a replaced guest function. It is reported
// straight from the block loop instead of through the generic decoder, because replaced functions are called often.
constexpr unsigned fast_undefined_trap = 4;
// An inline function returned to its caller. Like the import dispatcher's call of a replaced function, it retires
// no guest instruction.
constexpr unsigned fast_inline_return = 5;
constexpr std::uint32_t udf_arm = 0xe7f000f0, udf_thumb = 0xde00;
FastStop undefined_trap(CpuState&, const FastOp* op, Memory&, std::int64_t credit) {
    return a32::fast_stop(op, fast_undefined_trap, credit);
}
// A PC that cannot be fetched (an import trap, a return sentinel): the execute fault Runtime::step() reports. Such
// a PC gets a block of this one op, so a repeated import call finds it like any other block.
constexpr unsigned fast_fetch_fault = 6;
FastStop fetch_fault(CpuState&, const FastOp* op, Memory&, std::int64_t credit) {
    return a32::fast_stop(op, fast_fetch_fault, credit);
}
// An inline function at the trap; `key` holds its InlineFunction. Returns to LR as BX LR does. When the function
// declines, the trap is reported: `Declined` is the undefined instruction of a replaced function or the fetch fault
// of an import.
template <unsigned Declined>
FastStop inline_call(CpuState& cpu, const FastOp* op, Memory& memory, std::int64_t credit) {
    auto* function = reinterpret_cast<InlineFunction*>(static_cast<std::uintptr_t>(op->key));
    if (function->run_with != nullptr) {
        // A function with an object behind it may be a whole service (ImportDispatcher::set_direct): it finds the PC
        // and ITSTATE at the trap, as it would when the dispatcher called it.
        cpu.pc = op->self_key;
        cpu.a32_itstate = op->self_it;
        if (!function->run_with(cpu, memory, function->context)) return a32::fast_stop(op, Declined, credit);
    } else if (!function->run(cpu, memory)) {
        return a32::fast_stop(op, Declined, credit);
    }
    ++function->calls;
    // Back to the caller, in its block when that was entered lately. The op's charge comes back: nothing retired.
    const bool follows = function->follows_pc;
    const std::uint64_t key = follows ? cpu.pc : a32::key_from_target(static_cast<std::uint32_t>(cpu.registers[14]));
    const std::uint8_t it = follows ? cpu.a32_itstate : std::uint8_t{0};
    credit += op->remaining;
    const a32::FastRecent& seen = op->recent[a32::fast_recent_index(key, it)];
    if (seen.tag == a32::fast_tag(key, it) && credit >= seen.entry->remaining) [[likely]] {
        credit -= seen.entry->remaining;
        UML_A32_FAST_GO(seen.entry);
    }
    cpu.pc = key;
    cpu.a32_itstate = it;
    return a32::fast_stop(op, fast_inline_return, credit);
}
// The last FastOp of every block: the PC is the instruction after the block's last. Once the block loop has stored
// the block that starts there in `link`, execution goes on in it without returning to the loop.
FastStop terminator(CpuState& cpu, const FastOp* op, Memory& memory, std::int64_t credit) {
    const FastOp* const next = op->link;
    if (next != nullptr && credit >= next->remaining) [[likely]] {
        credit -= next->remaining;
        UML_A32_FAST_GO(next);
    }
    (void)cpu;
    (void)memory;
    return a32::fast_stop(op, a32::fast_end, credit);
}
[[nodiscard]] Event map_event(a32::StepEvent event) noexcept {
    switch (event) {
    case a32::StepEvent::retired: return Event::retired;
    case a32::StepEvent::supervisor_call: return Event::supervisor_call;
    case a32::StepEvent::breakpoint: return Event::breakpoint;
    case a32::StepEvent::undefined: return Event::undefined_instruction;
    case a32::StepEvent::memory_fault: return Event::memory_fault;
    case a32::StepEvent::pc_alignment: return Event::pc_alignment;
    default: return Event::unsupported_instruction;
    }
}
// A block is found by its first PC key and the ITSTATE it was decoded in (a32::fast_tag).
constexpr std::uint64_t empty_tag = ~std::uint64_t{0};
[[nodiscard]] constexpr std::uint64_t tag_of(std::uint64_t key, std::uint8_t itstate) noexcept { return a32::fast_tag(key, itstate); }
[[nodiscard]] constexpr std::size_t hash_of(std::uint64_t tag) noexcept {
    return static_cast<std::size_t>(((tag ^ (tag >> 13) ^ (tag >> 41)) * 0x9e3779b97f4a7c15ULL) >> 40);
}
}

[[nodiscard]] std::uint32_t insn_halfword(const std::byte* host) noexcept {
    std::uint16_t value{};
    std::memcpy(&value, host, 2);
    return value;
}
struct BlockRunner::Impl {
    Impl(Runtime& runtime) : memory(runtime.memory), cpu(runtime.cpu), adapter(memory, cpu),
                             profile(a32::FeatureSet{}), slots(initial_slots),
                             scratch(std::make_unique<FastOp[]>(max_block + 1)) {}
    Memory& memory;
    CpuState& cpu;
    Adapter adapter;
    a32::Profile profile;
    std::uint64_t generation{};
    // The FastOps of all blocks, in chunks: a block is `length` FastOps and its terminator, contiguous. Blocks
    // built one after another (code that runs together) lie next to each other.
    static constexpr std::size_t chunk_ops = 4096;
    std::vector<std::unique_ptr<FastOp[]>> chunks;
    std::size_t chunk_used{chunk_ops};  // of the last chunk; full, so the first block allocates one
    std::deque<Entry> generic;          // referenced by FastOps; a deque keeps them in place
    // Open addressing, at most half full: every cached block stays reachable until the next flush.
    struct Slot {
        std::uint64_t tag{empty_tag};
        const FastOp* entry{};
    };
    std::vector<Slot> slots;
    std::size_t blocks{};
    // The blocks the loop entered last (a32::FastRecent): small enough to stay in the first-level cache, where
    // `slots` (megabytes, probed at random) is not. Transfers the handlers cannot link (returns, calls through a
    // register) go to the same few targets; the handlers look here themselves, and so does the loop.
    static constexpr std::size_t recent_count = a32::fast_recent_count;
    std::unique_ptr<a32::FastRecent[]> recent{std::make_unique<a32::FastRecent[]>(recent_count)};
    [[nodiscard]] static constexpr std::size_t recent_index(std::uint64_t key, std::uint8_t itstate) noexcept {
        return a32::fast_recent_index(key, itstate);
    }
    std::size_t entries{};  // FastOps held by `chunks`
    std::uint64_t flushes{};  // every flush, whoever asked; lets the block loop see that its FastOps are gone
    std::uint64_t capacity_flushes{};
    std::vector<std::uint64_t> generic_forms = std::vector<std::uint64_t>(a32::kFormCount);
    std::unordered_map<std::uint64_t, InlineFunction*> inlines;  // by the key of the function's first instruction
    // Where a block runs when the budget ends inside it or its links must not be followed: a copy of its FastOps.
    std::unique_ptr<FastOp[]> scratch;

    void flush() noexcept {
        chunks.clear();
        chunk_used = chunk_ops;
        generic.clear();
        entries = 0;
        blocks = 0;
        slots.assign(initial_slots, Slot{});
        std::fill_n(recent.get(), recent_count, a32::FastRecent{});
        ++flushes;
    }
    [[nodiscard]] const FastOp* find(std::uint64_t tag) const noexcept {
        const std::size_t mask = slots.size() - 1;
        for (std::size_t i = hash_of(tag) & mask;; i = (i + 1) & mask) {
            if (slots[i].tag == tag) return slots[i].entry;
            if (slots[i].tag == empty_tag) return nullptr;
        }
    }
    void insert(std::uint64_t tag, const FastOp* entry) {
        if ((blocks + 1) * 2 > slots.size()) {
            std::vector<Slot> old(slots.size() * 2);
            old.swap(slots);
            for (const Slot& slot : old)
                if (slot.tag != empty_tag) place(slot.tag, slot.entry);
        }
        place(tag, entry);
        ++blocks;
    }
    void place(std::uint64_t tag, const FastOp* entry) noexcept {
        const std::size_t mask = slots.size() - 1;
        std::size_t i = hash_of(tag) & mask;
        while (slots[i].tag != empty_tag) i = (i + 1) & mask;
        slots[i] = {tag, entry};
    }
    // Returns nullptr when not even one instruction can be fetched and decoded
    // into a block; the caller then runs Runtime::step(), which reports why.
    const FastOp* build(std::uint64_t key, std::uint8_t itstate) {
        const bool thumb = a32::key_is_thumb(key);
        std::array<FastOp, max_block + 1> ops;
        std::vector<std::pair<std::size_t, Entry>> without_handler;  // index in `ops`
        std::size_t count = 0;
        std::uint32_t pc = a32::key_pc(key);
        std::uint8_t it = itstate;
        while (count < max_block) {
            a32::Instruction insn;
            std::uint32_t word = 0;
            std::uint32_t length = 4;
            const std::byte* host = memory.translate(pc, MemoryAccess::execute);
            if (!host) break;
            if (!thumb) {
                std::memcpy(&word, host, 4);
                insn = a32::decode_a32(word, profile);
            } else {
                std::uint16_t first{}, second{};
                std::memcpy(&first, host, 2);
                const bool wide = a32::thumb_length(first) == 4U;
                if (wide) {
                    const std::byte* tail = memory.translate(pc + 2U, MemoryAccess::execute);
                    if (!tail) break;
                    std::memcpy(&second, tail, 2);
                }
                length = wide ? 4 : 2;
                if (wide && vfp::is_t32_vfp(first, second)) break;  // Runtime::step() executes it
                insn = a32::decode_thumb(wide ? std::uint32_t{first} << 16 | second : std::uint32_t{first} << 16,
                                         a32::ItState{it}, profile);
            }
            const auto& info = insn.info();
            const bool route = !thumb && (!insn.legal() || !a32::a32_semantics_covers(insn.form) ||
                                          (info.traits & a32::trait::fp_state) != 0 ||
                                          info.check != a32::Check::none);
            const std::uint64_t self_key = thumb ? a32::t32_key(pc) : a32::a32_key(pc);
            const std::uint32_t next = pc + length;
            const std::uint64_t next_key = thumb ? a32::t32_key(next) : a32::a32_key(next);
            FastOp& fast = ops[count];
            fast = {};
            if (thumb ? (it == 0 && length == 2 && insn_halfword(host) == udf_thumb) : word == udf_arm) {
                fast.run = undefined_trap;
                fast.imm = thumb ? udf_thumb : udf_arm;
                if (count == 0) {
                    if (const auto found = inlines.find(key); found != inlines.end()) {
                        fast.run = inline_call<fast_undefined_trap>;
                        fast.key = reinterpret_cast<std::uintptr_t>(found->second);
                    }
                }
                fast.self_key = self_key;
                fast.self_it = it;
                ++count;
                it = insn.next_it.bits();
                pc = next;
                break;
            }
            // A routed word is offered to the VFP executor first, so only its handlers may take it.
            if (route ? !vfp::prepare_fast(word, pc, fast) : !a32::prepare_fast(insn, self_key, fast)) {
                fast = {};
                fast.run = generic_marker;
                without_handler.emplace_back(count, Entry{insn, a32::prepare_a32(insn), next_key, pc, word, route});
            }
            fast.self_key = self_key;
            fast.self_it = it;
            ++count;
            it = insn.next_it.bits();
            pc = next;
            // Execution leaves a block as soon as the PC is not the next entry's, so where a block ends here only
            // decides how much is decoded ahead. The traits are per form ("may write the PC"), not per
            // instruction: a conditional branch or an ALU/load form that might target the PC continues, and the
            // block stops at an exception or at an unconditional transfer.
            if (!insn.legal() || (info.traits & a32::trait::exception) != 0) break;
            const bool always = insn.cond == 14 && !insn.in_it;
            if (always && (info.traits & (a32::trait::branch | a32::trait::interwork)) != 0) break;
            if (always && (info.traits & a32::trait::alu_pc) != 0 && insn.operands.d == 15) break;
            if (always && (info.traits & a32::trait::load_pc) != 0 &&
                (insn.operands.t == 15 || (insn.operands.registers & 0x8000U) != 0)) break;
        }
        if (count == 0) return nullptr;
        // The terminator stands for the instruction after the last one decoded.
        ops[count] = {};
        ops[count].run = terminator;
        ops[count].self_key = thumb ? a32::t32_key(pc) : a32::a32_key(pc);
        ops[count].self_it = it;
        FastOp* const kept = keep(ops.data(), count, tag_of(key, itstate));
        for (auto& [index, entry] : without_handler) {
            generic.push_back(std::move(entry));
            kept[index].key = reinterpret_cast<std::uintptr_t>(&generic.back());
        }
        return kept;
    }
    // The one-op block of a PC that is not executable: the inline function bound to it, or the fetch fault.
    const FastOp* build_trap(std::uint64_t key, std::uint8_t itstate) {
        std::array<FastOp, 2> ops{};
        ops[0].run = fetch_fault;
        ops[0].self_key = key;
        ops[0].self_it = itstate;
        if (const auto found = inlines.find(key); found != inlines.end()) {
            ops[0].run = inline_call<fast_fetch_fault>;
            ops[0].key = reinterpret_cast<std::uintptr_t>(found->second);
        }
        ops[1].run = terminator;  // never reached: the op above always leaves
        ops[1].self_key = key;
        ops[1].self_it = itstate;
        return keep(ops.data(), 1, tag_of(key, itstate));
    }
    // Stores `count` FastOps and the terminator after them as the block `tag`.
    FastOp* keep(FastOp* ops, std::size_t count, std::uint64_t tag) {
        const std::size_t size = count + 1;
        if (entries + size > max_entries) { flush(); ++capacity_flushes; }
        if (chunk_used + size > chunk_ops) {
            chunks.push_back(std::make_unique<FastOp[]>(chunk_ops));
            chunk_used = 0;
        }
        FastOp* const kept = chunks.back().get() + chunk_used;
        for (std::size_t i = 0; i < size; ++i) {
            ops[i].remaining = static_cast<std::uint8_t>(count - i);
            ops[i].recent = recent.get();
            kept[i] = ops[i];
        }
        insert(tag, kept);
        chunk_used += size;
        entries += size;
        return kept;
    }
};

BlockRunner::BlockRunner(Runtime& runtime) : impl_(std::make_unique<Impl>(runtime)), runtime_(runtime) {}
BlockRunner::~BlockRunner() = default;
void BlockRunner::flush() noexcept { impl_->flush(); ++stats_.flushes; }
void BlockRunner::set_inline(std::uint64_t key, InlineFunction* function) {
    if (function != nullptr) impl_->inlines[key] = function;
    else impl_->inlines.erase(key);
    flush();
}

// Runs blocks until an event, the budget, or (when `Single`) the end of the first block.
template <bool Single>
Result BlockRunner::execute(std::uint64_t budget) noexcept {
    auto& d = *impl_;
    if (budget == 0) return {Event::budget_exhausted, 0};
    if (d.generation != d.memory.code_generation()) {
        d.generation = d.memory.code_generation();
        flush();
    }
    // The budget left (FastOp: charged per block, the unused part given back). A budget beyond 2^61 instructions
    // is cut to that.
    constexpr std::int64_t most = std::int64_t{1} << 61;
    const std::int64_t initial = budget > static_cast<std::uint64_t>(most) ? most : static_cast<std::int64_t>(budget);
    std::int64_t credit = initial;
    const auto retired = [&] { return static_cast<std::uint64_t>(initial - credit); };
    // With `Single` the handlers see a credit so far below zero that no link is followed.
    constexpr std::int64_t unlinked = Single ? std::int64_t{1} << 62 : 0;
    // Block entries are counted in a register and added to the statistics once, when the run ends.
    struct Entries {
        std::uint64_t& total;
        std::uint64_t count{};
        ~Entries() { total += count; }
    } entries{stats_.block_entries};
    // Locals, so the handler calls do not force reloads through `d`.
    CpuState& cpu = d.cpu;
    Memory& memory = d.memory;
    FastOp* const scratch = d.scratch.get();
    const auto in_scratch = [&](const FastOp* op) { return op >= scratch && op <= scratch + max_block; };
    // The FastOp the run last left through for a target that never changes (a direct branch, a terminator); the
    // block found next is stored as its link.
    FastOp* link_from = nullptr;
    while (true) {
        const std::uint64_t key = cpu.pc;
        const std::uint8_t it = cpu.a32_itstate;
        const FastOp* op = nullptr;
        const std::uint64_t tag = tag_of(key, it);
        if (const a32::FastRecent& recent = d.recent[Impl::recent_index(key, it)]; recent.tag == tag) [[likely]] {
            op = recent.entry;  // only canonical keys are stored
            ++entries.count;
        } else if (a32::key_is_canonical(key)) {
            op = d.find(tag);
            if (op != nullptr) {
                ++entries.count;
            } else {
                const std::uint64_t flushes = d.flushes;
                const bool fetches = d.memory.translate(a32::key_pc(key), MemoryAccess::execute) != nullptr;
                try { op = fetches ? d.build(key, it) : d.build_trap(key, it); } catch (...) { op = nullptr; }
                // build() may have flushed the cache, and with it the FastOp to link from.
                if (d.flushes != flushes) link_from = nullptr;
                if (op != nullptr) {
                    ++stats_.blocks_built;
                    stats_.capacity_flushes = d.capacity_flushes;
                }
            }
            if (op != nullptr) d.recent[Impl::recent_index(key, it)] = {tag, op};
        }
        if (op == nullptr) {
            ++stats_.slow_steps;
            auto result = runtime_.step();
            credit -= static_cast<std::int64_t>(result.retired);
            if (result.event != Event::retired) { result.retired = retired(); return result; }
            if (Single) return {Event::retired, retired()};
            if (credit <= 0) return {Event::budget_exhausted, retired()};
            link_from = nullptr;
            continue;
        }
        if (link_from != nullptr) {
            link_from->link = op;
            link_from = nullptr;
        }
        // Charge the block. When the budget ends inside it, a copy cut to the budget runs instead.
        const std::int64_t length = op->remaining;
        if (credit >= length) {
            credit -= length;
        } else {
            const auto count = static_cast<std::size_t>(credit);
            for (std::size_t i = 0; i < count; ++i) {
                scratch[i] = op[i];
                scratch[i].remaining = static_cast<std::uint8_t>(count - i);
            }
            scratch[count] = {};
            scratch[count].run = terminator;
            scratch[count].recent = d.recent.get();
            scratch[count].self_key = op[count].self_key;
            scratch[count].self_it = op[count].self_it;
            op = scratch;
            credit = 0;
        }
        // Fast handlers do not store the PC or ITSTATE. Where the run comes back before an instruction (one without
        // a fast handler, one that fell back, a trap, the terminator) they are that FastOp's own; a handler that
        // transferred control wrote them itself.
        while (true) {
            FastStop stop = op->run(cpu, op, memory, credit - unlinked);
#if !UML_A32_FAST_THREADED
            while (stop.code() == a32::fast_continue) {
                const FastOp* const next = stop.op();
                stop = next->run(cpu, next, memory, stop.credit);
            }
#endif
            credit = stop.credit + unlinked;
            op = stop.op();
            const unsigned code = stop.code();
            if (code == a32::fast_jump || code == fast_inline_return) break;
            if (code == a32::fast_jump_link) {
                if (!Single && !in_scratch(op)) link_from = const_cast<FastOp*>(op);
                break;
            }
            cpu.pc = op->self_key;
            cpu.a32_itstate = op->self_it;
            if (code == a32::fast_end) {
                if (!Single && !in_scratch(op)) link_from = const_cast<FastOp*>(op);
                break;
            }
            if (code == a32::fast_fallback) {
                // Nothing changed. Runtime::step() executes the instruction or reports its event.
                ++stats_.fallbacks;
                auto result = runtime_.step();
                if (result.event != Event::retired) {
                    credit += op->remaining;
                    result.retired += retired();
                    return result;
                }
                if (cpu.pc != op[1].self_key) { credit += op->remaining - 1; break; }
                ++op;
                continue;
            }
            if (code != a32::fast_generic) [[unlikely]] {
                // A fetch fault, or UDF #0: reported as Runtime::step() does, with the PC at the instruction.
                credit += op->remaining;
                if (code == fast_fetch_fault)
                    return {Event::memory_fault, retired(), a32::key_pc(cpu.pc), 0, MemoryAccess::execute, false};
                return {Event::undefined_instruction, retired()};
            }
            // fast_generic: an instruction without a fast handler.
            const Entry* const e = reinterpret_cast<const Entry*>(static_cast<std::uintptr_t>(op->key));
            ++stats_.generic;
            ++d.generic_forms[static_cast<std::size_t>(e->insn.form)];
            bool executed = false;
            if (e->route_vfp) {
                const auto vfp_done = vfp::execute_a32(cpu, memory, e->word, e->pc);
                if (vfp_done.kind == vfp::Execution::Kind::fault) {
                    credit += op->remaining;
                    return {Event::memory_fault, retired(), vfp_done.address, 0, vfp_done.access, vfp_done.alignment};
                }
                if (vfp_done.kind == vfp::Execution::Kind::unsupported) {
                    credit += op->remaining;
                    return {Event::unsupported_instruction, retired(), e->pc, e->word, MemoryAccess::execute, false, vfp_done.reason};
                }
                executed = vfp_done.kind == vfp::Execution::Kind::retired;
            }
            if (!executed) {
                const auto result = e->prepared.run ? e->prepared.run(cpu, e->insn, d.adapter, e->prepared.info)
                                                    : a32::execute_a32(cpu, e->insn, d.adapter);
                if (result.event != a32::StepEvent::retired) [[unlikely]] {
                    const Event event = map_event(result.event);
                    credit += op->remaining;
                    return {event, retired() + (event == Event::supervisor_call ? 1U : 0U), result.fault_address,
                            result.syndrome, result.access, result.alignment};
                }
            }
            if (cpu.pc != e->next_key) { credit += op->remaining - 1; break; }
            ++op;
        }
        if (Single) return {Event::retired, retired()};
        if (credit <= 0) return {Event::budget_exhausted, retired()};
    }
}

std::vector<std::pair<std::string, std::uint64_t>> BlockRunner::generic_forms() const {
    std::vector<std::pair<std::string, std::uint64_t>> out;
    for (std::size_t i = 0; i < impl_->generic_forms.size(); ++i)
        if (impl_->generic_forms[i] != 0) out.emplace_back(a32::kForms[i].name, impl_->generic_forms[i]);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
}
Result BlockRunner::step_block(std::uint64_t budget) noexcept { return execute<true>(budget); }
Result BlockRunner::run(std::uint64_t budget) noexcept { return execute<false>(budget); }
}
