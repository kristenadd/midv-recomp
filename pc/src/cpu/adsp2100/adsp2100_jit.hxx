// license:BSD-3-Clause
// The sound board's program translated to x86-64 code (included by adsp2100.cpp).
//
// The DCS program is loaded into the ADSP-2105's program RAM by its own boot code; it is translated from there, block by
// block as it is reached: a block is a straight run of instructions up to a jump, call or return. Each instruction is
// decoded when the block is made, not when it runs. What it does becomes x86 code: the program counter, the end of a DO
// UNTIL loop, conditions, jumps, calls, constants, register reads and writes are written out; the arithmetic (ALU,
// multiplier, shifter), the address generators and the registers with side effects are calls of the core's own routines
// with the decoded operands as constants. So every instruction computes what the interpreter computes (run() with
// jit_enabled off: the reference).
//
// The time slice ends at the same instruction as in the interpreter. Nothing but the core itself changes the cycle count
// (IDLE, a jump to itself, a wait loop: all of them end a block), so a block that fits into the rest of the slice counts
// its instructions at its end; when it does not fit, the one-step block of the address runs instead. The board, however,
// reads the count (its timer and the sample clock are computed from it) when the program reaches its registers: every
// routine that can get there is told how many instructions of the block are not counted yet and counts them for the
// duration of the access. And the board can restart the CPU from such a write (the DCS program's "reboot"): after a data
// memory write the block looks at m_jit_break, which reset() sets, and leaves. The scheduler can also end the time slice
// there (a latch write is a synchronize, MAME's timer at once): m_jit_break 2, the block leaves after that instruction.
//
// The end of a DO UNTIL loop is an address the loop stack holds; only addresses some DO UNTIL instruction names can be
// there. Those are noted when such an instruction is translated (m_jit_loopend), and only there the test "is this the end
// of the current loop" is made.
//
// Program RAM is also data (the DCS program reads tables from it and writes to it), and it is loaded while the program
// runs: a block keeps the words it was made from and is compared with memory every time it is entered.

#include "platform/jit_arch.h"
#ifndef ADSP_RC_COPY
#include "platform/os.h"
#if CRUISN_X86_JIT
#include <windows.h>
#endif
#define ADSP_JIT_ALLOC(bytes, exec) os::alloc_pages(bytes, exec)
#elif defined(_WIN32)
#define ADSP_JIT_ALLOC(bytes, exec) VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, (exec) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE)
#else
#define ADSP_JIT_ALLOC(bytes, exec) nullptr   // (a module's copy of the core never translates)
#endif

namespace {
// the block's words against program RAM: a few words each time a block is entered (an inline loop - the library call
// was a twelfth of the time on the cabinet's Cortex-A53)
inline bool adsp_words_changed(const uint32_t *a, const uint32_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) if (a[i] != b[i]) return true;
	return false;
}
struct AEmit
{
	uint8_t *p;
	void b(std::initializer_list<uint8_t> v) { for (uint8_t x : v) *p++ = x; }
	void d(uint32_t v) { std::memcpy(p, &v, 4); p += 4; }
	void q(uint64_t v) { std::memcpy(p, &v, 8); p += 8; }
};
constexpr size_t kAdspCodeBytes = 8u << 20;
constexpr int kAdspBytesPerInst = 320;
}

// ---- the routines the translated code calls (the interpreter's own, under names whose address can be taken)
void adsp21xx_device::j_loop_end()
{
	// the instruction at the end of a DO UNTIL loop: back to the loop's start, or on
	if (condition(m_loop_condition))
		m_pc = pc_stack_top();
	else
	{
		loop_stack_pop();
		pc_stack_pop_val();
	}
}
int adsp21xx_device::j_cond14() { return slow_condition(); }
void adsp21xx_device::j_generic(uint32_t op) { exec_op(op); }
void adsp21xx_device::j_jump_taken(uint32_t op) { jump_taken(op); }
void adsp21xx_device::j_push_pc() { pc_stack_push(); }
void adsp21xx_device::j_ret(uint32_t rti) { pc_stack_pop(); if (rti) stat_stack_pop(); }
void adsp21xx_device::j_do_until(uint32_t v) { loop_stack_push(v); pc_stack_push(); }
// (pend: instructions of the block that have run and are not counted yet; the board sees the count they leave)
uint32_t adsp21xx_device::j_dread(uint32_t addr, int pend) { m_icount -= pend; const uint32_t r = data_read(addr); m_icount += pend; return r; }
void adsp21xx_device::j_dwrite(uint32_t addr, uint32_t data, int pend) { m_icount -= pend; data_write(addr, uint16_t(data)); m_icount += pend; }
uint32_t adsp21xx_device::j_dr1(uint32_t op, int pend) { m_icount -= pend; const uint32_t r = data_read_dag1(op); m_icount += pend; return r; }
uint32_t adsp21xx_device::j_dr2(uint32_t op, int pend) { m_icount -= pend; const uint32_t r = data_read_dag2(op); m_icount += pend; return r; }
uint32_t adsp21xx_device::j_pr2(uint32_t op, int pend) { m_icount -= pend; const uint32_t r = pgm_read_dag2(op); m_icount += pend; return r; }
void adsp21xx_device::j_dw1(uint32_t op, int32_t val, int pend) { m_icount -= pend; data_write_dag1(op, val); m_icount += pend; }
void adsp21xx_device::j_dw2(uint32_t op, int32_t val, int pend) { m_icount -= pend; data_write_dag2(op, val); m_icount += pend; }
void adsp21xx_device::j_pw2(uint32_t op, int32_t val, int pend) { m_icount -= pend; pgm_write_dag2(op, val); m_icount += pend; }
int32_t adsp21xx_device::j_rd3(int reg, int pend) { m_icount -= pend; const int32_t r = read_reg3(reg); m_icount += pend; return r; }
void adsp21xx_device::j_wr3(int reg, int32_t val, int pend) { m_icount -= pend; write_reg3(reg, val); m_icount += pend; }

