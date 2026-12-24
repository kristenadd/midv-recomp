// license:BSD-3-Clause
// copyright-holders:Aaron Giles
// Freestanding adaptation of MAME's TMS320C3x core for the Cruis'n USA PC port.
// The MAME device framework has been replaced by a flat page-table bus.
#pragma once

#include "../../compat/emu_compat.h"
#include <vector>
#include <string>
#include <memory>
#include "c3x_recomp_registry.h"

enum { TMS320C3X_IRQ0 = 0, TMS320C3X_IRQ1, TMS320C3X_IRQ2, TMS320C3X_IRQ3 };


// A special instruction (tms320c3x_device::jit_class) that names only RC or BK: it neither begins, moves nor ends a
// repeat block nor takes an interrupt, so a block goes on after it in repeat mode as well. (Cruis'n USA's polygon loops
// count RC down themselves where they skip a polygon: each such polygon ended its block there and the rest ran as a
// part.)
inline bool c3x_keeps_repeat(uint32_t op) { const uint32_t d = (op >> 16) & 31; return op >> 24 < 0x60 && (d == 27 || d == 19); }

class tms320c3x_device
{
	template <unsigned> friend struct c3x_recomp_part;   // (the recompiled blocks: the handlers and the registers)
	struct tmsreg
	{
		// constructors
		tmsreg() { i32[0] = i32[1] = 0; }
		tmsreg(double value) { from_double(value); }
		tmsreg(int32_t mantissa, int8_t exponent) { set_mantissa(mantissa); set_exponent(exponent); }

		// getters
		uint32_t integer() const { return i32[0]; }
		int32_t mantissa() const { return i32[0]; }
		int8_t exponent() const { return i32[1]; }
		void set_mantissa(int32_t man) { i32[0] = man; }
		void set_exponent(int8_t exp) { i32[1] = exp; }

		// exporters
		float as_float() const;
		double as_double() const;

		// importers
		void from_double(double);

		uint32_t      i32[2];
	};

public:
	enum { CHIP_TYPE_TMS320C30, CHIP_TYPE_TMS320C31, CHIP_TYPE_TMS320C32 };

	// ---- host bus: 24-bit word-addressed, 32-bit data ----------------------
	static constexpr int PAGE_SHIFT = 12;
	static constexpr int PAGE_WORDS = 1 << PAGE_SHIFT;
	static constexpr int PAGE_COUNT = (1 << 24) >> PAGE_SHIFT;

	using read_fn  = uint32_t (*)(void *ctx, offs_t addr);
	using write_fn = void (*)(void *ctx, offs_t addr, uint32_t data);
	using write_block_fn = void (*)(void *ctx, offs_t addr, const uint32_t *data, uint32_t n);

	struct bus_t
	{
		void *ctx = nullptr;
		read_fn  slow_read  = nullptr;   // used for pages without a fast read pointer
		write_fn slow_write = nullptr;   // used for pages without a fast write pointer
		const uint32_t *rpage[PAGE_COUNT] = {};   // host pointer to first word of page, or null
		uint32_t       *wpage[PAGE_COUNT] = {};
		// (optional) words to consecutive addresses of one page without a fast write pointer, as slow_write would have
		// them one after another - for the hand-written routines (c3x_native.ipp), which have nothing in between
		write_block_fn slow_write_block = nullptr;
	};

	tms320c3x_device(bus_t *bus, uint32_t chiptype = CHIP_TYPE_TMS320C31, int clock_per_inst = 2);

	void reset();
	// run for at least 'cycles' CPU cycles; returns cycles actually consumed
	int  run(int cycles);
	void set_input(int inputnum, int state);
	void eat_cycles(int c) { m_icount -= c; }
	int  icount() const { return m_icount; }
	int *icount_ptr() { return &m_icount; }   // (for a scheduler that ends the slice from outside, as MAME's)
	uint32_t pc() const { return m_pc; }
	uint32_t reg(int r) const { return m_r[r].i32[0]; }
	void set_reg(int r, uint32_t v) { m_r[r].i32[0] = v; }   // integer / address registers (hooks)
	double reg_float(int r) const { return m_r[r].as_double(); }   // R0..R7 as a floating point value
	void set_reg_float(int r, double v) { m_r[r].from_double(v); }
	bool idling() const { return m_is_idling; }

