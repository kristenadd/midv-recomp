// MIPS III / IV CPU (QED R5000, little endian), as the Atari Seattle board has it (California Speed). The behaviour follows
// MAME's mips3 core (src/devices/cpu/mips/mips3.cpp, mips3com.cpp; BSD-3-Clause, copyright-holders: Aaron Giles): the same
// exceptions, COP0 registers, TLB, FPU and cycle counts. It is written for the static recompilation: every instruction is a
// small inline handler in mips3_ops.h, and the interpreter (mips3.cpp) and the recompiled blocks call the same handlers, so
// both run the same code. A block is a run of instructions up to a branch and its delay slot; interrupts are taken between
// blocks, in both.
#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../emu/mame_sched.h"

namespace mips {

enum : int {
	COP0_Index = 0, COP0_Random = 1, COP0_EntryLo0 = 2, COP0_EntryLo1 = 3, COP0_Context = 4, COP0_PageMask = 5, COP0_Wired = 6,
	COP0_BadVAddr = 8, COP0_Count = 9, COP0_EntryHi = 10, COP0_Compare = 11, COP0_Status = 12, COP0_Cause = 13, COP0_EPC = 14,
	COP0_PRId = 15, COP0_Config = 16, COP0_LLAddr = 17, COP0_WatchLo = 18, COP0_WatchHi = 19, COP0_XContext = 20,
	COP0_ECC = 26, COP0_CacheErr = 27, COP0_TagLo = 28, COP0_TagHi = 29, COP0_ErrorPC = 30
};

enum : int {
	EXC_INTERRUPT = 0, EXC_TLBMOD = 1, EXC_TLBLOAD = 2, EXC_TLBSTORE = 3, EXC_ADDRLOAD = 4, EXC_ADDRSTORE = 5,
	EXC_BUSERRI = 6, EXC_BUSERRD = 7, EXC_SYSCALL = 8, EXC_BREAK = 9, EXC_INVALIDOP = 10, EXC_BADCOP = 11,
	EXC_OVERFLOW = 12, EXC_TRAP = 13, EXC_FPE = 15,
	EXC_TLBLOAD_FILL = 16, EXC_TLBSTORE_FILL = 17   // (MAME's fake fill exceptions: the TLB refill vector)
};

constexpr uint32_t SR_IE = 0x00000001, SR_EXL = 0x00000002, SR_ERL = 0x00000004, SR_KSU_MASK = 0x00000018,
	SR_KSU_KERNEL = 0, SR_KSU_USER = 0x10, SR_BEV = 0x00400000, SR_FR = 0x04000000, SR_COP0 = 0x10000000, SR_COP1 = 0x20000000;
constexpr uint32_t TLB_GLOBAL = 0x01;

// the virtual TLB's flags (MAME's vtlb): low 12 bits of an entry, the physical page in the upper 20
constexpr uint32_t VT_READ = 0x01, VT_WRITE = 0x02, VT_FETCH = 0x04, VT_VALID = 0x08, VT_FIXED = 0x100;

constexpr int REG_HI = 32, REG_LO = 33;
constexpr int TLB_ENTRIES = 48;

// what a handler did: go on with the next instruction, an exception was taken (pc is the vector), or a branch-likely was
// not taken (its delay slot is skipped)
// (R_SLOW: only the recompiled blocks' short memory handlers, mips3_ops.h `fast`: the access is not plain memory and
//  nothing was done; the instruction is run the full way)
enum : int { R_OK = 0, R_EXC = 1, R_NULLIFY = 2, R_SLOW = 3 };

constexpr int kLeanBias = 0x20000000;   // (mips3_lean.h)

class Mips3;
using block_fn = void (*)(Mips3 &);

// The physical address space, as the board gives it: 4 KB pages that are plain memory (a host pointer; writable or not),
// everything else through the handlers. 64-bit accesses go to the handlers as two 32-bit ones, the low word first.
struct PhysBus
{
	std::function<uint32_t(uint32_t addr, uint32_t mask)> read32;
	std::function<void(uint32_t addr, uint32_t data, uint32_t mask)> write32;
};

class Mips3
{
public:
	Mips3();
	~Mips3();

	// ---- configuration (before reset) ----
	uint32_t clock = 150000000;        // R5000LE at SYSTEM_CLOCK * 3 (50 MHz)
	uint32_t system_clock = 50000000;
	uint32_t icache_size = 16384, dcache_size = 16384;
	// plain memory: physical [base, base+size) at host `mem`; writable or not
	void map_ram(uint32_t base, uint32_t size, uint8_t *mem, bool writable);
	// (the other physical addresses: `bus`, below the state)
	void attach(msched::scheduler &s, msched::exec_device &e);