#ifndef ADSP_RC_COPY
void adsp21xx_device::jit_flush()
{
#ifndef ADSP_RC_COPY
	if (recomp_collect) recomp_keep();
#endif
	std::fill(m_jit_index[0].begin(), m_jit_index[0].end(), 0u);
	std::fill(m_jit_index[1].begin(), m_jit_index[1].end(), 0u);
	m_jit_blocks.clear();
	m_jit_blocks.emplace_back();   // index 0: "not translated yet"
	m_jit_used = 0;
}

// translates the block that starts at `pc` (single: its first instruction only); returns its index, or kJitNone when the
// address has no host memory
uint32_t adsp21xx_device::jit_compile(uint32_t pc, bool single)
{
	if (!m_jit_mem)
	{
		m_jit_mem = static_cast<uint8_t *>(ADSP_JIT_ALLOC(kAdspCodeBytes, !jit_static && CRUISN_X86_JIT));
		if (!m_jit_mem) { jit_enabled = false; return kJitNone; }
		m_jit_index[0].assign(0x4000, 0u);
		m_jit_index[1].assign(0x4000, 0u);
		m_jit_loopend.assign(0x4000, 0);
		jit_flush();
	}
	if (m_jit_used + size_t(kJitMax) * kAdspBytesPerInst + 64 > kAdspCodeBytes) jit_flush();
	const uint32_t *page = m_bus->ppage[pc >> PAGE_SHIFT];
	if (!page) return kJitNone;
	const uint32_t in_page = PAGE_WORDS - (pc & (PAGE_WORDS - 1));

	JitBlock blk;
	blk.pc = uint16_t(pc);
	blk.source = page + (pc & (PAGE_WORDS - 1));
	int n = 0;
	bool new_loop_end = false;
	for (const int max_n = single ? 1 : kJitMax; n < max_n && uint32_t(n) < in_page;)
	{
		const uint32_t op = blk.source[n];
		blk.words[n++] = op;
		const uint32_t top = (op >> 16) & 0xff;
		// DO UNTIL: the address it names is a loop's end from now on
		if (top >= 0x14 && top <= 0x17 && !m_jit_loopend[BIT(op, 4, 14)]) { m_jit_loopend[BIT(op, 4, 14)] = 1; new_loop_end = true; }
		// what can change the program counter ends the block: jump / call on the flag input, return, indirect jump, jump,
		// call, IDLE
		if (top == 0x03 || top == 0x0a || top == 0x0b || (top >= 0x18 && top <= 0x1f) || (top == 0x02 && BIT(op, 15))) break;
	}
	blk.count = uint16_t(n);
	blk.one_page = n > 0 && (pc >> PAGE_SHIFT) == ((pc + uint32_t(n) - 1) >> PAGE_SHIFT);   // (pgm_gen_on: one count to compare)
	// blocks made before do not test for that end: all of them are made again (a few times while the program starts)
	if (new_loop_end && m_jit_blocks.size() > 1) jit_flush();
	for (int k = 0; k < n; k++) if (m_jit_loopend[(pc + uint32_t(k)) & 0x3fff]) blk.loopmask |= 1u << k;
#ifndef ADSP_RC_COPY
	// the block recompiled from the ROMs ahead of time (adsp2100_recomp.cpp), where there is one
	if (recomp_enabled)
		if (void (*fn)(adsp21xx_device *) = recomp_find(blk))
		{
			blk.code = fn;
			m_jit_blocks.push_back(blk);
			jit_compiled++;
			recomp_used++;
			return uint32_t(m_jit_blocks.size() - 1);
		}
	// ...or a run of a recompiled block's instructions: the one-step block, the rest of a block (the block made is that run)
	if (recomp_enabled)
	{
		int from = 0, to = 0;
		if (const AdspRecompBlock *rb = recomp_find_part(blk, from, to))
		{
			blk.rpart = rb->part;
			blk.rfrom = uint8_t(from); blk.rto = uint8_t(to);
			blk.count = uint16_t(to - from);
			m_jit_blocks.push_back(blk);
			jit_compiled++;
			recomp_parts++;
			return uint32_t(m_jit_blocks.size() - 1);
		}
		if (adsp_recomp_sets()) jit_translated++;
		if (adsp_recomp_sets() && recomp_missed) { recomp_missed->push_back(pc | (single ? 0x80000000u : 0u)); recomp_missed->push_back(blk.count); recomp_missed->push_back(blk.loopmask); recomp_missed->push_back(blk.words[0]); }
	}
#if !CRUISN_X86_JIT
	if (recomp_collect && !single)
	{
		// (the recompiler where nothing is translated: the block formed and kept, its instructions interpreted)
		m_jit_blocks.push_back(blk);
		jit_compiled++;
		return uint32_t(m_jit_blocks.size() - 1);
	}
#endif
	if (jit_static || !CRUISN_X86_JIT)
	{
		// (no block of the recompiled program: a block without code, "interpret the instruction here"; off Windows
		// x86-64 nothing is ever translated)
		blk.count = 1;
		blk.loopmask &= 1;
		m_jit_blocks.push_back(blk);
		jit_compiled++;
		return uint32_t(m_jit_blocks.size() - 1);
	}
#endif

#if !CRUISN_X86_JIT
	return kJitNone;   // (nothing is translated here; a module's copy of the core never gets this far)
#else
	const uint8_t *const self = reinterpret_cast<const uint8_t *>(this);
	auto off = [&](const void *m) { return uint32_t(reinterpret_cast<const uint8_t *>(m) - self); };
	auto inside = [&](const void *m) { return reinterpret_cast<const uint8_t *>(m) >= self && reinterpret_cast<const uint8_t *>(m) < self + sizeof(*this); };
	const uint32_t pc_off = off(&m_pc), ppc_off = off(&m_ppc), loop_off = off(&m_loop), ic_off = off(&m_icount);
	const uint32_t astat_off = off(&m_astat), cond_off = off(&m_condition_table[0]), idle_off = off(&m_idle);

	AEmit e{m_jit_mem + m_jit_used};
	uint8_t *const start = e.p;
	struct Exit { uint8_t *at; int done; uint32_t next; };   // a way out in the middle: `done` instructions have run; next: the
	                                                         // address after a data write (the slice ended there: m_jit_break 2)
	std::vector<Exit> exits;
	e.b({0x53, 0x56});                   // push rbx / push rsi
	e.b({0x48, 0x83, 0xEC, 0x28});       // sub rsp, 40
	e.b({0x48, 0x89, 0xCB});             // mov rbx, rcx

	using D = adsp21xx_device;
	auto addr_of = [](auto fn) { uint64_t a; static_assert(sizeof(fn) == sizeof(a), "member function pointers are plain addresses in this build"); std::memcpy(&a, &fn, sizeof(a)); return a; };
	auto call = [&](uint64_t fn) {
		e.b({0x48, 0x89, 0xD9});                 // mov rcx, rbx
		e.b({0x48, 0xB8}); e.q(fn);              // mov rax, routine
		e.b({0xFF, 0xD0});                       // call rax
	};
	auto edx_imm = [&](uint32_t v) { e.b({0xBA}); e.d(v); };            // mov edx, v
	auto r8d_imm = [&](uint32_t v) { e.b({0x41, 0xB8}); e.d(v); };      // mov r8d, v
	auto r9d_imm = [&](uint32_t v) { e.b({0x41, 0xB9}); e.d(v); };      // mov r9d, v
	int pending = 0;   // instructions of the block that have run and are not subtracted from the cycle count yet
	auto r8d_eax = [&]() { e.b({0x44, 0x8B, 0xC0}); };                  // mov r8d, eax
	auto esi_eax = [&]() { e.b({0x8B, 0xF0}); };                        // mov esi, eax
	auto eax_esi = [&]() { e.b({0x8B, 0xC6}); };                        // mov eax, esi
	auto eax_imm = [&](uint32_t v) { e.b({0xB8}); e.d(v); };            // mov eax, v
	const uint64_t rd[4] = {addr_of(static_cast<int32_t (D::*)(int)>(&D::read_reg0)), addr_of(static_cast<int32_t (D::*)(int)>(&D::read_reg1)),
	                        addr_of(static_cast<int32_t (D::*)(int)>(&D::read_reg2)), addr_of(static_cast<int32_t (D::*)(int)>(&D::read_reg3))};
	const uint64_t wr[4] = {addr_of(static_cast<void (D::*)(int, int32_t)>(&D::write_reg0)), addr_of(static_cast<void (D::*)(int, int32_t)>(&D::write_reg1)),
	                        addr_of(static_cast<void (D::*)(int, int32_t)>(&D::write_reg2)), addr_of(static_cast<void (D::*)(int, int32_t)>(&D::write_reg3))};
	const bool is2181 = m_chip_type >= CHIP_TYPE_ADSP2181;

	// eax = a register (read_reg0..3 written out; registers that do something when read go to the routine)
	auto read_reg = [&](int grp, uint32_t reg) {
		if (grp == 0 && inside(m_read0_ptr[reg])) { e.b({0x0F, 0xBF, 0x83}); e.d(off(m_read0_ptr[reg])); return; }                 // movsx eax, word [rbx + register]
		if (grp == 1 && !is2181 && inside(m_read1_ptr[reg])) { e.b({0x8B, 0x83}); e.d(off(m_read1_ptr[reg])); return; }            // mov eax, [rbx + register]
		if (grp == 2 && inside(m_read2_ptr[reg])) { e.b({0x8B, 0x83}); e.d(off(m_read2_ptr[reg])); return; }
		if (grp == 3)
		{
			switch (reg)
			{
			case 0x00: e.b({0x8B, 0x83}); e.d(astat_off); return;                      // mov eax, [rbx + astat]
			case 0x01: e.b({0x8B, 0x83}); e.d(off(&m_mstat)); return;
			case 0x02: e.b({0x8B, 0x83}); e.d(off(&m_sstat)); return;
			case 0x03: e.b({0x0F, 0xB7, 0x83}); e.d(off(&m_imask)); return;            // movzx eax, word [rbx + imask]
			case 0x04: e.b({0x0F, 0xB6, 0x83}); e.d(off(&m_icntl)); return;            // movzx eax, byte [rbx + icntl]
			case 0x05: e.b({0x8B, 0x83}); e.d(off(&m_cntr)); return;
			case 0x06: e.b({0x0F, 0xBF, 0x83}); e.d(off(&m_core.sb)); return;          // movsx eax, word [rbx + sb]
			case 0x07: e.b({0x0F, 0xB6, 0x83}); e.d(off(&m_px)); return;
			}
		}
		if (grp == 3) { r8d_imm(uint32_t(pending)); edx_imm(reg); call(addr_of(&D::j_rd3)); return; }
		edx_imm(reg); call(rd[grp]);
	};
	// does a write to this register reach the interrupt logic (IMASK, ICNTL, IFC)? Then an interrupt may be taken there.
	auto write_may_interrupt = [&](int grp, uint32_t reg) { return grp == 3 && (reg == 0x03 || reg == 0x04 || reg == 0x0c); };
	// a register = eax (write_reg0..3 written out; eax and edx are used)
	auto write_reg = [&](int grp, uint32_t reg) {
		auto store16 = [&](const void *m) { e.b({0x66, 0x89, 0x83}); e.d(off(m)); };   // mov [rbx + m], ax
		if (grp == 0)
		{
			switch (reg)
			{
			case 0x00: store16(&m_core.ax0); return;
			case 0x01: store16(&m_core.ax1); return;
			case 0x02: store16(&m_core.mx0); return;
			case 0x03: store16(&m_core.mx1); return;
			case 0x04: store16(&m_core.ay0); return;
			case 0x05: store16(&m_core.ay1); return;
			case 0x06: store16(&m_core.my0); return;
			case 0x07: store16(&m_core.my1); return;
			case 0x08: store16(&m_core.si); return;
			case 0x09: e.b({0x0F, 0xBE, 0xC0}); store16(&m_core.se); return;           // movsx eax, al
			case 0x0a: store16(&m_core.ar); return;
			case 0x0b: store16(&m_core.mr.mrx.mr0); return;
			case 0x0c:
				store16(&m_core.mr.mrx.mr1);
				e.b({0x0F, 0xBF, 0xC0, 0xC1, 0xF8, 0x0F});                             // movsx eax, ax / sar eax, 15
				store16(&m_core.mr.mrx.mr2);
				return;
			case 0x0d: e.b({0x0F, 0xBE, 0xC0}); store16(&m_core.mr.mrx.mr2); return;
			case 0x0e: store16(&m_core.sr.srx.sr0); return;
			case 0x0f: store16(&m_core.sr.srx.sr1); return;
			}
		}
		else if (grp == 1 || grp == 2)
		{
			const int index = (grp == 2 ? 4 : 0) + int(reg & 3);
			if ((reg >> 2) == 0)
			{
				// an index register: its 14 bits, and the base of its circular buffer
				e.b({0x25}); e.d(0x3fff);                                              // and eax, 0x3fff
				e.b({0x89, 0x83}); e.d(off(&m_i[index]));                              // mov [rbx + i], eax
				e.b({0x23, 0x83}); e.d(off(&m_lmask[index]));                          // and eax, [rbx + lmask]
				e.b({0x89, 0x83}); e.d(off(&m_base[index]));                           // mov [rbx + base], eax
				return;
			}
			if ((reg >> 2) == 1)
			{
				// a modify register: 14 bits with their sign
				e.b({0xC1, 0xE0, 0x12, 0xC1, 0xF8, 0x12});                             // shl eax, 18 / sar eax, 18
				e.b({0x89, 0x83}); e.d(off(&m_m[index]));                              // mov [rbx + m], eax
				return;
			}
		}
		else if (grp == 3)
		{
			switch (reg)
			{
			case 0x00: e.b({0x0F, 0xB6, 0xC0, 0x89, 0x83}); e.d(astat_off); return;    // movzx eax, al / mov [rbx + astat], eax
			case 0x06: e.b({0xC1, 0xE0, 0x1B, 0xC1, 0xF8, 0x1B}); store16(&m_core.sb); return;   // shl eax, 27 / sar eax, 27
			case 0x07: e.b({0x88, 0x83}); e.d(off(&m_px)); return;                     // mov [rbx + px], al
			case 0x0d: e.b({0x25}); e.d(0x3fff); e.b({0x89, 0x83}); e.d(off(&m_cntr)); return;
			}
		}
		if (grp == 3) { r9d_imm(uint32_t(pending)); r8d_eax(); edx_imm(reg); call(addr_of(&D::j_wr3)); return; }
		r8d_eax(); edx_imm(reg); call(wr[grp]);
	};
	// memory through the address generators and at fixed addresses: eax = read(op) / write(op, eax or a constant)
	auto mem_read = [&](uint64_t fn, uint32_t op) { r8d_imm(uint32_t(pending)); edx_imm(op); call(fn); };
	auto mem_write_eax = [&](uint64_t fn, uint32_t op) { r9d_imm(uint32_t(pending)); r8d_eax(); edx_imm(op); call(fn); };
	auto mem_write_imm = [&](uint64_t fn, uint32_t op, uint32_t v) { r9d_imm(uint32_t(pending)); r8d_imm(v); edx_imm(op); call(fn); };
	auto op_call = [&](uint64_t fn, uint32_t op) { edx_imm(op); call(fn); };                      // routine(op)
	const uint64_t f_alu_ar = addr_of(static_cast<void (D::*)(uint32_t)>(&D::alu_op_ar)), f_alu_af = addr_of(static_cast<void (D::*)(uint32_t)>(&D::alu_op_af));
	const uint64_t f_mac_mr = addr_of(static_cast<void (D::*)(uint32_t)>(&D::mac_op_mr)), f_mac_mf = addr_of(static_cast<void (D::*)(uint32_t)>(&D::mac_op_mf));
	const uint64_t f_shift = addr_of(static_cast<void (D::*)(uint32_t)>(&D::shift_op)), f_shift_imm = addr_of(static_cast<void (D::*)(uint32_t)>(&D::shift_op_imm));
	const uint64_t f_generic = addr_of(&D::j_generic);
	// the four arithmetic routines of the "MAC / ALU with ..." instructions, by bits 17 and 18 of the opcode
	auto arith = [&](uint32_t top) { return (top & 2) ? ((top & 4) ? f_alu_af : f_alu_ar) : ((top & 4) ? f_mac_mf : f_mac_mr); };
	// a condition: jumps to the returned place when it does not hold (15, "always", has no test)
	auto condition_skip = [&](uint32_t c) -> uint8_t * {
		if (c == 15 && m_condition_table[(15 << 8)] && m_condition_table[(15 << 8) | 0xff]) return nullptr;
		if (c == 14) call(addr_of(&D::j_cond14));             // "counter not expired" counts the counter down
		else
		{
			e.b({0x8B, 0x83}); e.d(astat_off);                // mov eax, [rbx + astat]
			e.b({0x0F, 0xB6, 0x84, 0x03}); e.d(cond_off + (c << 8));   // movzx eax, byte [rbx + rax + table + c * 256]
		}
		e.b({0x85, 0xC0, 0x0F, 0x84});                        // test eax, eax / jz skip
		uint8_t *at = e.p; e.d(0);
		return at;
	};
	auto land = [&](uint8_t *at) { if (!at) return; const int32_t rel = int32_t(e.p - (at + 4)); std::memcpy(at, &rel, 4); };

	const uint32_t break_off = off(&m_jit_break);
	bool pc_current = false;   // m_pc holds the address after the last instruction (or what that instruction made of it)
	for (int k = 0; k < n; k++)
	{
		const uint32_t op = blk.words[k], a = pc + uint32_t(k), top = (op >> 16) & 0xff;
		const bool flow = top == 0x03 || top == 0x0a || top == 0x0b || (top >= 0x18 && top <= 0x1f) || (top == 0x02 && BIT(op, 15));
		// which instructions are the core's routine for the whole instruction: flag output, jump / call on the flag input,
		// stack control, saturation, the division steps, MODIFY, the indirect jump, mode control, and what only other chips
		// of the family have
		const bool generic = (top >= 0x01 && top <= 0x09 && !(top == 0x02 && BIT(op, 15))) || top == 0x0b || top == 0x0c ||
			(is2181 && top >= 0x20 && top <= 0x2f);
		// where the register written by the instruction is one of the interrupt registers
		const bool irq_write = (top == 0x0d && write_may_interrupt(BIT(op, 10, 2), BIT(op, 4, 4))) ||
			(top >= 0x30 && top <= 0x3f && write_may_interrupt((top >> 2) & 3, BIT(op, 0, 4))) ||
			(top >= 0x80 && top <= 0x8f && write_may_interrupt((top >> 2) & 3, BIT(op, 0, 4)));
		const bool loop_end = m_jit_loopend[a & 0x3fff] != 0;
		// a write to data memory: the board may restart the CPU there
		const bool data_write_op = ((top == 0x12 || top == 0x13) && BIT(op, 15)) || (top >= 0x68 && top <= 0x6f) || (top >= 0x78 && top <= 0x7f) ||
			(top >= 0x90 && top <= 0xbf);
		// a read of data memory: the board may end the time slice there (the polling address eats cycles: m_jit_break 2,
		// the interpreter stops after that instruction)
		const bool data_read_op = ((top == 0x12 || top == 0x13) && !BIT(op, 15)) || (top >= 0x60 && top <= 0x67) ||
			(top >= 0x70 && top <= 0x77) || (top >= 0x80 && top <= 0x8f) || top >= 0xc0;
		// these see the cycle count and the program counter as the interpreter has them, and may go elsewhere
		const bool full = generic || irq_write;
		const bool pc_matters = flow || full || loop_end || (top >= 0x14 && top <= 0x17);
		const bool may_leave = (full || loop_end) && !flow;
		if ((flow || full) && pending) { e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(pending)}); pending = 0; }   // sub dword [rbx + icount], pending
		if (pc_matters) { e.b({0xC7, 0x83}); e.d(pc_off); e.d(a + 1); }               // mov dword [rbx + pc], a + 1
		pc_current = pc_matters;
		if (loop_end)
		{
			e.b({0x81, 0xBB}); e.d(loop_off); e.d(a);         // cmp dword [rbx + loop], a
			e.b({0x75, 15});                                  // jne over
			call(addr_of(&D::j_loop_end));                    // (15 bytes)
		}

		if (generic)
		{
			e.b({0xC7, 0x83}); e.d(ppc_off); e.d(a);          // mov dword [rbx + ppc], a
			op_call(f_generic, op);
			blk.generic++;
		}
		else if (top == 0x00) {}                              // NOP
		else if (top == 0x02)
		{
			// IDLE
			e.b({0xC7, 0x83}); e.d(idle_off); e.d(1);         // mov dword [rbx + idle], 1
			e.b({0xC7, 0x83}); e.d(ic_off); e.d(0);           // mov dword [rbx + icount], 0
		}
		else if (top == 0x0a)
		{
			// conditional return (bit 4: from an interrupt)
			uint8_t *skip = condition_skip(BIT(op, 0, 4));
			edx_imm(BIT(op, 4)); call(addr_of(&D::j_ret));
			land(skip);
		}
		else if (top == 0x0d)
		{
			// register to register
			read_reg(BIT(op, 8, 2), BIT(op, 0, 4));
			write_reg(BIT(op, 10, 2), BIT(op, 4, 4));
		}
		else if (top == 0x0e)
		{
			uint8_t *skip = condition_skip(BIT(op, 0, 4));
			op_call(f_shift, op);
			land(skip);
		}
		else if (top == 0x0f) op_call(f_shift_imm, op);
		else if (top == 0x10)
		{
			op_call(f_shift, op);
			read_reg(0, BIT(op, 0, 4));
			write_reg(0, BIT(op, 4, 4));
		}
		else if (top >= 0x11 && top <= 0x13)
		{
			// shift with a memory read or write: program memory through DAG2, data memory through DAG1 / DAG2
			const uint64_t rdf = top == 0x11 ? addr_of(&D::j_pr2) : top == 0x12 ? addr_of(&D::j_dr1) : addr_of(&D::j_dr2);
			const uint64_t wrf = top == 0x11 ? addr_of(&D::j_pw2) : top == 0x12 ? addr_of(&D::j_dw1) : addr_of(&D::j_dw2);
			if (BIT(op, 15))
			{
				read_reg(0, BIT(op, 4, 4));
				mem_write_eax(wrf, op);
				op_call(f_shift, op);
			}
			else
			{
				op_call(f_shift, op);
				mem_read(rdf, op);
				write_reg(0, BIT(op, 4, 4));
			}
		}
		else if (top >= 0x14 && top <= 0x17) { edx_imm(op & 0x3ffff); call(addr_of(&D::j_do_until)); }
		else if (top >= 0x18 && top <= 0x1b)
		{
			// conditional jump
			const uint32_t target = BIT(op, 4, 14);
			uint8_t *skip = condition_skip(BIT(op, 0, 4));
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(target);      // mov dword [rbx + pc], target
			// a jump to itself ends the time slice; a short backward jump may be a wait loop (jump_taken)
			if (target <= a && a - target <= 6)
			{
				e.b({0xC7, 0x83}); e.d(ppc_off); e.d(a);      // mov dword [rbx + ppc], a
				op_call(addr_of(&D::j_jump_taken), op);
			}
			land(skip);
		}
		else if (top >= 0x1c && top <= 0x1f)
		{
			// conditional call
			uint8_t *skip = condition_skip(BIT(op, 0, 4));
			call(addr_of(&D::j_push_pc));
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(BIT(op, 4, 14));   // mov dword [rbx + pc], target
			land(skip);
		}
		else if (top >= 0x20 && top <= 0x27)
		{
			// conditional MAC / ALU operation
			uint8_t *skip = condition_skip(BIT(op, 0, 4));
			op_call(arith(top), op);
			land(skip);
		}
		else if (top >= 0x28 && top <= 0x2f)
		{
			// MAC / ALU operation with a register move: the source is read first
			read_reg(0, BIT(op, 0, 4)); esi_eax();
			op_call(arith(top), op);
			eax_esi(); write_reg(0, BIT(op, 4, 4));
		}
		else if (top >= 0x30 && top <= 0x3f) { eax_imm(uint32_t(util::sext(op >> 4, 14))); write_reg((top >> 2) & 3, BIT(op, 0, 4)); }
		else if (top >= 0x40 && top <= 0x4f) { eax_imm(BIT(op, 4, 16)); write_reg(0, BIT(op, 0, 4)); }
		else if (top >= 0x50 && top <= 0x7f)
		{
			// MAC / ALU operation with a memory read (operation first) or write (write first): 5x program memory through
			// DAG2, 6x data memory through DAG1, 7x data memory through DAG2
			const uint64_t rdf = top < 0x60 ? addr_of(&D::j_pr2) : top < 0x70 ? addr_of(&D::j_dr1) : addr_of(&D::j_dr2);
			const uint64_t wrf = top < 0x60 ? addr_of(&D::j_pw2) : top < 0x70 ? addr_of(&D::j_dw1) : addr_of(&D::j_dw2);
			if (top & 8)
			{
				read_reg(0, BIT(op, 4, 4));
				mem_write_eax(wrf, op);
				op_call(arith(top), op);
			}
			else
			{
				op_call(arith(top), op);
				mem_read(rdf, op);
				write_reg(0, BIT(op, 4, 4));
			}
		}
		else if (top >= 0x80 && top <= 0x8f)
		{
			// data memory (fixed address) to a register
			mem_read(addr_of(&D::j_dread), BIT(op, 4, 14));
			write_reg((top >> 2) & 3, BIT(op, 0, 4));
		}
		else if (top >= 0x90 && top <= 0x9f)
		{
			read_reg((top >> 2) & 3, BIT(op, 0, 4));
			mem_write_eax(addr_of(&D::j_dwrite), BIT(op, 4, 14));
		}
		else if (top >= 0xa0 && top <= 0xaf) mem_write_imm(addr_of(&D::j_dw1), op, BIT(op, 4, 16));
		else if (top >= 0xb0 && top <= 0xbf) mem_write_imm(addr_of(&D::j_dw2), op, BIT(op, 4, 16));
		else
		{
			// (C0..FF) MAC to MR / ALU to AR with a data memory read (DAG1) to AX0, AX1, MX0, MX1 and a program memory read
			// (DAG2) to AY0, AY1, MY0, MY1
			const uint32_t xoff[4] = {off(&m_core.ax0), off(&m_core.ax1), off(&m_core.mx0), off(&m_core.mx1)};
			const uint32_t yoff[4] = {off(&m_core.ay0), off(&m_core.ay1), off(&m_core.my0), off(&m_core.my1)};
			op_call((top & 2) ? f_alu_ar : f_mac_mr, op);
			mem_read(addr_of(&D::j_dr1), op);
			e.b({0x66, 0x89, 0x83}); e.d(xoff[(top >> 2) & 3]);       // mov [rbx + x register], ax
			mem_read(addr_of(&D::j_pr2), op >> 4);
			e.b({0x66, 0x89, 0x83}); e.d(yoff[(top >> 4) & 3]);       // mov [rbx + y register], ax
		}

		pending++;
		if (k + 1 == n)
		{
			// the block's end: its instructions are counted
			e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(pending)});                  // sub dword [rbx + icount], pending
			if (data_write_op && !pc_current)
			{
				e.b({0x83, 0xBB}); e.d(break_off); e.b({0x01});                       // cmp dword [rbx + break], 1
				e.b({0x0F, 0x84}); exits.push_back({e.p, 0, 0}); e.d(0);              // je out      (the CPU was restarted; 2, the
				                                                                      // slice ended: the block ends here anyway)
			}
			if (!pc_current) { e.b({0xC7, 0x83}); e.d(pc_off); e.d(a + 1); }          // mov dword [rbx + pc], a + 1
		}
		else
		{
			if (may_leave)
			{
				e.b({0x81, 0xBB}); e.d(pc_off); e.d(a + 1);   // cmp dword [rbx + pc], a + 1
				e.b({0x0F, 0x85}); exits.push_back({e.p, pending, 0}); e.d(0);   // jne out     (a loop went back, an interrupt was taken)
			}
			if (data_write_op || data_read_op)
			{
				e.b({0x83, 0xBB}); e.d(break_off); e.b({0x00});               // cmp dword [rbx + break], 0
				e.b({0x0F, 0x85}); exits.push_back({e.p, pending, a + 1}); e.d(0);   // jne out (the CPU was restarted, the slice ended)
			}
		}
	}
	uint8_t *const out = e.p;
	e.b({0x48, 0x83, 0xC4, 0x28});       // add rsp, 40
	e.b({0x5E, 0x5B, 0xC3});             // pop rsi / pop rbx / ret
	for (const Exit &x : exits)
	{
		land(x.at);
		e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(x.done)});         // sub dword [rbx + icount], instructions run
		if (x.next)
		{
			e.b({0x83, 0xBB}); e.d(break_off); e.b({0x02});             // cmp dword [rbx + break], 2
			e.b({0x75, 0x0A});                                          // jne over
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(x.next);                // mov dword [rbx + pc], the next instruction
		}
		e.b({0xE9}); e.d(uint32_t(int32_t(out - (e.p + 4))));           // jmp out
	}
	m_jit_used += size_t(e.p - start);
	FlushInstructionCache(GetCurrentProcess(), start, size_t(e.p - start));
	blk.code = reinterpret_cast<void (*)(adsp21xx_device *)>(start);
	m_jit_blocks.push_back(blk);
	jit_compiled++;
	return uint32_t(m_jit_blocks.size() - 1);