	// Execution hooks: when the program counter reaches one of hook_pc (before the instruction runs), on_hook() is called from the
	// run loop. If it returns true the rest of the current time slice is skipped (used to fast-forward the game's idle loops).
	// After changing hook_pc call refresh_hooks(): the run loop first looks the low 12 bits of the PC up in a table, so the cost
	// per instruction stays one byte load however many hooks there are. (12 bits, not 8: with 14 hooks one instruction in 18
	// passed an 8-bit filter and went through the comparison of all hooks, 3.5 % of the interpreter's time in the profile.)
	// (80 to 119: Cruis'n USA's places that a game frame per vblank corrects, MidVUnit::nr_find_sites)
	static constexpr int kHooks = 144;
	uint32_t hook_pc[kHooks] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
	                            ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
	// The processor's state at an instruction's boundary, to put it back later (the machine runs the game's drawing a
	// second time for a picture in between and must leave no trace of it: MidVUnit::tween_run). Not the memory.
	struct State { tmsreg r[36]; uint32_t pc = 0, bkmask = 0; uint16_t irq_state = 0; bool delayed = false, irq_pending = false, idling = false, lopower = false; int icount = 0; };
	void save_state(State &s) const
	{
		for (int i = 0; i < 36; i++) s.r[i] = m_r[i];
		s.pc = m_pc; s.bkmask = m_bkmask; s.irq_state = m_irq_state; s.delayed = m_delayed; s.irq_pending = m_irq_pending; s.idling = m_is_idling; s.lopower = m_is_lopower; s.icount = m_icount;
	}
	// quiet: with every interrupt masked (register IE), for a run that nothing may interrupt
	void load_state(const State &s, bool quiet = false)
	{
		for (int i = 0; i < 36; i++) m_r[i] = s.r[i];
		m_pc = s.pc; m_bkmask = s.bkmask; m_irq_state = s.irq_state; m_delayed = s.delayed; m_irq_pending = s.irq_pending; m_is_idling = s.idling; m_is_lopower = s.lopower; m_icount = s.icount;
		if (quiet) { m_r[22].i32[0] = 0; m_irq_pending = false; m_is_idling = false; }
	}
	// Hand-written routines (c3x_native.ipp): C++ in place of routines of the game's program, found in it by a hash of
	// their words. They take the hooks from kNativeFirst on (native_kind: which routine a hook stands for, 0 the
	// machine's on_hook); native_install() looks for them, after the machine has set its hooks.
	static constexpr int kNativeFirst = 120;   // (to kHooks: 24)
	uint8_t native_kind[kHooks] = {};
	bool native_enabled = true;
	uint32_t native_kinds = 0x3fff;            // the kinds looked for, a bit each (the V-Unit games')
	bool native_check = false;                 // every call compared with the program's own code (see c3x_native.ipp)
	uint64_t native_runs[16] = {}, native_mismatch = 0;
	int native_install();
	// (Exotica's copy to the Zeus's queue, at fifo_addr: on_fifo_words takes the words that only wait there and says how
	// many, on_fifo_last is told when the processor's clock stands at the last of them)
	uint32_t fifo_addr = ~0u;
	std::function<uint32_t(const uint32_t *, uint32_t)> on_fifo_words;
	std::function<void()> on_fifo_last;
	uint64_t native_hash(uint32_t at, uint32_t words);
	static constexpr uint32_t kHookMask = 4095;
	// per address's low bits: 0 no hook there, the hook's index + 1, or kHookMany when two hooks share them (then the
	// table is searched). Anything but 0 is "maybe a hook" for the blocks (recompiled and translated).
	static constexpr uint8_t kHookMany = 255;
	uint8_t hook_filter[kHookMask + 1] = {};
	void refresh_hooks()
	{
		static_assert(kHooks < kHookMany, "a hook's index + 1 fits beside kHookMany");
		for (uint8_t &f : hook_filter) f = 0;
		for (int i = 0; i < kHooks; i++)
			if (hook_pc[i] != ~0u)
			{
				uint8_t &f = hook_filter[hook_pc[i] & kHookMask];
				f = f == 0 ? uint8_t(i + 1) : kHookMany;
			}
		m_jit_flush = true;   // native blocks end before a hooked address
		m_jit_ahead_due = true;   // ...and the program is in memory now: translate it ahead (jit_precompile)
	}
	// Native blocks (tms320c3x_jit.cpp): straight runs of instructions compiled to x86-64 code that calls the interpreter's
	// handlers directly. The same instructions in the same order and number per time slice as the interpreter.
	bool jit_enabled = false;
	bool jit_native = true;    // frequent instructions as x86 code of their own instead of a call of the handler
	bool jit_float = true;     // the floating point arithmetic (MPYF, ADDF, SUBF) as x86 code of its own instead of a call of the routine
	uint64_t jit_blocks_run = 0, jit_insts_run = 0, jit_compiled = 0;   // statistics
	uint64_t jit_late[4] = {};   // blocks translated while the program ran: in the program RAM, outside it, one-step blocks, again for a repeat block
	bool jit_stats = false;          // count the instructions run in blocks and those among them done by a handler
	uint64_t jit_calls_run = 0;
	uint64_t jit_single_run = 0;     // one-step blocks run (the end of a time slice)
	// instructions the interpreter still executed although blocks are on, by reason: 0 outside the block span, 1 nothing to
	// compile, 2 the block does not fit into the time slice, 3 the code changed, 4 tracing / low power, 5 inside a handler (the
	// three instructions after a delayed branch)
	uint64_t jit_interp[6] = {};
	uint32_t jit_ahead = 0;          // blocks made by the last translation ahead
	double jit_ahead_ms = 0;         // ...and the host time it took
	bool jit_linkstat = false; uint64_t jit_linkwhy[8] = {};   // (development) why a block was entered from the run loop
	bool jit_link = true;      // a block's end goes straight to the next block instead of back to the run loop
	CRUISN_VECTOR(uint32_t) jit_leaders;   // addresses known to begin code (the machine's label table): translated ahead with the rest
	uint32_t jit_guest_pc(const void *host) const;   // the address of the block whose code contains host (profiling), ~0 none
	// The recompiled program (c3x_recomp_register): used instead of translating a block where it has one (false: everything
	// translated at run time, as before). recomp_used counts the blocks taken from it since the last flush of the blocks.
	bool recomp_enabled = true;
	uint64_t recomp_used = 0, recomp_used_total = 0;
	// The static program: no code is made while the game runs. A block the recompiled program has none for is not
	// translated; its first instruction is interpreted (and counted in recomp_late, its address kept), then the
	// recompiled program is asked again at the next address. Set before the first run, with a module loaded.
	bool jit_static = false;
	// ...and strict (the game programs): nothing is interpreted either. An address the module has no block for, or one of
	// the cases only the interpreter served (no memory at the program counter, the low-power mode), stops the processor:
	// recomp_stopped, with the address. The program that runs the machine says so and ends.
	bool jit_strict = false;
	bool recomp_stopped = false;
	uint32_t recomp_stop_pc = 0;
	// (the static program) the module checked against the program in memory when it has been loaded (recomp_verify): the
	// words of code found there, and those no block of the module can be entered at (the first eight addresses) - apart
	// the words the settings' patches have changed (recomp_pristine: the program as the ROM has it, set by the machine):
	// a table of numbers inside the code that a setting rewrites has no block and needs none.
	uint32_t recomp_checked = 0, recomp_unbacked = 0, recomp_unbacked_patched = 0;
	uint32_t recomp_unbacked_pc[8] = {}, recomp_unbacked_patched_pc[8] = {};
	const uint32_t *recomp_pristine = nullptr;
	// a word of the program changed from outside (a patch of the machine's): written as the CPU writes, so that what the
	// translator made from the old word is made again
	void poke_code(uint32_t addr, uint32_t data) { WMEM(addr, data); }
	uint32_t recomp_late_pc[16] = {};   // ...the first addresses that happened at (recomp_late_pcs of them)
	uint32_t recomp_late_pcs = 0;
	uint64_t recomp_late = 0;   // blocks the translator made while the program ran, for want of a recompiled one (not the search ahead's)
	uint64_t jit_translated_run = 0, jit_translated_insts = 0;   // (jit_stats) blocks the run loop entered that are the translator's, not the recompiled program's, and their instructions
	uint64_t recomp_part_runs = 0, recomp_rep_part_runs = 0;   // (statistics) runs of a part of a recompiled block, of them in repeat mode
	uint64_t recomp_parts = 0;   // ...and the runs of a recompiled block's instructions taken (one-step blocks, the rest of a block, cut blocks)
	std::vector<uint32_t> *recomp_missed = nullptr;   // (development) the addresses of blocks in the program RAM the recompiled program had none for (bit 31: a one-step block), and with bit 30 each entry of the run loop into one of them (jit_stats)
	// The recompiler's side (the headless tool, tools/recomp): every block made while the program runs is kept, and
	// recomp_write() writes them as C++ - one file per `parts` share, named <path>_<k>.cpp, for the set `name`.
	bool recomp_collect = false;
	CRUISN_VECTOR(std::pair<uint32_t, uint32_t>) recomp_variable;   // (the recompiler) the words the settings' patches put at an address, sorted: MidVUnit::patch_sites()
	std::vector<std::vector<uint32_t>> *recomp_images = nullptr;   // (the recompiler) the program as other settings patch it: MidVUnit::patch_images()
	bool recomp_write(const char *path, const char *name, int parts) const;
	void recomp_follow();   // (before recomp_write) where the program has code, found in memory alone; every word of it gets a block
	void recomp_verify();
	static std::string recomp_layout_text();
	static uint32_t recomp_layout();   // (the layout of this object, for a set made for it: see the registry)
	struct RecompKey { uint32_t pc, count; uint32_t words[24]; bool operator<(const RecompKey &o) const; };   // (24: kJitMax)
	CRUISN_VECTOR(RecompKey) m_recomp_kept;
	std::vector<uint8_t> recomp_code_map(const std::vector<RecompKey> &have, std::vector<uint32_t> *far) const;
	// ...and which words of the program RAM ran as part of a block (one byte per word of the first 128K): what is code for
	// certain. recomp_write() leaves out the blocks of places nothing shows to be code (data the search ahead took for it).
	CRUISN_VECTOR(uint8_t) m_recomp_ran;
	CRUISN_VECTOR(uint8_t) m_recomp_code;   // (recomp_follow) per stretch of the program RAM: 0 data, 1 code, 2 taken as lying between code
	bool jit_translate_ahead = true; // translate the whole program when it is in memory (false: block by block as it runs)
	CRUISN_FUNCTION(bool()) on_hook;
	// Diagnostics (headless tool): with trace_jumps every change of the program flow is kept in a ring (from, to); trace_dump prints
	// the last `n` of them, repeated loops collapsed. Used to see how the program got to a crash or a hang.
	bool trace_jumps = false;
	static constexpr uint32_t kTrace = 8192;
	uint64_t trace_ring[kTrace] = {};
	uint32_t trace_pos = 0, trace_last = 0;
	CRUISN_FUNCTION(void()) trace_step;   // optional: called before every instruction while trace_jumps is on
	void trace_dump(int n) const;
	void skip_rest_of_slice() { m_icount = 0; }
	// The program ran into something that is not code (a wild jump). The cabinet's watchdog resets the board then; the machine
	// does the same when it finds this set, instead of the whole program ending.
	bool crashed = false;
	void set_pc(uint32_t pc) { m_pc = pc; }
#ifdef C3X_PROFILE
	uint64_t m_hits[2048] = {};                // executed instructions by opcode (top 11 bits)
	static constexpr uint32_t kPcHits = 0x20000;
	uint32_t m_pc_hits[kPcHits] = {};          // ...and by address (the program runs from the first 128K words of RAM)
	uint64_t m_pc_other = 0;
	// ...and, inside one address range (the display routine), by a tag read when the PC passes m_tag_pc: the class of the
	// object in R0 (object word 15, bits 8-11), so that the display's work can be split by what is being displayed
	uint32_t m_tag_pc = ~0u, m_tag_lo = 0, m_tag_hi = 0, m_tag = 0;
	uint64_t m_tag_hits[16] = {};
#endif

