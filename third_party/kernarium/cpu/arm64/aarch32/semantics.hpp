// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "cpu/arm64/aarch32/decode.hpp"
#include "atlan/cpu_state.hpp"
#include "atlan/memory.hpp"

#include <cstddef>
#include <cstdint>

/*
 * Adapted integer subset of the engine-neutral AArch32 semantics: one C++
 * implementation of supported integer, memory and control instructions, on CpuState
 * alone, for the engines' slow paths and long tails and for the instruction
 * corpus's model lane. It includes no engine header, and reaches guest
 * memory only through the caller's A32Memory.
 *
 * One call executes one decoded instruction, with the architecture's fault
 * ordering:
 *  - a store writes nothing until every page it touches translates, except
 *    that STM, PUSH, VSTM and VPUSH store the words ahead of the one that
 *    faults and leave the base register as it was (the pseudocode's order);
 *  - a load, LDM and POP included, writes its registers last, so a fault
 *    leaves them as they were;
 *  - a fault reports the 32-bit architectural address, and the registers,
 *    PC and ITSTATE stay the instruction's own.
 */

namespace uml::cpu::arm64::aarch32 {

using CpuState = ::atlan::CpuState;

/*
 * Guest memory as the caller's engine reaches it. translate() returns the
 * host address of the guest byte at `address` (a 32-bit address, zero
 * extended) for `access`, valid through the end of its guest page
 * (DARWIN_UML_GUEST_PAGE_SIZE), or nullptr when the page does not translate
 * that way; it need not record a fault, since the library reports the
 * address and the access itself and the engine records them where its own
 * exit convention wants them. After a store has moved bytes the library
 * reports each host range it wrote to stored(), so an engine can invalidate
 * the reservations and the translated code they overlap.
 *
 * The exclusives and the acquire/release forms use the host pointer of a
 * translation for atomic accesses, so the pages translate() returns must be
 * real, shared host memory.
 */
class A32Memory {
public:
	[[nodiscard]] virtual std::byte *translate(std::uint64_t address,
		::atlan::MemoryAccess access) noexcept = 0;
	virtual void stored(std::byte *host, std::size_t size) noexcept = 0;