#endif
}

// the time slice as translated code (run() has set the cycle count and taken the interrupts)
void adsp21xx_device::run_translated()
{
	// (the recompiler: what is in memory now is followed while it is there - the loader that runs again when the game
	// resets the sound board is written over by the program it loads)
	if (recomp_collect && m_jit_mem && ++m_recomp_tick >= 256) { m_recomp_tick = 0; recomp_follow(false); }
	if (recomp_stopped) { m_icount = 0; return; }
#if !CRUISN_X86_JIT
	if (recomp_collect)
	{
		// the recompiler's run where nothing is translated: every instruction interpreted, the translator's blocks formed
		// and kept where they begin (not inside the block recorded last)
		do
		{
			if (m_collect_left > 0 && m_pc == m_collect_next) { m_collect_left--; m_collect_next++; }
			else if (m_pc <= 0x3fff)
			{
				m_collect_left = 0;
				if (!m_jit_mem && jit_compile(m_pc, false) == kJitNone && !m_jit_mem) return;
				uint32_t *slot = &m_jit_index[0][m_pc];
				if (*slot != 0 && *slot != kJitNone && adsp_words_changed(m_jit_blocks[*slot].source, m_jit_blocks[*slot].words, m_jit_blocks[*slot].count)) *slot = 0;
				if (*slot == 0) *slot = jit_compile(m_pc, false);
				if (*slot != kJitNone) { m_collect_next = m_pc + 1; m_collect_left = m_jit_blocks[*slot].count - 1u; }
			}
			interpret_one();
			jit_interpreted++;
		} while (m_icount > 0);
		return;
	}
#endif
	do
	{
		while (m_pc <= 0x3fff)
		{
			if (!m_jit_mem && jit_compile(m_pc, false) == kJitNone && !m_jit_mem) return;   // (no memory for code: jit_enabled is off now)
			// the block that starts here, or its first instruction alone when the slice ends inside the block
			uint32_t *slot = &m_jit_index[0][m_pc];
			if (*slot == 0) *slot = jit_compile(m_pc, false);
			if (*slot != kJitNone && m_icount < int(m_jit_blocks[*slot].count))
			{
				slot = &m_jit_index[1][m_pc];
				if (*slot == 0) *slot = jit_compile(m_pc, true);
			}
			if (*slot != kJitNone)
			{
				JitBlock *b = &m_jit_blocks[*slot];
				// (pgm_gen_on: compared only when its page was written since the last comparison)
				if (!(pgm_gen_on && b->one_page && b->gen == m_pgen[b->pc >> PAGE_SHIFT]))
				{
					if (adsp_words_changed(b->source, b->words, b->count))
					{
						*slot = 0;   // program RAM has changed there: translated again
						continue;
					}
					if (pgm_gen_on && b->one_page) b->gen = m_pgen[b->pc >> PAGE_SHIFT];
				}
				m_jit_break = 0;
				if (b->rpart) b->rpart(this, b->rfrom, b->rto);
				else if (b->code) b->code(this);
				else break;   // (the static program: no block for this address - the reference's step below)
				goto next;
			}
			break;
		}
		// an address without host memory: the reference's step (not reached by the DCS program)
		if (jit_strict) { recomp_stopped = true; recomp_stop_pc = m_pc; m_icount = 0; return; }
		interpret_one();
		jit_interpreted++;
	next:;
	} while (m_icount > 0);
}
#else
// (the recompiled program's copy of the core: no translator in it; the run loop is the program's)
void adsp21xx_device::jit_flush() {}
uint32_t adsp21xx_device::jit_compile(uint32_t, bool) { return kJitNone; }
void adsp21xx_device::run_translated() {}
#endif