	CRUISN_FUNCTION(void(int)) on_xf0;
	CRUISN_FUNCTION(void(int)) on_xf1;

	uint32_t primary_bus_control_r() { return m_primary_bus_control; }
	void     primary_bus_control_w(uint32_t data, uint32_t mem_mask = ~0u);

	static float fp_to_float(uint32_t floatdata);
	static double fp_to_double(uint32_t floatdata);
	static uint32_t float_to_fp(float fval);
	static uint32_t double_to_fp(double dval);

protected:
	inline uint32_t ROPCODE(offs_t pc) { return RMEM(pc); }
	CRUISN_FORCEINLINE uint32_t RMEM(offs_t addr)
	{
		addr &= 0xffffff;
		const uint32_t *p = m_bus->rpage[addr >> PAGE_SHIFT];
		return p ? p[addr & (PAGE_WORDS - 1)] : m_bus->slow_read(m_bus->ctx, addr);
	}
	CRUISN_FORCEINLINE void WMEM(offs_t addr, uint32_t data)
	{
		addr &= 0xffffff;
		uint32_t *p = m_bus->wpage[addr >> PAGE_SHIFT];
		if (p) p[addr & (PAGE_WORDS - 1)] = data;
		else m_bus->slow_write(m_bus->ctx, addr, data);
		// a page native blocks were made from: their check at entry is the page's count (see run)
		if (m_jit_codepage[addr >> PAGE_SHIFT] && ++m_jit_pagegen[addr >> PAGE_SHIFT] == 0) m_jit_pagegen[addr >> PAGE_SHIFT] = 1;
	}

	// misc helpers
	void check_irqs();
	void execute_one();
	void update_special(int dreg);
	void burn_cycle(int cycle);
	bool condition(int which);