	/*
	 * The exclusive monitor, which an engine with its own reservation model
	 * overrides (a versioned reservation its fused exclusives and tracked
	 * stores share, for one). The library has checked the alignment and
	 * translated the address by the time it calls these: `address` is the
	 * 32-bit guest address, `host` its translation for the access, `size` 1,
	 * 2, 4 or 8.
	 *
	 * load_exclusive() loads the value (with acquire ordering for LDAEX) and
	 * records the reservation. store_exclusive() stores `value` (with release
	 * ordering for STLEX) and returns true when the reservation held, or
	 * returns false and stores nothing; either way the reservation is gone.
	 * After a store_exclusive() that returned true the library calls
	 * stored(). clear_exclusive() is CLREX. The ordinary loads and stores,
	 * LDA and STL included, never call them.
	 *
	 * The defaults are CpuState's record (exclusive_address, exclusive_key,
	 * exclusive_value, exclusive_value2, exclusive_version and
	 * exclusive_size) and a host compare-and-swap of the value the load
	 * recorded: the gadget engine's mechanism. Ordinary stores leave that
	 * monitor alone; the engine clears it where its own model does.
	 */
	[[nodiscard]] virtual std::uint64_t load_exclusive(CpuState &cpu,
		std::uint32_t address, std::byte *host, unsigned size, bool acquire) noexcept;
	[[nodiscard]] virtual bool store_exclusive(CpuState &cpu, std::uint32_t address,
		std::byte *host, unsigned size, std::uint64_t value, bool release) noexcept;
	virtual void clear_exclusive(CpuState &cpu) noexcept;

protected:
	A32Memory() = default;
	~A32Memory() = default;
	A32Memory(const A32Memory &) = default;
	A32Memory &operator=(const A32Memory &) = default;
};

enum class StepEvent : std::uint8_t {
	/* The instruction completed. PC (the key) holds the next instruction or
	 * the branch target, and ITSTATE the state after the instruction. */
	retired,
	/* SVC. PC is past the instruction and ITSTATE advanced; the immediate is
	 * in `syndrome`. */
	supervisor_call,
	/* BKPT. PC and ITSTATE stay the instruction's; its 16-bit immediate is
	 * in `syndrome`. */
	breakpoint,
	/* The instruction is UNDEFINED: the decoder rejected it, or it is a UDF
	 * that executes. Nothing changes. */
	undefined,
	/* A data abort or alignment fault at `fault_address` for `access`.
	 * Nothing changes except what the header comment lists. step_a32()
	 * also reports an instruction fetch that does not translate this way,
	 * with access `execute`. */
	memory_fault,
	/* step_a32() only: the PC is an A32 address with bit 1 set, which is not
	 * a canonical key (guest_key.hpp). Nothing executes; `fault_address` is
	 * the PC. */
	pc_alignment,
	/* The instruction is outside the library's contract (a form it does not
	 * cover): an internal error that changes nothing. */
	fatal,
};

struct StepResult final {
	StepEvent event{StepEvent::retired};
	/* For memory_fault: an alignment fault rather than a translation fault. */
	bool alignment{};
	::atlan::MemoryAccess access{::atlan::MemoryAccess::read};
	/* The 32-bit address of the first byte of the access that faulted. */
	std::uint32_t fault_address{};
	std::uint32_t syndrome{};
};

/*
 * Whether execute_a32() implements the form: every imported integer form that has
 * an operation. Any other form executes as fatal. The corpus's model lane
 * skips a case whose forms are not covered.
 */
[[nodiscard]] bool a32_semantics_covers(Form form) noexcept;

/*
 * Executes `instruction`, which decode_a32() or decode_thumb() returned for
 * the word at the PC key in `cpu.pc`, in the ITSTATE in `cpu.a32_itstate`
 * (the state the decode was made in). The registers are CpuState's AArch32
 * mapping (R0-R14 in x0-x14 zero extended, NZCV in nzcv, Q in a32_q, GE in
 * a32_ge_mask, FPSCR in fpcr, fpsr and a32_fpscr_nzcv, D registers in
 * vectors). A decoded-undefined instruction is the `undefined` event; an
 * instruction whose condition fails retires with no other effect.
 *
 * A taken branch to an A32 target with bit 1 set leaves that target in the
 * PC key, which is not a canonical key: the engine's next fetch raises the
 * PC alignment exit (guest_key.hpp). The exclusive monitor is A32Memory's
 * hooks, by default CpuState's record and a host compare-and-swap against
 * the value the load-exclusive recorded.
 */
[[nodiscard]] StepResult execute_a32(CpuState &cpu,
	const Instruction &instruction, A32Memory &memory) noexcept;

/*
 * An instruction whose dispatch was resolved ahead of time. prepare_a32()
 * performs the checks and table lookups that execute_a32() repeats on every
 * call (status, coverage, op_info, the operation switch) once, and returns the
 * handler to call with the same arguments plus `info`. `run` is null when the
 * instruction has no resolved handler (undefined or uncovered forms); callers
 * then use execute_a32(), which reports the event. The caller must have
 * verified key_is_aarch32(cpu.pc), as execute_a32() does. Results are
 * identical to execute_a32() for every instruction.
 */
struct PreparedInstruction final {
	using Run = StepResult (*)(CpuState &cpu, const Instruction &instruction,
		A32Memory &memory, const void *info) noexcept;
	Run run{};
	const void *info{};
};
[[nodiscard]] PreparedInstruction prepare_a32(const Instruction &instruction) noexcept;

/*
 * A pre-decoded instruction reduced to one specialised handler and the few
 * operands it reads (semantics_fast.cpp): the block cache's first choice for
 * the commonest integer, memory and branch instructions.
 *
 * The handlers of a block run as threaded code. A block is an array of
 * FastOps that ends with the caller's terminator, and a handler that retired
 * its instruction with the PC at the next one passes control straight to the
 * handler of the next FastOp (UML_A32_FAST_NEXT). It does not store the PC or
 * ITSTATE: every FastOp carries its own (`self_key`, `self_it`), and whoever
 * leaves the sequence writes them. A handler stops the sequence by returning
 * a FastStop that names a FastOp and why:
 *
 *   fast_fallback   the named instruction changed nothing and execute_a32()
 *                   must run it instead (a fault, or an access outside the
 *                   fast path)
 *   fast_end        the terminator: the PC is the terminator's own
 *   fast_jump       the named instruction retired and wrote the PC and ITSTATE
 *                   (a transfer to a PC only known now, whose block was not
 *                   in `recent`)
 *   fast_jump_link  the same for a transfer whose target never changes; the
 *                   caller may store the target block's first FastOp in
 *                   `link`, and the handler then goes there itself
 *   fast_generic    returned by the caller's own marker for an instruction
 *                   without a handler
 *
 * `credit` is the instruction budget, charged per block: whoever enters a
 * block subtracts its length (`remaining` of its first FastOp) and needs the
 * result to stay non-negative, and whoever leaves early gives back the
 * instructions that did not run. A handler that leaves after its own
 * instruction retired returns credit + remaining - 1; one that leaves before
 * it returns the credit unchanged and the caller adds `remaining`.
 *
 * The handlers reach guest memory through ::atlan::Memory directly and clear
 * the exclusive monitor after a store, as the runtime's A32Memory does.
 *
 * Where the compiler cannot guarantee tail calls (UML_A32_FAST_THREADED 0) a
 * handler returns fast_continue with the FastOp to run next, and the caller
 * calls it: the same handlers, one call deep.
 */
#if !defined(UML_A32_FAST_THREADED)
#if defined(__clang__) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::musttail)
#define UML_A32_FAST_THREADED 1
#endif
#endif
#endif
#if !defined(UML_A32_FAST_THREADED)
#define UML_A32_FAST_THREADED 0
#endif

inline constexpr unsigned fast_fallback = 0;
inline constexpr unsigned fast_end = 1;
inline constexpr unsigned fast_jump = 2;
inline constexpr unsigned fast_generic = 3;
/* 4 to 6 are the caller's own. */
inline constexpr unsigned fast_jump_link = 7;
inline constexpr unsigned fast_continue = 8;
inline constexpr std::uintptr_t fast_code_mask = 63;

struct FastOp;
/*
 * The blocks the caller entered last, by the low bits of the PC: a table small
 * enough to stay in the first-level cache. A handler that transfers control to
 * a PC only known at run time (a return, a call through a register, a load to
 * the PC) looks the target up here and goes on in its block; the caller fills
 * the table and empties it when it drops its blocks. A block is named by its
 * first PC key and the ITSTATE it was decoded in: a canonical key uses bits
 * 63, 62 and 0-32, so the ITSTATE fits above them, and ~0 is never such a tag.
 */
struct FastRecent final {
	std::uint64_t tag{~std::uint64_t{0}};
	const FastOp *entry{};
};
inline constexpr std::size_t fast_recent_count = 4096;
[[nodiscard]] constexpr std::uint64_t fast_tag(std::uint64_t key, std::uint8_t itstate) noexcept
{
	return key | std::uint64_t{itstate} << 48;
}
[[nodiscard]] constexpr std::size_t fast_recent_index(std::uint64_t key, std::uint8_t itstate) noexcept
{
	return static_cast<std::size_t>((key >> 2) ^ itstate) & (fast_recent_count - 1);
}
struct FastStop final {
	std::uintptr_t at{};	/* the FastOp's address | the reason */
	std::int64_t credit{};
	[[nodiscard]] const FastOp *op() const noexcept
	{
		return reinterpret_cast<const FastOp *>(at & ~fast_code_mask);
	}
	[[nodiscard]] unsigned code() const noexcept
	{
		return static_cast<unsigned>(at & fast_code_mask);
	}
};
struct alignas(64) FastOp final {
	/* Not noexcept: the compilers refuse a guaranteed tail call inside a
	 * noexcept function while exceptions are enabled. No handler throws. */
	using Run = FastStop (*)(CpuState &cpu, const FastOp *op,
		::atlan::Memory &memory, std::int64_t credit);
	Run run{};
	std::uint64_t self_key{};	/* the PC key of this instruction */
	std::uint64_t key{};
	const FastOp *link{};		/* see fast_jump_link */
	const FastRecent *recent{};	/* the caller's table, fast_recent_count long */
	std::uint32_t imm{};
	std::uint32_t imm2{};
	std::uint16_t cond_mask{};
	std::uint16_t registers{};
	std::uint8_t self_it{};		/* ITSTATE before this instruction */
	std::uint8_t remaining{};	/* instructions from this one to the end of the block */
	std::uint8_t d{};
	std::uint8_t n{};
	std::uint8_t m{};
	std::uint8_t shift_t{};
	std::uint8_t shift_n{};
	std::uint8_t carry{};
	bool add{};
	bool index{};
	bool wback{};
};
static_assert(sizeof(FastOp) == 64);

[[nodiscard]] inline FastStop fast_stop(const FastOp *op, unsigned code,
	std::int64_t credit) noexcept
{
	return {reinterpret_cast<std::uintptr_t>(op) | code, credit};
}

/* Inside a handler (parameters cpu, op, memory, credit): go on with `target`. */
#if UML_A32_FAST_THREADED
#define UML_A32_FAST_GO(target) \
	[[clang::musttail]] return (target)->run(cpu, (target), memory, credit)
#else
#define UML_A32_FAST_GO(target) \
	return ::uml::cpu::arm64::aarch32::fast_stop((target), \
		::uml::cpu::arm64::aarch32::fast_continue, credit)
#endif
/* The instruction retired and the next one follows. */
#define UML_A32_FAST_NEXT UML_A32_FAST_GO(op + 1)
/* The instruction retired and transfers to the PC key `target_key`, with the
 * next instruction's ITSTATE: into the target's block when `recent` has it and
 * the credit covers it, else back to the caller with both written. */
#define UML_A32_FAST_JUMP(target_key) \
	do { \
		const std::uint64_t fast_key = (target_key); \
		const std::uint8_t fast_it = op[1].self_it; \
		credit += op->remaining - 1; \
		const ::uml::cpu::arm64::aarch32::FastRecent &fast_seen = \
			op->recent[::uml::cpu::arm64::aarch32::fast_recent_index(fast_key, fast_it)]; \
		if (fast_seen.tag == ::uml::cpu::arm64::aarch32::fast_tag(fast_key, fast_it) \
			&& credit >= fast_seen.entry->remaining) [[likely]] { \
			credit -= fast_seen.entry->remaining; \
			UML_A32_FAST_GO(fast_seen.entry); \
		} \
		cpu.pc = fast_key; \
		cpu.a32_itstate = fast_it; \
		return ::uml::cpu::arm64::aarch32::fast_stop(op, \
			::uml::cpu::arm64::aarch32::fast_jump, credit); \
	} while (false)
/* The same for a target that is the same on every execution: through `link`
 * once the caller has stored it and while the credit covers the target block. */
#define UML_A32_FAST_BRANCH(target_key) \
	do { \
		credit += op->remaining - 1; \
		const ::uml::cpu::arm64::aarch32::FastOp *const fast_target = op->link; \
		if (fast_target != nullptr && credit >= fast_target->remaining) [[likely]] { \
			credit -= fast_target->remaining; \
			UML_A32_FAST_GO(fast_target); \
		} \
		cpu.pc = (target_key); \
		cpu.a32_itstate = op[1].self_it; \
		return ::uml::cpu::arm64::aarch32::fast_stop(op, \
			::uml::cpu::arm64::aarch32::fast_jump_link, credit); \
	} while (false)

/* Fills `out` for the instruction at PC key `key` (all but `self_it`,
 * `remaining`, `link` and `recent`, which are the caller's); false when the
 * instruction has no fast handler. */
[[nodiscard]] bool prepare_fast(const Instruction &instruction, std::uint64_t key,
	FastOp &out) noexcept;

/*
 * The single-instruction contract: fetches the instruction at the PC key in
 * `cpu.pc` through `memory` (access `execute`), decodes it against `profile`
 * in the ITSTATE in `cpu.a32_itstate`, and executes it. The engines decode
 * for themselves and call execute_a32(); this is the entry of the corpus's
 * model lane and the semantic tests, whose loop calls it until ITSTATE is
 * zero and so leaves an IT block exactly as the architecture does, one
 * instruction and one ITAdvance at a time. A fetch that does not translate
 * is a `memory_fault` for `execute` at the first byte that failed (for a
 * T32 instruction whose second halfword is on an unmapped page, the address
 * of that halfword), with the PC at the instruction.
 */
[[nodiscard]] StepResult step_a32(CpuState &cpu, A32Memory &memory,
	const Profile &profile) noexcept;

} // namespace uml::cpu::arm64::aarch32