	void reset();
	// run until icount <= 0 (the scheduler's execute call)
	void run(int cycles);
	void set_irq_line(int line, int state);   // MIPS3_IRQ0..5

	// A hook at a block's address (an enhancement's change of the game's state, e.g. at a routine's entry): `fn` runs right
	// before the block that starts at `pc` runs, interpreted or recompiled alike (the run loop calls it). It does not run
	// when the address is reached inside a block (only a branch's, jump's or call's target, or an exception's return, begin
	// one). Without hooks this costs one test per block.
	// (idles: a hook that does nothing while hooks_idle is set; the lean blocks run on past it then)
	void add_pc_hook(uint32_t pc, std::function<void(Mips3 &)> fn, bool idles = false)
	{
		if (idles) m_idle_hooks.push_back(pc);
		m_pc_hooks[pc] = std::move(fn);
		m_hook_bits |= 1ull << ((pc >> 2) & 63);
		unchain(pc);
		for (auto &l : m_lean) lean_unknown(l.second);
		clear_fast_slots();
	}
	void clear_pc_hooks() { m_pc_hooks.clear(); m_hook_bits = 0; clear_fast_slots(); }

	// MAME's DRC hotspots: when the instruction at `pc` (with word `opcode`) runs, `cycles` more are eaten
	void add_hotspot(uint32_t pc, uint32_t opcode, uint32_t cycles);

	// ---- the state (public: the handlers and the recompiled blocks use it) ----
	// (plain members only, up to wfast: a recompiled module, compiled with another library, finds them at the same places;
	// the generated files check that, mips3_recomp.cpp)
	uint64_t r[34] = {};               // 0..31, HI, LO
	uint64_t cpr0[32] = {};
	uint64_t cpr1[32] = {};
	uint64_t ccr1[32] = {};
	uint8_t cf1[8] = {};               // FPU condition codes
	uint32_t pc = 0;                   // the next instruction to run
	uint32_t nextpc = ~0u;             // a branch taken: where to go after the delay slot
	int icount = 0;
	uint32_t llbit = 0, lladdr = 0;
	uint64_t count_zero_time = 0, random_zero_time = 0;
	int compare_armed = 0;
	// MAME's DRC takes interrupts when a time slice starts and after ERET (compiler.checkints), not between blocks
	bool checkints = false;
	int badcop_value = 0;
	bool user_check = false;           // SR says a user / supervisor mode access must be checked (KSU set, EXL and ERL clear)
	// A block's bookkeeping (block_end, mips3_ops.h), done by the run loop and by a recompiled chunk that goes on with its
	// next block without the run loop.
	// The PC version's overclock: q4 / 4 times the instructions in the same emulated time (4: the board's own clock; the
	// enhancements' extra work, Seattle::run_frame). Each block's cycles are partly given back to the slice, unless a
	// device ended the slice in it (abort, eat: slice_break).
	int overclock_q4 = 4;
	uint32_t slice_break = 0;          // set by the scheduler when a device ends the slice (exec_device::breakptr)
	int oc_rest = 0;                   // the overclock's fraction of a cycle carried to the next block
	int block_before = 0;              // the count when the block began
	uint64_t blocks_run = 0;           // (statistics)
	// a chunk may go on with its next block (the CPU that registered the blocks first: their flags are the module's)
	bool chain = false;
	// set by a recompiled block that left at an instruction whose memory access is not plain memory (R_SLOW), pc at that
	// instruction: the run loop interprets the rest of the block. Bits 0-1 - 1: from pc to the block's end; 2: pc is the
	// delay slot of a branch already run. From bit 2: the cycles of the block's instructions before pc, not yet taken
	// from icount (a block's cycles are taken at its end: the device the access goes to sees the time of its start)
	uint32_t resume = 0;

	struct TlbEntry { uint64_t page_mask = 0, entry_hi = 0, entry_lo[2] = {}; };
	TlbEntry tlb[TLB_ENTRIES];

	alignas(8) uint32_t *vtlb = nullptr;          // virtual page -> physical page | flags  (1 << 20 entries)
	alignas(8) uint8_t **rfast = nullptr;         // physical page -> host memory, or nullptr (1 << 20 entries)
	alignas(8) uint8_t **wfast = nullptr;         // the same for writes (nullptr: read only, or a page with recompiled code)
	// The two steps above as one, for the recompiled blocks (mips3_ops.h `fast`): virtual page -> the host address of
	// its memory minus the page's own address (host = entry + address), or 0 where vtlb and rfast / wfast do not both
	// allow the access. With user_check on, both point to an empty table: every access the long way.
	alignas(8) uintptr_t *vr = nullptr;
	alignas(8) uintptr_t *vw = nullptr;