	// floating point helpers
	void int2float(tmsreg &srcdst);
	void float2int(tmsreg &srcdst, bool setflags);
	void negf(tmsreg &dst, tmsreg &src);
	void addf(tmsreg &dst, tmsreg &src1, tmsreg &src2);
	void subf(tmsreg &dst, tmsreg &src1, tmsreg &src2);
	void mpyf(tmsreg &dst, tmsreg &src1, tmsreg &src2);
#ifdef C3X_FAST_FP   // (every case, for those the fast way leaves: 320c3x_ops.ipp)
	void addf_full(tmsreg &dst, tmsreg &src1, tmsreg &src2);
	void subf_full(tmsreg &dst, tmsreg &src1, tmsreg &src2);
	void mpyf_full(tmsreg &dst, tmsreg &src1, tmsreg &src2);
#endif
	void norm(tmsreg &dst, tmsreg &src);

	// memory addressing
	uint32_t mod00_d(uint32_t op, uint8_t ar);
	uint32_t mod01_d(uint32_t op, uint8_t ar);
	uint32_t mod02_d(uint32_t op, uint8_t ar);
	uint32_t mod03_d(uint32_t op, uint8_t ar);
	uint32_t mod04_d(uint32_t op, uint8_t ar);
	uint32_t mod05_d(uint32_t op, uint8_t ar);
	uint32_t mod06_d(uint32_t op, uint8_t ar);
	uint32_t mod07_d(uint32_t op, uint8_t ar);

	uint32_t mod00_1(uint32_t op, uint8_t ar);
	uint32_t mod01_1(uint32_t op, uint8_t ar);
	uint32_t mod02_1(uint32_t op, uint8_t ar);
	uint32_t mod03_1(uint32_t op, uint8_t ar);
	uint32_t mod04_1(uint32_t op, uint8_t ar);
	uint32_t mod05_1(uint32_t op, uint8_t ar);
	uint32_t mod06_1(uint32_t op, uint8_t ar);
	uint32_t mod07_1(uint32_t op, uint8_t ar);

	uint32_t mod08(uint32_t op, uint8_t ar);
	uint32_t mod09(uint32_t op, uint8_t ar);
	uint32_t mod0a(uint32_t op, uint8_t ar);
	uint32_t mod0b(uint32_t op, uint8_t ar);
	uint32_t mod0c(uint32_t op, uint8_t ar);
	uint32_t mod0d(uint32_t op, uint8_t ar);
	uint32_t mod0e(uint32_t op, uint8_t ar);
	uint32_t mod0f(uint32_t op, uint8_t ar);

	uint32_t mod10(uint32_t op, uint8_t ar);
	uint32_t mod11(uint32_t op, uint8_t ar);
	uint32_t mod12(uint32_t op, uint8_t ar);
	uint32_t mod13(uint32_t op, uint8_t ar);
	uint32_t mod14(uint32_t op, uint8_t ar);
	uint32_t mod15(uint32_t op, uint8_t ar);
	uint32_t mod16(uint32_t op, uint8_t ar);
	uint32_t mod17(uint32_t op, uint8_t ar);

	uint32_t mod18(uint32_t op, uint8_t ar);
	uint32_t mod19(uint32_t op, uint8_t ar);
	uint32_t modillegal(uint32_t op, uint8_t ar);

	uint32_t mod00_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod01_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod02_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod03_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod04_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod05_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod06_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod07_1_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);

	uint32_t mod08_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod09_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod0a_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod0b_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod0c_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod0d_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod0e_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod0f_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);

	uint32_t mod10_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod11_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod12_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod13_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod14_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod15_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod16_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod17_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod18_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t mod19_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);
	uint32_t modillegal_def(uint32_t op, uint8_t ar, uint32_t *&defptrptr);

	// instructions
	void illegal(uint32_t op);
	void unimplemented(uint32_t op);

	void absf_reg(uint32_t op);
	void absf_dir(uint32_t op);
	void absf_ind(uint32_t op);
	void absf_imm(uint32_t op);
	void absi_reg(uint32_t op);
	void absi_dir(uint32_t op);
	void absi_ind(uint32_t op);
	void absi_imm(uint32_t op);
	void addc_reg(uint32_t op);
	void addc_dir(uint32_t op);
	void addc_ind(uint32_t op);
	void addc_imm(uint32_t op);
	void addf_reg(uint32_t op);
	void addf_dir(uint32_t op);
	void addf_ind(uint32_t op);
	void addf_imm(uint32_t op);
	void addi_reg(uint32_t op);
	void addi_dir(uint32_t op);
	void addi_ind(uint32_t op);
	void addi_imm(uint32_t op);
	void and_reg(uint32_t op);
	void and_dir(uint32_t op);
	void and_ind(uint32_t op);
	void and_imm(uint32_t op);
	void andn_reg(uint32_t op);
	void andn_dir(uint32_t op);
	void andn_ind(uint32_t op);
	void andn_imm(uint32_t op);
	void ash_reg(uint32_t op);
	void ash_dir(uint32_t op);
	void ash_ind(uint32_t op);
	void ash_imm(uint32_t op);
	void cmpf_reg(uint32_t op);
	void cmpf_dir(uint32_t op);
	void cmpf_ind(uint32_t op);
	void cmpf_imm(uint32_t op);
	void cmpi_reg(uint32_t op);
	void cmpi_dir(uint32_t op);
	void cmpi_ind(uint32_t op);
	void cmpi_imm(uint32_t op);
	void fix_reg(uint32_t op);
	void fix_dir(uint32_t op);
	void fix_ind(uint32_t op);
	void fix_imm(uint32_t op);
	void float_reg(uint32_t op);
	void float_dir(uint32_t op);
	void float_ind(uint32_t op);
	void float_imm(uint32_t op);
	void idle(uint32_t op);
	void lde_reg(uint32_t op);
	void lde_dir(uint32_t op);
	void lde_ind(uint32_t op);
	void lde_imm(uint32_t op);
	void ldf_reg(uint32_t op);
	void ldf_dir(uint32_t op);
	void ldf_ind(uint32_t op);
	void ldf_imm(uint32_t op);
	void ldfi_dir(uint32_t op);
	void ldfi_ind(uint32_t op);
	void ldi_reg(uint32_t op);
	void ldi_dir(uint32_t op);
	void ldi_ind(uint32_t op);
	void ldi_imm(uint32_t op);
	void ldii_dir(uint32_t op);
	void ldii_ind(uint32_t op);
	void ldm_reg(uint32_t op);
	void ldm_dir(uint32_t op);
	void ldm_ind(uint32_t op);
	void ldm_imm(uint32_t op);
	void lsh_reg(uint32_t op);
	void lsh_dir(uint32_t op);
	void lsh_ind(uint32_t op);
	void lsh_imm(uint32_t op);
	void mpyf_reg(uint32_t op);
	void mpyf_dir(uint32_t op);
	void mpyf_ind(uint32_t op);
	void mpyf_imm(uint32_t op);
	void mpyi_reg(uint32_t op);
	void mpyi_dir(uint32_t op);
	void mpyi_ind(uint32_t op);
	void mpyi_imm(uint32_t op);
	void negb_reg(uint32_t op);
	void negb_dir(uint32_t op);
	void negb_ind(uint32_t op);
	void negb_imm(uint32_t op);
	void negf_reg(uint32_t op);
	void negf_dir(uint32_t op);
	void negf_ind(uint32_t op);
	void negf_imm(uint32_t op);
	void negi_reg(uint32_t op);
	void negi_dir(uint32_t op);
	void negi_ind(uint32_t op);
	void negi_imm(uint32_t op);
	void nop_reg(uint32_t op);
	void nop_ind(uint32_t op);
	void norm_reg(uint32_t op);
	void norm_dir(uint32_t op);
	void norm_ind(uint32_t op);
	void norm_imm(uint32_t op);
	void not_reg(uint32_t op);
	void not_dir(uint32_t op);
	void not_ind(uint32_t op);
	void not_imm(uint32_t op);
	void pop(uint32_t op);
	void popf(uint32_t op);
	void push(uint32_t op);
	void pushf(uint32_t op);
	void or_reg(uint32_t op);
	void or_dir(uint32_t op);
	void or_ind(uint32_t op);
	void or_imm(uint32_t op);
	void maxspeed(uint32_t op);
	void rnd_reg(uint32_t op);
	void rnd_dir(uint32_t op);
	void rnd_ind(uint32_t op);
	void rnd_imm(uint32_t op);
	void rol(uint32_t op);
	void rolc(uint32_t op);
	void ror(uint32_t op);
	void rorc(uint32_t op);
	void rpts_reg(uint32_t op);
	void rpts_dir(uint32_t op);
	void rpts_ind(uint32_t op);
	void rpts_imm(uint32_t op);
	void stf_dir(uint32_t op);
	void stf_ind(uint32_t op);
	void stfi_dir(uint32_t op);
	void stfi_ind(uint32_t op);
	void sti_dir(uint32_t op);
	void sti_ind(uint32_t op);
	void stii_dir(uint32_t op);
	void stii_ind(uint32_t op);
	void sigi(uint32_t op);
	void subb_reg(uint32_t op);
	void subb_dir(uint32_t op);
	void subb_ind(uint32_t op);
	void subb_imm(uint32_t op);
	void subc_reg(uint32_t op);
	void subc_dir(uint32_t op);
	void subc_ind(uint32_t op);
	void subc_imm(uint32_t op);
	void subf_reg(uint32_t op);
	void subf_dir(uint32_t op);
	void subf_ind(uint32_t op);
	void subf_imm(uint32_t op);
	void subi_reg(uint32_t op);
	void subi_dir(uint32_t op);
	void subi_ind(uint32_t op);
	void subi_imm(uint32_t op);
	void subrb_reg(uint32_t op);
	void subrb_dir(uint32_t op);
	void subrb_ind(uint32_t op);
	void subrb_imm(uint32_t op);
	void subrf_reg(uint32_t op);
	void subrf_dir(uint32_t op);
	void subrf_ind(uint32_t op);
	void subrf_imm(uint32_t op);
	void subri_reg(uint32_t op);
	void subri_dir(uint32_t op);
	void subri_ind(uint32_t op);
	void subri_imm(uint32_t op);
	void tstb_reg(uint32_t op);
	void tstb_dir(uint32_t op);
	void tstb_ind(uint32_t op);
	void tstb_imm(uint32_t op);
	void xor_reg(uint32_t op);
	void xor_dir(uint32_t op);
	void xor_ind(uint32_t op);
	void xor_imm(uint32_t op);
	void iack_dir(uint32_t op);
	void iack_ind(uint32_t op);
	void addc3_regreg(uint32_t op);
	void addc3_indreg(uint32_t op);
	void addc3_regind(uint32_t op);
	void addc3_indind(uint32_t op);
	void addf3_regreg(uint32_t op);
	void addf3_indreg(uint32_t op);
	void addf3_regind(uint32_t op);
	void addf3_indind(uint32_t op);
	void addi3_regreg(uint32_t op);
	void addi3_indreg(uint32_t op);
	void addi3_regind(uint32_t op);
	void addi3_indind(uint32_t op);
	void and3_regreg(uint32_t op);
	void and3_indreg(uint32_t op);
	void and3_regind(uint32_t op);
	void and3_indind(uint32_t op);
	void andn3_regreg(uint32_t op);
	void andn3_indreg(uint32_t op);
	void andn3_regind(uint32_t op);
	void andn3_indind(uint32_t op);
	void ash3_regreg(uint32_t op);
	void ash3_indreg(uint32_t op);
	void ash3_regind(uint32_t op);
	void ash3_indind(uint32_t op);
	void cmpf3_regreg(uint32_t op);
	void cmpf3_indreg(uint32_t op);
	void cmpf3_regind(uint32_t op);
	void cmpf3_indind(uint32_t op);
	void cmpi3_regreg(uint32_t op);
	void cmpi3_indreg(uint32_t op);
	void cmpi3_regind(uint32_t op);
	void cmpi3_indind(uint32_t op);
	void lsh3_regreg(uint32_t op);
	void lsh3_indreg(uint32_t op);
	void lsh3_regind(uint32_t op);
	void lsh3_indind(uint32_t op);
	void mpyf3_regreg(uint32_t op);
	void mpyf3_indreg(uint32_t op);
	void mpyf3_regind(uint32_t op);
	void mpyf3_indind(uint32_t op);
	void mpyi3_regreg(uint32_t op);
	void mpyi3_indreg(uint32_t op);
	void mpyi3_regind(uint32_t op);
	void mpyi3_indind(uint32_t op);
	void or3_regreg(uint32_t op);
	void or3_indreg(uint32_t op);
	void or3_regind(uint32_t op);
	void or3_indind(uint32_t op);
	void subb3_regreg(uint32_t op);
	void subb3_indreg(uint32_t op);
	void subb3_regind(uint32_t op);
	void subb3_indind(uint32_t op);
	void subf3_regreg(uint32_t op);
	void subf3_indreg(uint32_t op);
	void subf3_regind(uint32_t op);
	void subf3_indind(uint32_t op);
	void subi3_regreg(uint32_t op);
	void subi3_indreg(uint32_t op);
	void subi3_regind(uint32_t op);
	void subi3_indind(uint32_t op);
	void tstb3_regreg(uint32_t op);
	void tstb3_indreg(uint32_t op);
	void tstb3_regind(uint32_t op);
	void tstb3_indind(uint32_t op);
	void xor3_regreg(uint32_t op);
	void xor3_indreg(uint32_t op);
	void xor3_regind(uint32_t op);
	void xor3_indind(uint32_t op);
	void ldfu_reg(uint32_t op);
	void ldfu_dir(uint32_t op);
	void ldfu_ind(uint32_t op);
	void ldfu_imm(uint32_t op);
	void ldflo_reg(uint32_t op);
	void ldflo_dir(uint32_t op);
	void ldflo_ind(uint32_t op);
	void ldflo_imm(uint32_t op);
	void ldfls_reg(uint32_t op);
	void ldfls_dir(uint32_t op);
	void ldfls_ind(uint32_t op);
	void ldfls_imm(uint32_t op);
	void ldfhi_reg(uint32_t op);
	void ldfhi_dir(uint32_t op);
	void ldfhi_ind(uint32_t op);
	void ldfhi_imm(uint32_t op);
	void ldfhs_reg(uint32_t op);
	void ldfhs_dir(uint32_t op);
	void ldfhs_ind(uint32_t op);
	void ldfhs_imm(uint32_t op);
	void ldfeq_reg(uint32_t op);
	void ldfeq_dir(uint32_t op);
	void ldfeq_ind(uint32_t op);
	void ldfeq_imm(uint32_t op);
	void ldfne_reg(uint32_t op);
	void ldfne_dir(uint32_t op);
	void ldfne_ind(uint32_t op);
	void ldfne_imm(uint32_t op);
	void ldflt_reg(uint32_t op);
	void ldflt_dir(uint32_t op);
	void ldflt_ind(uint32_t op);
	void ldflt_imm(uint32_t op);
	void ldfle_reg(uint32_t op);
	void ldfle_dir(uint32_t op);
	void ldfle_ind(uint32_t op);
	void ldfle_imm(uint32_t op);
	void ldfgt_reg(uint32_t op);
	void ldfgt_dir(uint32_t op);
	void ldfgt_ind(uint32_t op);
	void ldfgt_imm(uint32_t op);
	void ldfge_reg(uint32_t op);
	void ldfge_dir(uint32_t op);
	void ldfge_ind(uint32_t op);
	void ldfge_imm(uint32_t op);
	void ldfnv_reg(uint32_t op);
	void ldfnv_dir(uint32_t op);
	void ldfnv_ind(uint32_t op);
	void ldfnv_imm(uint32_t op);
	void ldfv_reg(uint32_t op);
	void ldfv_dir(uint32_t op);
	void ldfv_ind(uint32_t op);
	void ldfv_imm(uint32_t op);
	void ldfnuf_reg(uint32_t op);
	void ldfnuf_dir(uint32_t op);
	void ldfnuf_ind(uint32_t op);
	void ldfnuf_imm(uint32_t op);
	void ldfuf_reg(uint32_t op);
	void ldfuf_dir(uint32_t op);
	void ldfuf_ind(uint32_t op);
	void ldfuf_imm(uint32_t op);
	void ldfnlv_reg(uint32_t op);
	void ldfnlv_dir(uint32_t op);
	void ldfnlv_ind(uint32_t op);
	void ldfnlv_imm(uint32_t op);
	void ldflv_reg(uint32_t op);
	void ldflv_dir(uint32_t op);
	void ldflv_ind(uint32_t op);
	void ldflv_imm(uint32_t op);
	void ldfnluf_reg(uint32_t op);
	void ldfnluf_dir(uint32_t op);
	void ldfnluf_ind(uint32_t op);
	void ldfnluf_imm(uint32_t op);
	void ldfluf_reg(uint32_t op);
	void ldfluf_dir(uint32_t op);
	void ldfluf_ind(uint32_t op);
	void ldfluf_imm(uint32_t op);
	void ldfzuf_reg(uint32_t op);
	void ldfzuf_dir(uint32_t op);
	void ldfzuf_ind(uint32_t op);
	void ldfzuf_imm(uint32_t op);
	void ldiu_reg(uint32_t op);
	void ldiu_dir(uint32_t op);
	void ldiu_ind(uint32_t op);
	void ldiu_imm(uint32_t op);
	void ldilo_reg(uint32_t op);
	void ldilo_dir(uint32_t op);
	void ldilo_ind(uint32_t op);
	void ldilo_imm(uint32_t op);
	void ldils_reg(uint32_t op);
	void ldils_dir(uint32_t op);
	void ldils_ind(uint32_t op);
	void ldils_imm(uint32_t op);
	void ldihi_reg(uint32_t op);
	void ldihi_dir(uint32_t op);
	void ldihi_ind(uint32_t op);
	void ldihi_imm(uint32_t op);
	void ldihs_reg(uint32_t op);
	void ldihs_dir(uint32_t op);
	void ldihs_ind(uint32_t op);
	void ldihs_imm(uint32_t op);
	void ldieq_reg(uint32_t op);
	void ldieq_dir(uint32_t op);
	void ldieq_ind(uint32_t op);
	void ldieq_imm(uint32_t op);
	void ldine_reg(uint32_t op);
	void ldine_dir(uint32_t op);
	void ldine_ind(uint32_t op);
	void ldine_imm(uint32_t op);
	void ldilt_reg(uint32_t op);
	void ldilt_dir(uint32_t op);
	void ldilt_ind(uint32_t op);
	void ldilt_imm(uint32_t op);
	void ldile_reg(uint32_t op);
	void ldile_dir(uint32_t op);
	void ldile_ind(uint32_t op);
	void ldile_imm(uint32_t op);
	void ldigt_reg(uint32_t op);
	void ldigt_dir(uint32_t op);
	void ldigt_ind(uint32_t op);
	void ldigt_imm(uint32_t op);
	void ldige_reg(uint32_t op);
	void ldige_dir(uint32_t op);
	void ldige_ind(uint32_t op);
	void ldige_imm(uint32_t op);
	void ldinv_reg(uint32_t op);
	void ldinv_dir(uint32_t op);
	void ldinv_ind(uint32_t op);
	void ldinv_imm(uint32_t op);
	void ldiuf_reg(uint32_t op);
	void ldiuf_dir(uint32_t op);
	void ldiuf_ind(uint32_t op);
	void ldiuf_imm(uint32_t op);
	void ldinuf_reg(uint32_t op);
	void ldinuf_dir(uint32_t op);
	void ldinuf_ind(uint32_t op);
	void ldinuf_imm(uint32_t op);
	void ldiv_reg(uint32_t op);
	void ldiv_dir(uint32_t op);
	void ldiv_ind(uint32_t op);
	void ldiv_imm(uint32_t op);
	void ldinlv_reg(uint32_t op);
	void ldinlv_dir(uint32_t op);
	void ldinlv_ind(uint32_t op);
	void ldinlv_imm(uint32_t op);
	void ldilv_reg(uint32_t op);
	void ldilv_dir(uint32_t op);
	void ldilv_ind(uint32_t op);
	void ldilv_imm(uint32_t op);
	void ldinluf_reg(uint32_t op);
	void ldinluf_dir(uint32_t op);
	void ldinluf_ind(uint32_t op);
	void ldinluf_imm(uint32_t op);
	void ldiluf_reg(uint32_t op);
	void ldiluf_dir(uint32_t op);
	void ldiluf_ind(uint32_t op);
	void ldiluf_imm(uint32_t op);
	void ldizuf_reg(uint32_t op);
	void ldizuf_dir(uint32_t op);
	void ldizuf_ind(uint32_t op);
	void ldizuf_imm(uint32_t op);
	void execute_delayed(uint32_t newpc);
	void br_imm(uint32_t op);
	void brd_imm(uint32_t op);
	void call_imm(uint32_t op);
	void rptb_imm(uint32_t op);
	void swi(uint32_t op);
	void brc_reg(uint32_t op);
	void brcd_reg(uint32_t op);
	void brc_imm(uint32_t op);
	void brcd_imm(uint32_t op);
	void dbc_reg(uint32_t op);
	void dbcd_reg(uint32_t op);
	void dbc_imm(uint32_t op);
	void dbcd_imm(uint32_t op);
	void callc_reg(uint32_t op);
	void callc_imm(uint32_t op);
	void trap(int trapnum);
	void trapc(uint32_t op);
	void retic_reg(uint32_t op);
	void retsc_reg(uint32_t op);
	void mpyaddf_0(uint32_t op);
	void mpyaddf_1(uint32_t op);
	void mpyaddf_2(uint32_t op);
	void mpyaddf_3(uint32_t op);
	void mpysubf_0(uint32_t op);
	void mpysubf_1(uint32_t op);
	void mpysubf_2(uint32_t op);
	void mpysubf_3(uint32_t op);
	void mpyaddi_0(uint32_t op);
	void mpyaddi_1(uint32_t op);
	void mpyaddi_2(uint32_t op);
	void mpyaddi_3(uint32_t op);
	void mpysubi_0(uint32_t op);
	void mpysubi_1(uint32_t op);
	void mpysubi_2(uint32_t op);
	void mpysubi_3(uint32_t op);
	void stfstf(uint32_t op);
	void stisti(uint32_t op);
	void ldfldf(uint32_t op);
	void ldildi(uint32_t op);
	void absfstf(uint32_t op);
	void absisti(uint32_t op);
	void addf3stf(uint32_t op);
	void addi3sti(uint32_t op);
	void and3sti(uint32_t op);
	void ash3sti(uint32_t op);
	void fixsti(uint32_t op);
	void floatstf(uint32_t op);
	void ldfstf(uint32_t op);
	void ldisti(uint32_t op);
	void lsh3sti(uint32_t op);
	void mpyf3stf(uint32_t op);
	void mpyi3sti(uint32_t op);
	void negfstf(uint32_t op);
	void negisti(uint32_t op);
	void notsti(uint32_t op);
	void or3sti(uint32_t op);
	void subf3stf(uint32_t op);
	void subi3sti(uint32_t op);
	void xor3sti(uint32_t op);

	bus_t                          *m_bus;
	uint32_t                        m_chip_type;

	union int_double
	{
		double d;
		float f[2];
		uint32_t i[2];
	};

	uint32_t            m_pc;
	tmsreg              m_r[36];
	uint32_t            m_bkmask;

	enum primary_bus_control_mask : uint32_t
	{
		HOLDST = 0x00000001, NOHOLD = 0x00000002, HIZ = 0x00000004,
		SWW    = 0x00000018, WTCNT  = 0x000000e0, BNKCMP = 0x00001f00,
		WMASK  = 0x00001ffe
	};
	uint32_t            m_primary_bus_control;

	uint16_t            m_irq_state;
	bool                m_delayed;
	bool                m_irq_pending;
	bool                m_is_idling;
	int                 m_icount;
	int                 m_clock_per_inst;
	uint32_t            m_iotemp;
	bool                m_mcbl_mode;
	bool                m_hold_state;
	bool                m_is_lopower;

	static constexpr int kJitMax = 24;                    // instructions per block at most
	static constexpr uint32_t kJitSpan = 0x20000;         // blocks exist for code in the first 128K words (the game's program RAM)
	static constexpr uint32_t kJitNone = 0xffffffffu;
	static constexpr int kRegST = 21, kRegRE = 26;        // (TMR_ST, TMR_RE)
	struct alignas(64) JitBlock   // (what the run loop reads for each block: all in one line of the cache)
	{
		void (*code)(tms320c3x_device *) = nullptr;
		const uint32_t *source = nullptr;                 // where the block's opcodes are in memory
		uint32_t pc = 0;
		uint16_t count = 0;
		uint16_t rep_span = 0;                            // a repeat block's end among the first rep_span instructions cuts the block there
		bool compare = false;                             // compared with memory at every entry (no write count for its page)
		bool cross = false;                               // ...its last words lie in the next page
		uint16_t calls = 0;                               // instructions of the block that are done by calling their handler
		uint32_t *genp = nullptr;                         // the page's write count when the block was last compared with memory (0: never); it lies in front of the block's code
		uint8_t *linked = nullptr;                        // the entry for a block that goes straight on to this one
		bool published = false;                           // ...is in the table of entries
		C3xRecompFn rfn = nullptr;                        // the recompiled program's function instead of `code` (recomp_find)
		C3xRecompPartFn rpart = nullptr;                  // ...or a run of a recompiled block's instructions, rfrom .. rto (recomp_find_part)
		uint8_t rfrom = 0, rto = 0;
		bool interp = false;                              // (jit_static) no code: the instruction at pc is interpreted
		uint32_t words[kJitMax] = {};                     // ...and what they were when it was compiled
	};
	CRUISN_VECTOR(JitBlock) m_jit_blocks;
	// The recompiled block at each address with all that the run loop tests, in one place: a return from a routine of the
	// game comes back to the loop, some 9000 times a frame in Cruis'n Exotica, and the slot, the block and its count, each
	// in another line of memory, cost the cabinet's processor a tenth of its time. Good while gen is the page's write count.
	struct JitDirect { C3xRecompFn fn = nullptr; uint32_t gen = 0; uint16_t count = 0, rep_span = 0; };
	CRUISN_VECTOR(JitDirect) m_jit_direct;
	// address -> block (0 not compiled yet, kJitNone nothing to compile): [0] blocks, [1] one-step blocks; a table per page
	uint32_t *m_jit_ipage[2][PAGE_COUNT] = {};
	CRUISN_VECTOR(std::unique_ptr<uint32_t[]>) m_jit_istore;
	uint32_t *jit_slot(uint32_t pc, int kind);
	void jit_delay_end();
	void jit_wmem(uint32_t addr, uint32_t data) { WMEM(addr, data); }   // a store of the translated code that is not to plain memory
	void jit_repeat_end();
	uint8_t *m_jit_mem = nullptr;
	CRUISN_VECTOR(uint8_t *) m_jit_entry;                   // address -> where a block that ends there goes on (a block's linked entry, or the way out)
	size_t m_jit_used = 0;
	bool m_jit_flush = false;
	int m_jit_why = 0;
	// (recomp_collect where nothing is translated, CRUISN_X86_JIT 0: the block recorded last, whose instructions the
	// run loop is interpreting - the address of the next one and how many are left, so that no block is formed inside it)
	uint32_t m_collect_next = 0, m_collect_left = 0;
	void jit_flush();
	uint32_t jit_compile(uint32_t pc, bool ahead = false, bool single = false);
	void jit_precompile();
	void jit_ash(uint32_t dreg, uint32_t src, uint32_t count);   // ASH / LSH by a register (the handlers' macros)
	void jit_lsh(uint32_t dreg, uint32_t src, uint32_t count);
	bool m_jit_ahead_due = false;
	// Pages blocks have run from: every write to one is counted (WMEM), so a block need only be compared with memory again
	// when its page's count has moved. The blocks' own stores use m_jit_wpage, the bus' table without those pages.
	uint8_t m_jit_codepage[PAGE_COUNT] = {};
	uint32_t m_jit_pagegen[PAGE_COUNT] = {};
	CRUISN_VECTOR(uint32_t *) m_jit_wpage;
	bool jit_valid(JitBlock *b);
	bool jit_form(uint32_t pc, bool ahead, bool single, JitBlock &blk, int &n, int &delay, bool &delay_special);
	const C3xRecompBlock *recomp_find(const JitBlock &blk, int n);
	const C3xRecompBlock *recomp_find_part(const JitBlock &blk, int n, bool single, int &from, int &to);
	void recomp_keep();   // (recomp_collect: the blocks made so far, before they are thrown away)
	bool native_run(int kind);
	void native_initmat();
	void native_cpymat(uint32_t entry);
	void native_cpyimat();
	void native_matrix_mul();
	int native_or_spawn(uint32_t entry);
	int native_or_sleep(uint32_t entry, uint32_t slot);
	int native_ex_lights(uint32_t entry);
	void native_ex_fifo(uint32_t entry);
	void native_ex_lights_checked(uint32_t entry);
	// (the hand-written loops' writes: consecutive words to a page without a fast write pointer are handed on together)
	struct NativeWrites { uint32_t at = 0, n = 0; uint32_t w[256]; };
	void native_flush(NativeWrites &r);
	void native_put(NativeWrites &r, uint32_t addr, uint32_t v);
	uint32_t native_get(NativeWrites &r, uint32_t addr);
	int native_or_unpack(uint32_t entry);
	int native_or_pack(uint32_t entry);
	bool native_loop_checked(int kind, uint32_t entry);
	int native_loop(int kind, uint32_t entry);
	template <class Pass> int native_rpts(uint32_t entry, Pass pass);
	static int recomp_exits(uint32_t pc, uint32_t count, const uint32_t *words, uint32_t out[2]);   // where a block goes on (fixed addresses)
	enum { kPure, kMemory, kSpecial, kFlow };
	static int jit_class(uint32_t op);
	static bool jit_keeps_repeat(uint32_t op) { return c3x_keeps_repeat(op); }
	static const uint32_t *jit_conditions();              // the condition table (flags -> conditions that hold)

	static void (tms320c3x_device::*const s_tms320c3x_ops[])(uint32_t op);
	static uint32_t (tms320c3x_device::*const s_indirect_d[0x20])(uint32_t, uint8_t);
	static uint32_t (tms320c3x_device::*const s_indirect_1[0x20])(uint32_t, uint8_t);
	static uint32_t (tms320c3x_device::*const s_indirect_1_def[0x20])(uint32_t, uint8_t, uint32_t *&);
	// (the recompiled program's copy of the core only: the address modes by a switch, 320c3x_ops.ipp)
	uint32_t indirect_d_sw(uint32_t op, uint8_t o);
	uint32_t indirect_1_sw(uint32_t op, uint8_t o);
	uint32_t indirect_1_def_sw(uint32_t op, uint8_t o, uint32_t *&defptr);
};

using tms320c31_device = tms320c3x_device;