	// (the lean generator's blocks, mips3_lean.h: the conventions are explained there)
	uint8_t *lean_ram = nullptr;       // host memory of the RAM at 80000000, less that address; nullptr: not all of it is mapped
	uint32_t lean_exc = 0, lean_recheck = 0;
	int lean_bias = 0, lean_pre = 0, lean_pre_ic = 0;
	void (*lean_write)(void *ctx, uint32_t pa, uint32_t data, uint32_t mask) = nullptr;   // (bus.write32 as a plain call: the lean blocks' writes to a device)
	void *lean_write_ctx = nullptr;
	uint32_t hooks_idle = 0;                          // (set by the owner between two runs: add_pc_hook)

	PhysBus bus;                       // the physical addresses that are not plain memory (map_ram)

	// ---- the recompiled code (mips3_recomp.cpp) ----
	// chain: the block's flag in its module - set while the block is known to hold memory's words and no hook stands at
	// its address: a block of the same chunk that ends with a branch there goes on with it without the run loop
	struct Block { uint32_t pc; uint32_t words; const uint32_t *code; block_fn fn; uint8_t *chain; };
	// a block for a pc: compiled in, checked against memory; nullptr: interpret
	block_fn find_block(uint32_t pc);
	void register_blocks(const Block *blocks, size_t n);
	// The lean generator's blocks: a chunk's blocks go on to each other without a test of their own as long as all of its
	// words are memory's and no hook stands in it but those the generator knew (`hooks`, which end a chunk's run anyway).
	// Block::chain of such a block is its chunk's flag, used here as the chunk's name only.
	struct Hotspot { uint32_t opcode, cycles; };
	// top: the chunk stores into the RAM above this address without a look at the page table: such chunks and protected pages
	// up there (the boot ROM's loader and what else runs there before the game does) do not go together - when one is to be
	// used, the others are forgotten (lean_high). 0: a chunk that looks at the table.
	// parts: the pieces of the program the function is made of, this entry and the ones after it (their chain is the same;
	// the hooks are at the first).
	struct LeanChunk { uint32_t pc; uint32_t words; const uint32_t *code; uint8_t *chain; uint32_t top; const uint32_t *hooks; uint32_t nhooks; uint32_t parts; };
	void register_lean(const LeanChunk *chunks, size_t n, uint32_t ram_size);
	// (a profile's names: every function of the registered blocks - a chunk of the module - with the lowest address of
	// its blocks, sorted by the function's address)
	std::vector<std::pair<uintptr_t, uint32_t>> chunk_functions() const;
	bool use_blocks = true;            // (tests) false: interpret everything
	bool strict = false;               // a static program: a missing block stops the machine (stopped_reason)
	std::string stopped_reason;
	uint64_t exc_counts[32] = {};      // exceptions taken, by code (statistics)
	uint64_t insns_interpreted = 0, blocks_missing = 0;
	uint64_t side_exits = 0;           // blocks whose end the interpreter ran (resume; statistics)
	// a write into a page that holds recompiled code: the page's blocks are checked again at their next use
	void code_page_written(uint32_t ppage);
	// a device (DMA) wrote memory behind the CPU's back: blocks on that page are checked again
	void host_wrote(uint32_t pa) { if (m_wfast_saved[pa >> 12]) code_page_written(pa >> 12); }
	// the owner remaps memory: every fast page goes, every block is checked again (then map_ram anew)
	void clear_fast_maps();
	// (recompiler) every block start seen while interpreting
	std::function<void(uint32_t pc)> on_block_start;
	// (recompiler) an instruction's access went to a device or into a protected page: its address
	std::function<void(uint32_t ipc)> on_slow_access;

	// ---- helpers the handlers use ----
	uint64_t total_cycles() const;
	msched::attotime cycles_to_attotime(uint64_t c) const;
	void generate_exception(int exception, uint32_t ipc);
	void generate_tlb_exception(int exception, uint32_t address, uint32_t ipc);
	void address_error(int exception, uint32_t address, uint32_t ipc);
	bool check_irqs();                 // take an interrupt now if one is pending and enabled; true if taken
	uint64_t get_cop0_reg(int idx);
	bool set_cop0_reg(int idx, uint64_t val, uint32_t ipc);   // true: an interrupt was taken
	uint32_t get_cop1_creg(int idx);
	void set_cop1_creg(int idx, uint32_t val);
	void tlbr(); void tlbwi(); void tlbwr(); void tlbp();
	uint32_t get_random_index();
	void update_sr();

	uint32_t read32_slow(uint32_t pa, uint32_t mask);
	void write32_slow(uint32_t pa, uint32_t data, uint32_t mask);

	// interpret one block from pc (up to a branch's delay slot or an exception)
	void interpret_block(int cycles_before = 0);   // (cycles_before: of the block's instructions a recompiled block has run already)
	void interpret_delay_slot(int cycles_before);  // the delay slot at pc of a branch already run, and the branch taken (resume 2)
	int exec_one(uint32_t op, uint32_t ipc);   // one instruction (the handlers' dispatch)

	msched::exec_device *exec = nullptr;
	msched::scheduler *sched = nullptr;
	msched::timer *compare_timer = nullptr;
	int m_irq_lines = 0;

private:
	void vtlb_load(int entry, uint32_t count, uint32_t vaddr, uint32_t value);
	void tlb_map_entry(int index);
	void tlb_write_common(int index);
	uint32_t compute_config() const;

	std::unique_ptr<uint32_t[]> m_vtlb;
	std::unique_ptr<uint8_t *[]> m_rfast, m_wfast;
	std::unique_ptr<uintptr_t[]> m_vr, m_vw, m_vnone;   // vr / vw; the empty table of user_check (made when first needed)
	void fast_vpage(uint32_t vp);                 // vr / vw of a virtual page, from vtlb, rfast and wfast
	void fast_ppage(uint32_t pp);                 // of every virtual page that maps a physical page
	std::vector<uint8_t *> m_wfast_saved;         // a code page's write pointer while it is protected
	// per TLB entry slot (2 per entry, 2 fixed): the range it loaded, to unload
	struct VtlbSlot { uint32_t vpage = 0, count = 0; };
	VtlbSlot m_slots[2 * TLB_ENTRIES + 2];

	std::unordered_map<uint32_t, std::function<void(Mips3 &)>> m_pc_hooks;
	std::vector<uint32_t> m_idle_hooks;
	uint64_t m_hook_bits = 0;     // bit (pc >> 2) & 63 set for every hook's address


	std::unordered_map<uint32_t, Hotspot> m_hotspots;

	// state: 0 unchecked, 1 good, -1 differs from memory. alt: another block of the same address (code the program loads
	// over other code: the boot ROM's loader in RAM, then the game), an index into m_alt, -1 none
	struct BlockRef { const Block *b; int state; int alt; };
	std::unordered_map<uint32_t, BlockRef> m_blocks;
	std::vector<BlockRef> m_alt;
	bool check_block(BlockRef &ref);
	void unchain(uint32_t pc);    // the chain flags of the blocks at pc cleared
	void unchain_all();
	std::unordered_map<uint32_t, std::vector<uint32_t>> m_page_blocks;   // physical page -> block pcs
	// the blocks found last, by address: a direct-mapped cache in front of m_blocks (the run loop asks at every block). A
	// slot is emptied when its block is to be checked again (code_page_written), all of them when the blocks change.
	// (bit 0 of pc: a lean block that must come back to the run loop at its end)
	struct FastSlot { uint32_t pc; block_fn fn; };   // (pc's low bits: 1 a lean block with the bias, 2 a hook there: SLOT_*)
	enum : uint32_t { SLOT_LOOSE = 1, SLOT_HOOK = 2 };
	static constexpr uint32_t kFastSlots = 1u << 16;
	std::unique_ptr<FastSlot[]> m_fast;
	void clear_fast_slots() { for (uint32_t i = 0; i < kFastSlots; i++) m_fast[i] = FastSlot{ ~0u, nullptr }; }
	bool translate_fetch(uint32_t va, uint32_t &pa);
	struct LeanState { const LeanChunk *c; int state; };   // state: 0 unchecked, 1 good, -1 not
	std::unordered_map<const uint8_t *, LeanState> m_lean;
	std::unordered_map<uint32_t, std::vector<const uint8_t *>> m_page_lean;   // physical page -> the chunks known good there
	uint32_t m_lean_ram_size = 0;
	uint32_t m_lean_top = 0;                  // LeanChunk::top (one value in a module)
	std::vector<uint32_t> m_lean_high;        // the protected pages above it
	void lean_protected(uint32_t page);       // a page has been protected
	bool lean_good(const uint8_t *chain);
	void lean_unknown(LeanState &s);
	void lean_map();
	void run_lean();
public:
	const std::vector<uint32_t> &idle_hooks() const { return m_idle_hooks; }
	bool has_hook(uint32_t pc) const { return m_pc_hooks.count(pc) != 0; }
	std::vector<uint32_t> hook_addresses() const { std::vector<uint32_t> v; for (const auto &h : m_pc_hooks) v.push_back(h.first); return v; }
	const std::unordered_map<uint32_t, Hotspot> &hotspots() const { return m_hotspots; }
	uint32_t config_reg() const { return compute_config(); }
	bool fetch(uint32_t va, uint32_t &op);   // false: no mapping (no exception taken)
};

// the MIPS disassembler (mips3_dasm.cpp)
std::string disasm(uint32_t pc, uint32_t op);

} // namespace mips
