// Native blocks for the TMS320C3x core: call-threaded code.
//
// The interpreter spends about a third of its time getting to an instruction: reading the opcode through the bus pages, looking
// the handler up, the loop's checks (repeat block, hooks, trace), the counters. A block is a straight run of instructions from
// one address, compiled once into x86-64 code that calls each instruction's handler with the opcode as a constant:
//
//     mov  rcx, rbx / mov edx, <opcode> / call <handler>
//
// The handlers are the interpreter's own, so every instruction computes what it computed before. What the run loop does around
// an instruction is only emitted where the instruction can tell the difference (jit_class):
//   * the program counter is stored before an instruction that may reach the bus or change the flow, and at the block's end;
//   * the cycle count is brought up to date before such an instruction (one subtraction for the run of plain ones before it);
//   * after an instruction that reached the bus: has the time slice been ended (a handler that waits, a hook's skip)?
//   * after an instruction that may have written ST, IE, IF: was an interrupt taken, did a repeat mode begin?
// What is the same as in the interpreter, by construction:
//   * the number of instructions per time slice: a block only runs when the slice has room for all of it, otherwise the
//     interpreter single-steps to the slice's end;
//   * hooks: a block never contains a hooked address except as its first instruction, which the run loop checks as before;
//   * repeat blocks: a block ends at the repeat block's last instruction, and a block that would run past the current end
//     address is not used; RPTS and RPTB end a block;
//   * self-modifying code and code reloaded by the game: the block keeps the opcodes it was made from and is only run when
//     memory still holds them.
// The most frequent plain instructions and the conditional branch are not called but written out as x86 code (jit_native).
#include "tms320c3x.h"

#include <cstring>

#include "platform/os.h"
#if CRUISN_X86_JIT
#include <windows.h>
#endif

namespace {
constexpr size_t kCodeBytes = 48u << 20;
constexpr int kBytesPerInst = 480, kBlockOverhead = 64;

struct Emit
{
	uint8_t *p;
	void b(std::initializer_list<uint8_t> v) { for (uint8_t x : v) *p++ = x; }
	void d(uint32_t v) { std::memcpy(p, &v, 4); p += 4; }
	void q(uint64_t v) { std::memcpy(p, &v, 8); p += 8; }
};
}

// What an instruction can do besides computing, by its opcode. The opcode is bits 31..23; in the general group bits 22..21
// say where the operand comes from (0 register, 1 direct, 2 indirect, 3 immediate) and bits 20..16 name the destination.
//   kPure     registers and constants only, an ordinary destination: sees neither the program counter nor the cycle count
//   kMemory   reads or writes memory, which may be the board's I/O: the bus handlers read both and may end the time slice
//   kSpecial  names BK, SP, ST, IE, IF, IOF, RS, RE or RC: an interrupt may be taken, a repeat mode may begin or move
//   kFlow     branches, calls, returns, traps, RPTB, RPTS, IDLE, the power modes: the block ends after it
// Anything not known to be plain counts as the more careful class.
int tms320c3x_device::jit_class(uint32_t op)
{
	const uint32_t top = op >> 24, opc = op >> 23, mode = (op >> 21) & 3, dreg = (op >> 16) & 31;
	if (top >= 0x60 && top < 0x80) return kFlow;
	if (top >= 0x80) return kMemory;                               // parallel instructions: R0..R7 and two memory operands
	if (opc == 0x0C || opc == 0x21 || opc == 0x27) return kFlow;   // IDLE, LOPOWER / MAXSPEED, RPTS
	if (dreg >= 19) return kSpecial;
	const auto handler = s_tms320c3x_ops[op >> 21];
	if (handler == &tms320c3x_device::illegal || handler == &tms320c3x_device::unimplemented) return kSpecial;
	if (opc >= 0x40 && opc <= 0x50) return mode == 0 ? kPure : kMemory;                  // three operands: both sources registers
	if (top >= 0x40) return (mode == 0 || mode == 3) ? kPure : kMemory;                  // LDFcond, LDIcond
	// ABSF..FLOAT, LDE, LDF, LDI, LDM..NEGI, NOP, NORM, NOT, OR, RND, SUBB..XOR
	static const uint64_t plain = 0xFFFull | (1ull << 0x0D) | (1ull << 0x0E) | (1ull << 0x10) | (0x7Full << 0x12) | (1ull << 0x19) |
		(1ull << 0x1A) | (1ull << 0x1B) | (1ull << 0x20) | (1ull << 0x22) | (0x1FFull << 0x2D);
	if (opc < 0x36) return (((plain >> opc) & 1) && (mode == 0 || mode == 3)) ? kPure : kMemory;
	return kSpecial;
}

void tms320c3x_device::jit_flush()
{
	m_jit_flush = false;
	if (recomp_collect) recomp_keep();
	for (const C3xRecompSet *rs = c3x_recomp_sets(); rs; rs = rs->next)
		for (size_t i = 0; i < rs->count; i++) rs->blocks[i].state[0] = rs->blocks[i].state[1] = 0;
	recomp_used_total += recomp_used; recomp_used = 0;
	for (auto &t : m_jit_ipage) std::fill(std::begin(t), std::end(t), nullptr);
	m_jit_istore.clear();
	m_jit_blocks.clear();
	m_jit_blocks.emplace_back();   // index 0: "not compiled yet"
	// the way out of the translated code for a block that finds no block to go on with: the blocks' common epilogue
	static const uint8_t leave[] = {0x48, 0x83, 0xC4, 0x50, 0x5B, 0xC3};   // add rsp, 80 / pop rbx / ret
	std::memcpy(m_jit_mem, leave, sizeof(leave));
	m_jit_used = 16;
	m_jit_entry.assign(kJitSpan, m_jit_mem);
	m_jit_direct.assign(kJitSpan, JitDirect());
	// no page counts as a code page; the write pointers the blocks use are the bus' again
	std::fill(std::begin(m_jit_codepage), std::end(m_jit_codepage), uint8_t(0));
	m_jit_wpage.assign(std::begin(m_bus->wpage), std::end(m_bus->wpage));
}

// Where a block that starts at `pc` ends, and its words (jit_compile and the recompiler cut blocks with this alone): n
// instructions, `delay` the delayed branch whose three following instructions are part of the block (-1 none),
// `delay_special` one of the three may take an interrupt or change the status (the core's "delayed" state is kept).
bool tms320c3x_device::jit_form(uint32_t pc, bool ahead, bool single, JitBlock &blk, int &n, int &delay, bool &delay_special)
{
	const uint32_t *page = m_bus->rpage[pc >> PAGE_SHIFT];
	if (!page) return false;
	const uint32_t in_page = PAGE_WORDS - (pc & (PAGE_WORDS - 1));
	const bool repeat = !ahead && !single && (m_r[kRegST].i32[0] & 0x100) != 0;   // RM: a repeat block is active
	const uint32_t repeat_end = m_r[kRegRE].i32[0];
	const int max_n = single ? 1 : kJitMax;
	blk.pc = pc;
	blk.source = page + (pc & (PAGE_WORDS - 1));
	n = 0; delay = -1; delay_special = false;
	for (; n < max_n && uint32_t(n) < in_page; n++)
	{
		const uint32_t a = pc + uint32_t(n);
		if (n > 0 && hook_filter[a & kHookMask])
		{
			bool hooked = false;
			for (uint32_t h : hook_pc) hooked |= a == h;
			if (hooked) break;
		}
		const uint32_t op = blk.source[n];
		blk.words[n] = op;
		if (jit_class(op) == kFlow)
		{
			// A delayed branch decides, runs the three instructions after it, then goes: the four are one step of the program
			// (nothing interrupts them, no repeat block ends among them, a hook on one of the three is not seen), and one
			// block's end here. The three may lie in the next page (blk.cross). Only a branch among the three themselves is
			// left to the handler: the instructions after it would come from wherever it went.
			const auto h = s_tms320c3x_ops[op >> 21];
			if (h == &tms320c3x_device::brcd_imm || h == &tms320c3x_device::brd_imm || h == &tms320c3x_device::dbcd_imm || h == &tms320c3x_device::brcd_reg || h == &tms320c3x_device::dbcd_reg)
			{
				if (n > 0 && n + 4 > kJitMax) break;   // (the branch begins the next block)
				bool ok = true;
				for (int i = 1; i <= 3 && ok; i++)
				{
					const uint32_t sa = (a + uint32_t(i)) & 0xffffff;
					const uint32_t *sp = m_bus->rpage[sa >> PAGE_SHIFT];
					if (!sp) { ok = false; break; }
					const uint32_t sop = sp[sa & (PAGE_WORDS - 1)];
					const int c = jit_class(sop);
					if (c == kFlow) ok = false;
					if (c == kSpecial) delay_special = true;
					blk.words[n + i] = sop;
				}
				if (ok)
				{
					blk.cross = blk.compare = uint32_t(n) + 4 > in_page;
					delay = n; n += 4; break;
				}
				delay_special = false;
			}
			n++; break;
		}
		if (repeat && a == repeat_end) { n++; break; }
	}
	if (n == 0) return false;
	blk.rep_span = uint16_t(delay >= 0 ? delay : n - 1);
	// Code outside the program RAM (the routines the game copies into the CPU's own RAM, beside its variables): compared word
	// by word at every entry instead of counting the page's writes, so that stores to that page stay on the short path.
	if (pc >= kJitSpan) blk.compare = true;
	blk.count = uint16_t(n);
	return true;
}

// compiles the block that starts at `pc`; returns its index, or kJitNone when there is nothing to compile there
uint32_t tms320c3x_device::jit_compile(uint32_t pc, bool ahead, bool single)
{
	if (!m_jit_mem)
	{
		// (the static program: the buffer holds the blocks' counters only, and is not memory code can run from)
		// (off Windows x86-64 nothing is translated: the buffer is never code there either)
		m_jit_mem = static_cast<uint8_t *>(os::alloc_pages(kCodeBytes, !jit_static && CRUISN_X86_JIT));
		if (!m_jit_mem) { jit_enabled = false; return kJitNone; }
		jit_flush();
	}
	if (m_jit_used + size_t(kJitMax) * kBytesPerInst + kBlockOverhead > kCodeBytes || m_jit_blocks.size() > 0x7ffffff0u)
	{
		if (ahead) return kJitNone;
		jit_flush();
	}

	JitBlock blk;
	int n = 0, delay = -1;
	bool delay_special = false;
	if (!jit_form(pc, ahead, single, blk, n, delay, delay_special)) return kJitNone;

	const uint32_t pc_off = uint32_t(reinterpret_cast<uint8_t *>(&m_pc) - reinterpret_cast<uint8_t *>(this));
	const uint32_t ic_off = uint32_t(reinterpret_cast<uint8_t *>(&m_icount) - reinterpret_cast<uint8_t *>(this));
	const uint32_t st_off = uint32_t(reinterpret_cast<uint8_t *>(&m_r[kRegST].i32[0]) - reinterpret_cast<uint8_t *>(this));
	const uint32_t dl_off = uint32_t(reinterpret_cast<uint8_t *>(&m_delayed) - reinterpret_cast<uint8_t *>(this));
	Emit e{m_jit_mem + m_jit_used};
	uint8_t *const begin = e.p;
	std::vector<uint8_t *> exits;
	// The block recompiled from the ROMs ahead of time (c3x_recomp_registry.h): the same instructions, cut at the same
	// place, made by the C++ compiler. The run loop runs it like any block; it goes on to the next recompiled block itself
	// where the run loop would (its state: the index and the page count the test needs).
	if (recomp_enabled && !single)   // (a one-step block: the translator's; the recompiled block's state is the one of its table)
		if (const C3xRecompBlock *rb = recomp_find(blk, n))
		{
			blk.rfn = rb->fn;
			blk.genp = rb->state + 1;
			blk.linked = m_jit_mem;   // (a translated block that ends here goes back to the run loop, which runs this one)
			m_jit_blocks.push_back(blk);
			rb->state[0] = uint32_t(m_jit_blocks.size() - 1);
			recomp_used++;
			return rb->state[0];
		}
	// The block's page count at its last comparison with memory (jit_valid), where the code below can read it
	blk.genp = reinterpret_cast<uint32_t *>(e.p);
	e.d(0);
	// ...or a run of a recompiled block's instructions: the one-step block, the rest of a block (an address inside one),
	// a block cut short here. The block made is that run (it may be shorter than the one formed above).
	if (recomp_enabled)
	{
		int from = 0, to = 0;
		if (const C3xRecompBlock *rb = recomp_find_part(blk, n, single, from, to))
		{
			blk.rpart = rb->part;
			blk.rfrom = uint8_t(from); blk.rto = uint8_t(to);
			blk.count = uint16_t(to - from);
			blk.rep_span = uint16_t(rb->delay >= 0 && to == int(rb->count) ? rb->delay - from : to - from - 1);
			blk.linked = m_jit_mem;
			m_jit_used += size_t(e.p - begin);
			m_jit_blocks.push_back(blk);
			recomp_parts++;
			return uint32_t(m_jit_blocks.size() - 1);
		}
	}
	if (recomp_missed && recomp_enabled && c3x_recomp_sets()) recomp_missed->push_back(single ? pc | 0x80000000u : pc);
	if (!ahead && recomp_enabled && c3x_recomp_sets()) recomp_late++;
#if !CRUISN_X86_JIT
	if (recomp_collect)
	{
		// The recompiler where nothing can be translated: the block is formed as the translator forms it and kept (it is
		// what recomp_keep and recomp_write see), and the run loop interprets its instructions (see run()).
		blk.interp = true;
		m_jit_used += size_t(e.p - begin);
		m_jit_blocks.push_back(blk);
		return uint32_t(m_jit_blocks.size() - 1);
	}
#endif
	if (jit_static || !CRUISN_X86_JIT)
	{
		// no block of the recompiled program: nothing is translated (and where the translator cannot run - anywhere but
		// Windows x86-64 - never). The search ahead leaves the address alone; the run
		// loop gets a block without code, which stands for "interpret the instruction here" until memory changes there.
		if (ahead) return kJitNone;
		if (recomp_late_pcs < 16)
		{
			bool known = false;
			for (uint32_t i = 0; i < recomp_late_pcs; i++) known |= recomp_late_pc[i] == pc;
			if (!known) recomp_late_pc[recomp_late_pcs++] = pc;
		}
		blk.interp = true;
		blk.compare = true;
		blk.cross = false;
		blk.count = 1;
		blk.rep_span = 0;
		m_jit_used += size_t(e.p - begin);
		m_jit_blocks.push_back(blk);
		return uint32_t(m_jit_blocks.size() - 1);
	}

#if CRUISN_X86_JIT
	// The entry for a block that ends and goes straight on to this one (jit_entry): the frame is the other block's, and what
	// the run loop tests before it runs a block is tested here - room in the time slice for all of the block, no repeat
	// mode, memory unchanged since the block was last compared. Anything else: back to the run loop.
	blk.linked = e.p;
	e.b({0x83, 0xBB}); e.d(ic_off); e.b({uint8_t(n)});          // cmp dword [rbx + icount], n
	e.b({0x0F, 0x8C}); exits.push_back(e.p); e.d(0);            // jl out
	// ...in repeat mode: the repeat block must not end inside this block (before its last instruction)
	e.b({0xF6, 0x83}); e.d(st_off + 1); e.b({0x01});            // test byte [rbx + ST + 1], 1      (RM is bit 8)
	e.b({0x74, 20});                                            // jz over
	e.b({0x8B, 0x83}); e.d(uint32_t(reinterpret_cast<const uint8_t *>(&m_r[kRegRE].i32[0]) - reinterpret_cast<const uint8_t *>(this)));   // mov eax, [rbx + RE]
	e.b({0x2D}); e.d(pc);                                       // sub eax, the block's address
	e.b({0x83, 0xF8, uint8_t(blk.rep_span)});                   // cmp eax, rep_span
	e.b({0x0F, 0x82}); exits.push_back(e.p); e.d(0);            // jb out
	e.b({0x48, 0xB8}); e.q(uint64_t(reinterpret_cast<uintptr_t>(&m_jit_pagegen[pc >> PAGE_SHIFT])));   // mov rax, the page's count
	e.b({0x8B, 0x00});                                          // mov eax, [rax]
	e.b({0x3B, 0x05}); e.d(uint32_t(int32_t(reinterpret_cast<uint8_t *>(blk.genp) - (e.p + 4))));      // cmp eax, [the block's count]
	e.b({0x0F, 0x85}); exits.push_back(e.p); e.d(0);            // jne out
	e.b({0xEB, 0x08});                                          // jmp body
	uint8_t *const start = e.p;
	e.b({0x53});                         // push rbx
	e.b({0x48, 0x83, 0xEC, 0x50});       // sub rsp, 80       (the callees' 32 bytes; [rsp + 32] / [rsp + 36] a delayed branch's decision
	                                     // and target; [rsp + 48..63] a parallel store's value, address and host pointer)
	e.b({0x48, 0x89, 0xCB});             // mov rbx, rcx
	const uint8_t *const self = reinterpret_cast<const uint8_t *>(this);
	auto R = [&](uint32_t n) { return uint32_t(reinterpret_cast<const uint8_t *>(&m_r[n].i32[0]) - self); };
	auto call_handler = [&](uint32_t op, uint64_t target) {
		e.b({0x48, 0x89, 0xD9});                        // mov rcx, rbx
		e.b({0xBA}); e.d(op);                           // mov edx, op
		e.b({0x48, 0xB8}); e.q(target);                 // mov rax, handler
		e.b({0xFF, 0xD0});                              // call rax
	};
	auto load_eax = [&](uint32_t off) { e.b({0x8B, 0x83}); e.d(off); };
	auto load_edx = [&](uint32_t off) { e.b({0x8B, 0x93}); e.d(off); };
	auto store_eax = [&](uint32_t off) { e.b({0x89, 0x83}); e.d(off); };
	// ecx = ST without the flags in `clear` (a mask of the low byte)
	auto flags_begin = [&](uint8_t clear) { e.b({0x8B, 0x8B}); e.d(st_off); e.b({0x83, 0xE1, uint8_t(~clear)}); };
	// OR_NZ(eax) into ecx, then ST = ecx
	auto flags_nz_end = [&]() {
		e.b({0x8B, 0xD0, 0xC1, 0xEA, 0x1C, 0x83, 0xE2, 0x08, 0x0B, 0xCA});   // mov edx, eax / shr edx, 28 / and edx, 8 / or ecx, edx
		e.b({0x33, 0xD2, 0x85, 0xC0, 0x0F, 0x94, 0xC2, 0x8D, 0x0C, 0x91});   // xor edx, edx / test eax, eax / setz dl / lea ecx, [rcx + rdx*4]
		e.b({0x89, 0x8B}); e.d(st_off);                                      // mov [rbx + ST], ecx
	};
	// MPYF written out as x86 code: the interpreter's integer algorithm (320c3x_ops.ipp, mpyf) step for step, the same
	// flags (N 8, Z 4, V 2, UF 0x10, LV 0x20, LUF 0x40). d, a, b2: the registers' offsets (mantissa, the exponent at +4).
	auto emit_mpyf = [&](uint32_t d, uint32_t a, uint32_t b2) {
		auto jcc = [&](uint8_t cc) { e.b({0x0F, cc}); uint8_t *p = e.p; e.d(0); return p; };
		auto jmp = [&]() { e.b({0xE9}); uint8_t *p = e.p; e.d(0); return p; };
		auto land = [&](uint8_t *p) { const int32_t rel = int32_t(e.p - (p + 4)); std::memcpy(p, &rel, 4); };
		e.b({0x81, 0xA3}); e.d(st_off); e.d(~uint32_t(8 | 4 | 2 | 0x10));           // and dword [rbx + ST], ~(N | Z | V | UF)
		e.b({0x8B, 0x83}); e.d(a + 4); e.b({0x83, 0xF8, 0x80});                       // mov eax, [a.exp] / cmp eax, -128
		uint8_t *z1 = jcc(0x84);                                                       // je zero
		e.b({0x8B, 0x8B}); e.d(b2 + 4); e.b({0x83, 0xF9, 0x80});                      // mov ecx, [b.exp] / cmp ecx, -128
		uint8_t *z2 = jcc(0x84);                                                       // je zero
		e.b({0x01, 0xC1});                                                             // add ecx, eax                exp = ea + eb
		e.b({0x8B, 0x83}); e.d(a); e.b({0xC1, 0xF8, 0x08, 0x35}); e.d(0x800000); e.b({0x48, 0x63, 0xC0});        // mov eax, [a] / sar eax, 8 / xor eax, 0x800000 / movsxd rax, eax
		e.b({0x8B, 0x93}); e.d(b2); e.b({0xC1, 0xFA, 0x08, 0x81, 0xF2}); e.d(0x800000); e.b({0x48, 0x63, 0xD2}); // the same for b into rdx
		e.b({0x48, 0x0F, 0xAF, 0xC2, 0x48, 0xC1, 0xF8, 0x0F});                         // imul rax, rdx / sar rax, 15     man, 1.2.31
		e.b({0x48, 0x85, 0xC0});                                                       // test rax, rax
		uint8_t *zm = jcc(0x84);                                                       // je underflow    (man == 0: exponent -128, which the underflow path makes)
		// |man| >= 2.0: the high half of rax is not 0 or -1
		e.b({0x48, 0x89, 0xC2, 0x48, 0xC1, 0xFA, 0x20, 0x48, 0x83, 0xFA, 0x01});       // mov rdx, rax / sar rdx, 32 / cmp rdx, 1
		uint8_t *neg = jcc(0x8C);                                                      // jl not_big
		e.b({0x48, 0xD1, 0xF8, 0xFF, 0xC1});                                           // sar rax, 1 / inc ecx
		e.b({0x48, 0x89, 0xC2, 0x48, 0xC1, 0xFA, 0x20, 0x48, 0x83, 0xFA, 0x01});       // mov rdx, rax / sar rdx, 32 / cmp rdx, 1
		uint8_t *n1 = jcc(0x8C);                                                       // jl normalized
		e.b({0x48, 0xD1, 0xF8, 0xFF, 0xC1});                                           // sar rax, 1 / inc ecx
		uint8_t *n2 = jmp();
		land(neg);
		e.b({0x48, 0x83, 0xFA, 0xFF});                                                 // cmp rdx, -1
		uint8_t *n3 = jcc(0x8D);                                                       // jge normalized
		e.b({0x48, 0xD1, 0xF8, 0xFF, 0xC1});                                           // sar rax, 1 / inc ecx
		land(n1); land(n2); land(n3);
		e.b({0x83, 0xF9, 0x80});                                                       // cmp ecx, -128
		uint8_t *ok = jcc(0x8F);                                                       // jg no_underflow
		land(zm);
		e.b({0xB8}); e.d(0x80000000u); e.b({0xB9}); e.d(uint32_t(-128));               // mov eax, 0x80000000 / mov ecx, -128
		e.b({0x81, 0x8B}); e.d(st_off); e.d(0x10 | 0x40);                              // or dword [rbx + ST], UF | LUF
		uint8_t *st1 = jmp();
		land(ok);
		e.b({0x83, 0xF9, 0x7F});                                                       // cmp ecx, 127
		uint8_t *st2 = jcc(0x8E);                                                      // jle store
		e.b({0x48, 0xC1, 0xF8, 0x3F, 0x48, 0xF7, 0xD0});                               // sar rax, 63 / not rax       0 for a negative man, else 0xffffffff
		e.b({0xB9}); e.d(127);                                                         // mov ecx, 127
		e.b({0x81, 0x8B}); e.d(st_off); e.d(2 | 0x20);                                 // or dword [rbx + ST], V | LV
		land(st1); land(st2);
		e.b({0x35}); e.d(0x80000000u);                                                 // xor eax, 0x80000000         the implicit one taken out, the sign put back
		uint8_t *fl = jmp();
		land(z1); land(z2);
		e.b({0x33, 0xC0, 0xB9}); e.d(uint32_t(-128));                                  // xor eax, eax / mov ecx, -128    (an operand is zero: 0, exponent -128)
		land(fl);
		e.b({0x89, 0x83}); e.d(d); e.b({0x89, 0x8B}); e.d(d + 4);                     // mov [d], eax / mov [d.exp], ecx
		// OR_NZF: N from the mantissa's top bit, Z when the exponent is -128
		e.b({0x8B, 0xD0, 0xC1, 0xEA, 0x1C, 0x83, 0xE2, 0x08});                        // mov edx, eax / shr edx, 28 / and edx, 8
		e.b({0x83, 0xF9, 0x80});                                                       // cmp ecx, -128
		e.b({0x0F, 0x94, 0xC1, 0x0F, 0xB6, 0xC9, 0xC1, 0xE1, 0x02, 0x0B, 0xD1});       // sete cl / movzx ecx, cl / shl ecx, 2 / or edx, ecx
		e.b({0x09, 0x93}); e.d(st_off);                                                // or [rbx + ST], edx
	};
	// ADDF / SUBF written out: the interpreter's algorithm (320c3x_ops.ipp, addf / subf) for the usual case - both operands
	// not zero, exponents less than 32 apart, a result that is not zero and neither under- nor overflows. Everything else
	// (and those cases set flags the usual one does not) goes to the routine, which starts again from the operands: nothing
	// has been stored before the decision. d = a + b, or d = a - b; the operands may be the destination.
	using D = tms320c3x_device;
	auto emit_addf = [&](uint32_t d, uint32_t a, uint32_t b2, bool sub) {
		auto jcc = [&](uint8_t cc) { e.b({0x0F, cc}); uint8_t *p = e.p; e.d(0); return p; };
		auto jmp = [&]() { e.b({0xE9}); uint8_t *p = e.p; e.d(0); return p; };
		auto land = [&](uint8_t *p) { const int32_t rel = int32_t(e.p - (p + 4)); std::memcpy(p, &rel, 4); };
		std::vector<uint8_t *> slow;
		e.b({0x0F, 0xBE, 0x83}); e.d(a + 4);                                           // movsx eax, byte [a.exp]
		e.b({0x0F, 0xBE, 0x8B}); e.d(b2 + 4);                                          // movsx ecx, byte [b.exp]
		e.b({0x83, 0xF8, 0x80}); slow.push_back(jcc(0x84));                            // cmp eax, -128 / je slow
		e.b({0x83, 0xF9, 0x80}); slow.push_back(jcc(0x84));                            // cmp ecx, -128 / je slow
		e.b({0x4C, 0x63, 0x83}); e.d(a); e.b({0x49, 0x0F, 0xBA, 0xF8, 0x1F});          // movsxd r8, [a] / btc r8, 31      m1, 1.1.31
		e.b({0x4C, 0x63, 0x8B}); e.d(b2); e.b({0x49, 0x0F, 0xBA, 0xF9, 0x1F});         // movsxd r9, [b] / btc r9, 31      m2
		e.b({0x89, 0xC2, 0x29, 0xCA});                                                 // mov edx, eax / sub edx, ecx     ea - eb
		uint8_t *second = jcc(0x8E);                                                   // jle b_bigger
		e.b({0x83, 0xFA, 0x20}); slow.push_back(jcc(0x8D));                            // cmp edx, 32 / jge slow
		e.b({0x41, 0x89, 0xC2, 0x89, 0xD1, 0x49, 0xD3, 0xF9});                         // mov r10d, eax / mov ecx, edx / sar r9, cl
		uint8_t *aligned = jmp();
		land(second);
		e.b({0xF7, 0xDA, 0x83, 0xFA, 0x20}); slow.push_back(jcc(0x8D));                // neg edx / cmp edx, 32 / jge slow
		e.b({0x41, 0x89, 0xCA, 0x89, 0xD1, 0x49, 0xD3, 0xF8});                         // mov r10d, ecx / mov ecx, edx / sar r8, cl
		land(aligned);
		if (sub) e.b({0x4D, 0x29, 0xC8}); else e.b({0x4D, 0x01, 0xC8});               // sub r8, r9  |  add r8, r9      man
		slow.push_back(jcc(0x84));                                                     // jz slow         (zero: the routine sets its flags)
		e.b({0x4C, 0x89, 0xC2, 0x48, 0xC1, 0xFA, 0x20, 0x48, 0xFF, 0xC2});             // mov rdx, r8 / sar rdx, 32 / inc rdx
		e.b({0x48, 0x83, 0xFA, 0x01});                                                 // cmp rdx, 1
		uint8_t *not_big = jcc(0x86);                                                  // jbe not_big     (the high half 0 or -1)
		e.b({0x49, 0xD1, 0xF8, 0x41, 0xFF, 0xC2});                                     // sar r8, 1 / inc r10d
		uint8_t *norm1 = jmp();
		land(not_big);
		e.b({0x4C, 0x89, 0xC2, 0x48, 0xC1, 0xFA, 0x1F, 0x48, 0xFF, 0xC2});             // mov rdx, r8 / sar rdx, 31 / inc rdx
		e.b({0x48, 0x83, 0xFA, 0x01});                                                 // cmp rdx, 1
		uint8_t *norm2 = jcc(0x87);                                                    // ja normalized   (1.0 <= |man| < 2.0)
		// |man| < 1.0: shifted left by the leading zeros (positive) or ones (negative) of its low 32 bits
		e.b({0x44, 0x89, 0xC0, 0x89, 0xC2, 0xC1, 0xFA, 0x1F, 0x31, 0xD0});             // mov eax, r8d / mov edx, eax / sar edx, 31 / xor eax, edx
		slow.push_back(jcc(0x84));                                                     // jz slow         (-1: a shift by 32)
		e.b({0x0F, 0xBD, 0xC0, 0xB9}); e.d(31); e.b({0x29, 0xC1});                     // bsr eax, eax / mov ecx, 31 / sub ecx, eax
		e.b({0x49, 0xD3, 0xE0, 0x41, 0x29, 0xCA});                                     // shl r8, cl / sub r10d, ecx
		land(norm1); land(norm2);
		e.b({0x41, 0x83, 0xFA, 0x80}); slow.push_back(jcc(0x8E));                      // cmp r10d, -128 / jle slow    (underflow)
		e.b({0x41, 0x83, 0xFA, 0x7F}); slow.push_back(jcc(0x8F));                      // cmp r10d, 127 / jg slow      (overflow)
		e.b({0x44, 0x89, 0xC0, 0x35}); e.d(0x80000000u);                               // mov eax, r8d / xor eax, 0x80000000
		e.b({0x89, 0x83}); e.d(d); e.b({0x44, 0x89, 0x93}); e.d(d + 4);               // mov [d], eax / mov [d.exp], r10d
		e.b({0x81, 0xA3}); e.d(st_off); e.d(~uint32_t(8 | 4 | 2 | 0x10));             // and dword [rbx + ST], ~(N | Z | V | UF)
		e.b({0xC1, 0xE8, 0x1C, 0x83, 0xE0, 0x08, 0x09, 0x83}); e.d(st_off);          // shr eax, 28 / and eax, 8 / or [rbx + ST], eax
		uint8_t *done = jmp();
		for (uint8_t *p : slow) land(p);
		{
			void (D::*fn)(tmsreg &, tmsreg &, tmsreg &) = sub ? &D::subf : &D::addf;
			uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
			e.b({0x48, 0x89, 0xD9});                                        // mov rcx, rbx
			e.b({0x48, 0x8D, 0x93}); e.d(d);                                // lea rdx, [rbx + destination]
			e.b({0x4C, 0x8D, 0x83}); e.d(a);                                // lea r8, [rbx + first operand]
			e.b({0x4C, 0x8D, 0x8B}); e.d(b2);                               // lea r9, [rbx + second operand]
			e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});              // mov rax, the routine / call rax
		}
		land(done);
	};
	// FLOAT in place (int2float): the integer in the register's mantissa word becomes a float. Shifted left by its leading
	// zeros (ones, if negative); 0 and -1 are the two cases without them.
	auto emit_float = [&](uint32_t reg) {
		auto jcc = [&](uint8_t cc) { e.b({0x0F, cc}); uint8_t *p = e.p; e.d(0); return p; };
		auto jmp = [&]() { e.b({0xE9}); uint8_t *p = e.p; e.d(0); return p; };
		auto land = [&](uint8_t *p) { const int32_t rel = int32_t(e.p - (p + 4)); std::memcpy(p, &rel, 4); };
		e.b({0x81, 0xA3}); e.d(st_off); e.d(~uint32_t(8 | 4 | 2 | 0x10));             // and dword [rbx + ST], ~(N | Z | V | UF)
		e.b({0x8B, 0x83}); e.d(reg);                                                   // mov eax, [reg]
		e.b({0x89, 0xC2, 0xC1, 0xFA, 0x1F, 0x31, 0xC2});                               // mov edx, eax / sar edx, 31 / xor edx, eax
		uint8_t *special = jcc(0x84);                                                  // jz special      (0 or -1)
		e.b({0x0F, 0xBD, 0xCA, 0x44, 0x8B, 0xC1});                                     // bsr ecx, edx / mov r8d, ecx       exponent
		e.b({0xF7, 0xD9, 0x83, 0xC1, 0x1F, 0xD3, 0xE0});                               // neg ecx / add ecx, 31 / shl eax, cl
		e.b({0x35}); e.d(0x80000000u);                                                 // xor eax, 0x80000000
		e.b({0x89, 0x83}); e.d(reg); e.b({0x44, 0x89, 0x83}); e.d(reg + 4);           // mov [reg], eax / mov [reg.exp], r8d
		e.b({0xC1, 0xE8, 0x1C, 0x83, 0xE0, 0x08, 0x09, 0x83}); e.d(st_off);          // shr eax, 28 / and eax, 8 / or [rbx + ST], eax
		uint8_t *done1 = jmp();
		land(special);
		e.b({0x85, 0xC0});                                                             // test eax, eax
		uint8_t *minus1 = jcc(0x85);                                                   // jnz minus1
		e.b({0xC7, 0x83}); e.d(reg); e.d(0); e.b({0xC7, 0x83}); e.d(reg + 4); e.d(uint32_t(-128));   // 0: mantissa 0, exponent -128
		e.b({0x83, 0x8B}); e.d(st_off); e.b({0x04});                                  // or dword [rbx + ST], Z
		uint8_t *done2 = jmp();
		land(minus1);
		e.b({0xC7, 0x83}); e.d(reg); e.d(0x80000000u); e.b({0xC7, 0x83}); e.d(reg + 4); e.d(uint32_t(-1));   // -1: mantissa 0x80000000, exponent -1
		e.b({0x83, 0x8B}); e.d(st_off); e.b({0x08});                                  // or dword [rbx + ST], N
		land(done1); land(done2);
	};
	// FIX in place (float2int): the float becomes an integer in its mantissa word (the exponent word stays). An exponent of
	// 31 or more (saturation, V) goes to the routine.
	auto emit_fix = [&](uint32_t reg, bool setflags) {
		auto jcc = [&](uint8_t cc) { e.b({0x0F, cc}); uint8_t *p = e.p; e.d(0); return p; };
		auto jmp = [&]() { e.b({0xE9}); uint8_t *p = e.p; e.d(0); return p; };
		auto land = [&](uint8_t *p) { const int32_t rel = int32_t(e.p - (p + 4)); std::memcpy(p, &rel, 4); };
		e.b({0x0F, 0xBE, 0x8B}); e.d(reg + 4);                                         // movsx ecx, byte [reg.exp]
		e.b({0x83, 0xF9, 0x1F}); uint8_t *slow = jcc(0x8D);                            // cmp ecx, 31 / jge slow
		e.b({0x8B, 0x83}); e.d(reg);                                                   // mov eax, [reg]
		e.b({0x85, 0xC9}); uint8_t *small = jcc(0x88);                                 // test ecx, ecx / js small      (|value| < 1)
		e.b({0xBA}); e.d(1); e.b({0xD3, 0xE2});                                        // mov edx, 1 / shl edx, cl      1 << exponent
		e.b({0xF7, 0xD9, 0x83, 0xC1, 0x1F, 0xD3, 0xF8, 0x31, 0xD0});                   // neg ecx / add ecx, 31 / sar eax, cl / xor eax, edx
		uint8_t *store = jmp();
		land(small);
		e.b({0xC1, 0xF8, 0x1F});                                                       // sar eax, 31
		land(store);
		e.b({0x89, 0x83}); e.d(reg);                                                   // mov [reg], eax
		if (setflags)
		{
			e.b({0x81, 0xA3}); e.d(st_off); e.d(~uint32_t(8 | 4 | 2 | 0x10));         // and dword [rbx + ST], ~(N | Z | V | UF)
			e.b({0x8B, 0xD0, 0xC1, 0xEA, 0x1C, 0x83, 0xE2, 0x08});                    // mov edx, eax / shr edx, 28 / and edx, 8
			e.b({0x33, 0xC9, 0x85, 0xC0, 0x0F, 0x94, 0xC1, 0x8D, 0x14, 0x8A});        // xor ecx, ecx / test eax, eax / setz cl / lea edx, [rdx + rcx*4]
			e.b({0x09, 0x93}); e.d(st_off);                                           // or [rbx + ST], edx
		}
		uint8_t *done = jmp();
		land(slow);
		{
			void (D::*fn)(tmsreg &, bool) = &D::float2int;
			uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
			e.b({0x48, 0x89, 0xD9}); e.b({0x48, 0x8D, 0x93}); e.d(reg);              // mov rcx, rbx / lea rdx, [rbx + reg]
			e.b({0x41, 0xB8}); e.d(setflags ? 1u : 0u);                               // mov r8d, setflags
			e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});                        // mov rax, float2int / call rax
		}
		land(done);
	};
	// The instructions written out as x86 code: integer loads, arithmetic, logic and shifts, each the handler's macro (LDI,
	// ADDI, SUBI, CMPI, AND, OR, XOR, ANDN, NOT, TSTB, LSH) line for line, and STI. The destination is R0..R7 (which sets the
	// flags) or AR0..AR7, DP, IR0, IR1 (which does not); the other registers are kSpecial and stay with the handlers.
	// Whatever the code here does not do itself goes to the handler before anything has been changed:
	//   * ADDI and SUBI saturate in overflow mode: OVM set at run time;
	//   * a memory operand outside the pages with a host pointer (the board's I/O): the handler asks the bus.
	int nat_pending = 0; uint32_t nat_next = 0; bool nat_mem = false, nat_slots = false;   // (set by the loop below for each instruction)
	auto native = [&](uint32_t op, void (tms320c3x_device::*h)(uint32_t), uint64_t target) -> bool {
		using D = tms320c3x_device;
		enum { kLoad, kAnd, kOr, kXor, kAndn, kNot, kTstb, kAdd, kSub, kCmp, kStore, kLoadU, kMul, kStoreF, kLoadF };
		enum { fReg, fImm, fRegReg, fDir, fInd };
		static const struct { void (D::*h)(uint32_t); int what, form; } table[] = {
			{&D::ldi_reg, kLoad, fReg}, {&D::ldi_dir, kLoad, fDir}, {&D::ldi_ind, kLoad, fInd},
			{&D::ldiu_reg, kLoadU, fReg}, {&D::ldiu_dir, kLoadU, fDir}, {&D::ldiu_ind, kLoadU, fInd},
			{&D::and_reg, kAnd, fReg}, {&D::and_imm, kAnd, fImm}, {&D::and3_regreg, kAnd, fRegReg}, {&D::and_dir, kAnd, fDir}, {&D::and_ind, kAnd, fInd},
			{&D::or_reg, kOr, fReg}, {&D::or_imm, kOr, fImm}, {&D::or3_regreg, kOr, fRegReg}, {&D::or_dir, kOr, fDir}, {&D::or_ind, kOr, fInd},
			{&D::xor_reg, kXor, fReg}, {&D::xor_imm, kXor, fImm}, {&D::xor3_regreg, kXor, fRegReg}, {&D::xor_dir, kXor, fDir}, {&D::xor_ind, kXor, fInd},
			{&D::andn_reg, kAndn, fReg}, {&D::andn_imm, kAndn, fImm}, {&D::andn_dir, kAndn, fDir}, {&D::andn_ind, kAndn, fInd},
			{&D::not_reg, kNot, fReg}, {&D::not_imm, kNot, fImm}, {&D::not_dir, kNot, fDir}, {&D::not_ind, kNot, fInd},
			{&D::tstb_reg, kTstb, fReg}, {&D::tstb_imm, kTstb, fImm}, {&D::tstb3_regreg, kTstb, fRegReg}, {&D::tstb_dir, kTstb, fDir}, {&D::tstb_ind, kTstb, fInd},
			{&D::addi_reg, kAdd, fReg}, {&D::addi_imm, kAdd, fImm}, {&D::addi3_regreg, kAdd, fRegReg}, {&D::addi_dir, kAdd, fDir}, {&D::addi_ind, kAdd, fInd},
			{&D::subi_reg, kSub, fReg}, {&D::subi_imm, kSub, fImm}, {&D::subi3_regreg, kSub, fRegReg}, {&D::subi_dir, kSub, fDir}, {&D::subi_ind, kSub, fInd},
			{&D::cmpi_reg, kCmp, fReg}, {&D::cmpi_imm, kCmp, fImm}, {&D::cmpi3_regreg, kCmp, fRegReg}, {&D::cmpi_dir, kCmp, fDir}, {&D::cmpi_ind, kCmp, fInd},
			{&D::sti_dir, kStore, fDir}, {&D::sti_ind, kStore, fInd},
			{&D::mpyi_reg, kMul, fReg}, {&D::mpyi_imm, kMul, fImm}, {&D::mpyi3_regreg, kMul, fRegReg}, {&D::mpyi_dir, kMul, fDir}, {&D::mpyi_ind, kMul, fInd},
			{&D::stf_dir, kStoreF, fDir}, {&D::stf_ind, kStoreF, fInd}, {&D::ldf_reg, kLoadF, fReg}, {&D::ldf_dir, kLoadF, fDir}, {&D::ldf_ind, kLoadF, fInd},
			{&D::push, kStore, fInd}, {&D::pop, kLoad, fInd}, {&D::pushf, kStoreF, fInd}, {&D::popf, kLoadF, fInd},   // (through SP, see below)
		};
		const uint32_t dreg = (op >> 16) & 31, sreg = op & 31, s1reg = (op >> 8) & 31;
		const uint32_t simm = uint32_t(int32_t(int16_t(op))), uimm = uint16_t(op);
		const bool flags = dreg < 8;
		auto tail = [&](std::vector<uint8_t *> &slow) {
			if (slow.empty()) return;
				{
				// The handler instead. One that may reach the bus gets what the bus can see first: the cycle count up to and
				// including this instruction and the program counter; afterwards the count is put back, so that both ways
				// leave the same amount for the block to subtract later - unless the time slice was ended.
				const bool bus = nat_mem;
				e.b({0xEB, uint8_t(bus ? (nat_slots ? 44 : 57) : 20)});         // jmp over
				for (uint8_t *x : slow) { const int32_t rel = int32_t(e.p - (x + 4)); std::memcpy(x, &rel, 4); }
				if (bus)
				{
					e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(nat_pending)});    // sub dword [rbx + icount], pending
					e.b({0xC7, 0x83}); e.d(pc_off); e.d(nat_next);                  // mov dword [rbx + pc], next
				}
				call_handler(op, target);
				if (bus)
				{
					if (!nat_slots)
					{
						e.b({0x83, 0xBB}); e.d(ic_off); e.b({0x00});                // cmp dword [rbx + icount], 0
						e.b({0x0F, 0x8E}); exits.push_back(e.p); e.d(0);            // jle out     (the time slice was ended)
					}
					e.b({0x83, 0x83}); e.d(ic_off); e.b({uint8_t(nat_pending)});    // add dword [rbx + icount], pending
				}
			}
		};

		// ---- memory operands of the floating point and the parallel instructions
		struct Ind { uint32_t mode, areg, disp, how, by; bool ok, changes; };
		auto ind_of = [&](uint32_t o, uint32_t disp) {
			Ind i; i.mode = (o >> 3) & 31; i.areg = 8 + (o & 7); i.disp = disp; i.how = i.mode & 7; i.by = i.mode >> 3;
			i.ok = i.mode == 0x18 || (i.by <= 2 && i.how <= 5); i.changes = i.mode != 0x18 && i.how >= 2;
			return i;
		};
		// eax = the operand's address (24 bits); r9d (first) / ecx (second) = the register's new value when it changes
		auto address = [&](const Ind &i, bool is_second) {
			load_eax(R(i.areg));
			if (i.mode == 0x18) { e.b({0x25}); e.d(0xffffff); return; }
			const bool sub = (i.how & 1) != 0;
			if (i.how <= 3)
			{
				if (i.by == 0) { e.b({uint8_t(sub ? 0x2D : 0x05)}); e.d(i.disp); }                    // add / sub eax, d
				else { e.b({uint8_t(sub ? 0x2B : 0x03), 0x83}); e.d(R(i.by == 1 ? 17 : 18)); }        // add / sub eax, [rbx + IRn]
				if (i.how >= 2) { if (is_second) e.b({0x8B, 0xC8}); else e.b({0x44, 0x8B, 0xC8}); }   // mov ecx / r9d, eax
			}
			else if (is_second)
			{
				e.b({0x8B, 0xC8});                                                                    // mov ecx, eax
				if (i.by == 0) { e.b({0x81, uint8_t(sub ? 0xE9 : 0xC1)}); e.d(i.disp); }              // add / sub ecx, d
				else { e.b({uint8_t(sub ? 0x2B : 0x03), 0x8B}); e.d(R(i.by == 1 ? 17 : 18)); }        // add / sub ecx, [rbx + IRn]
			}
			else
			{
				e.b({0x44, 0x8B, 0xC8});                                                              // mov r9d, eax
				if (i.by == 0) { e.b({0x41, 0x81, uint8_t(sub ? 0xE9 : 0xC1)}); e.d(i.disp); }        // add / sub r9d, d
				else { e.b({0x44, uint8_t(sub ? 0x2B : 0x03), 0x8B}); e.d(R(i.by == 1 ? 17 : 18)); }  // add / sub r9d, [rbx + IRn]
			}
			e.b({0x25}); e.d(0xffffff);                                                               // and eax, 0xffffff
		};
		// r8 (r10) = the host pointer of the page of the address in eax, or to the handler
		auto page_r8 = [&](std::vector<uint8_t *> &slow) {
			e.b({0x8B, 0xD0, 0xC1, 0xEA, uint8_t(PAGE_SHIFT)});         // mov edx, eax / shr edx, 12
			e.b({0x49, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(&m_bus->rpage[0])));   // mov r10, the page table
			e.b({0x4D, 0x8B, 0x04, 0xD2});                              // mov r8, [r10 + rdx*8]
			e.b({0x4D, 0x85, 0xC0});                                    // test r8, r8
			e.b({0x0F, 0x84}); slow.push_back(e.p); e.d(0);             // jz slow
		};
		auto page_r10 = [&](std::vector<uint8_t *> &slow, bool for_write) {
			const uintptr_t table = for_write ? reinterpret_cast<uintptr_t>(m_jit_wpage.data()) : reinterpret_cast<uintptr_t>(&m_bus->rpage[0]);
			e.b({0x8B, 0xD0, 0xC1, 0xEA, uint8_t(PAGE_SHIFT)});         // mov edx, eax / shr edx, 12
			e.b({0x49, 0xBA}); e.q(uint64_t(table));                    // mov r10, the page table
			e.b({0x4D, 0x8B, 0x14, 0xD2});                              // mov r10, [r10 + rdx*8]
			e.b({0x4D, 0x85, 0xD2});                                    // test r10, r10
			e.b({0x0F, 0x84}); slow.push_back(e.p); e.d(0);             // jz slow
		};
		// LONG2FP of edx into a register (eax is used)
		auto long2fp = [&](uint32_t reg) {
			e.b({0x8B, 0xC2, 0xC1, 0xE0, 0x08}); store_eax(reg);        // mov eax, edx / shl eax, 8 / mov [mantissa], eax
			e.b({0xC1, 0xFA, 0x18, 0x89, 0x93}); e.d(reg + 4);          // sar edx, 24 / mov [exponent], edx
		};

		// ---- floating point: the operands are put where the handler puts them, then the interpreter's own routine (ADDF,
		// SUBF, MPYF, int2float, float2int: the bit-exact C3x arithmetic) is called, without the handler's decoding
		{
			enum { fnAdd, fnSub, fnMpy, fnFloat, fnFix };
			enum { oD7, oD31, oS7, oS31, oS1, oT1, oT2 };
			// where the memory / constant operand comes from (it goes to TEMP1; sInd1b: TEMP2; sIndInd: both)
			enum { sNone, sImm, sDir, sInd, sInd1a, sInd1b, sIndInd };
			static const struct { void (D::*h)(uint32_t); int fn, dst, a, b, src; } ftab[] = {
				{&D::addf_reg, fnAdd, oD7, oD7, oS7, sNone}, {&D::addf_imm, fnAdd, oD7, oD7, oT1, sImm}, {&D::addf_dir, fnAdd, oD7, oD7, oT1, sDir}, {&D::addf_ind, fnAdd, oD7, oD7, oT1, sInd},
				{&D::subf_reg, fnSub, oD7, oD7, oS7, sNone}, {&D::subf_imm, fnSub, oD7, oD7, oT1, sImm}, {&D::subf_dir, fnSub, oD7, oD7, oT1, sDir}, {&D::subf_ind, fnSub, oD7, oD7, oT1, sInd},
				{&D::mpyf_reg, fnMpy, oD31, oD31, oS31, sNone}, {&D::mpyf_imm, fnMpy, oD31, oD31, oT1, sImm}, {&D::mpyf_dir, fnMpy, oD31, oD31, oT1, sDir}, {&D::mpyf_ind, fnMpy, oD31, oD31, oT1, sInd},
				{&D::cmpf_reg, fnSub, oT2, oD7, oS7, sNone}, {&D::cmpf_imm, fnSub, oT2, oD7, oT1, sImm}, {&D::cmpf_dir, fnSub, oT2, oD7, oT1, sDir}, {&D::cmpf_ind, fnSub, oT2, oD7, oT1, sInd},
				{&D::subrf_reg, fnSub, oD7, oS7, oD7, sNone},
				{&D::addf3_regreg, fnAdd, oD7, oS1, oS7, sNone}, {&D::addf3_indreg, fnAdd, oD7, oT1, oS7, sInd1a}, {&D::addf3_regind, fnAdd, oD7, oS1, oT2, sInd1b}, {&D::addf3_indind, fnAdd, oD7, oT1, oT2, sIndInd},
				{&D::subf3_regreg, fnSub, oD7, oS1, oS7, sNone}, {&D::subf3_indreg, fnSub, oD7, oT1, oS7, sInd1a}, {&D::subf3_regind, fnSub, oD7, oS1, oT2, sInd1b}, {&D::subf3_indind, fnSub, oD7, oT1, oT2, sIndInd},
				{&D::mpyf3_regreg, fnMpy, oD7, oS1, oS7, sNone}, {&D::mpyf3_indreg, fnMpy, oD7, oT1, oS7, sInd1a}, {&D::mpyf3_regind, fnMpy, oD7, oS1, oT2, sInd1b}, {&D::mpyf3_indind, fnMpy, oD7, oT1, oT2, sIndInd},
				{&D::cmpf3_regreg, fnSub, oT1, oS1, oS7, sNone}, {&D::cmpf3_indreg, fnSub, oT1, oT1, oS7, sInd1a}, {&D::cmpf3_regind, fnSub, oT1, oS1, oT2, sInd1b}, {&D::cmpf3_indind, fnSub, oT1, oT1, oT2, sIndInd},
				{&D::float_reg, fnFloat, oD7, 0, 0, sNone}, {&D::float_imm, fnFloat, oD7, 0, 0, sImm}, {&D::float_dir, fnFloat, oD7, 0, 0, sDir}, {&D::float_ind, fnFloat, oD7, 0, 0, sInd},
				{&D::fix_reg, fnFix, oD31, 0, 0, sNone}, {&D::fix_imm, fnFix, oD31, 0, 0, sImm}, {&D::fix_dir, fnFix, oD31, 0, 0, sDir}, {&D::fix_ind, fnFix, oD31, 0, 0, sInd},
			};
			for (const auto &f : ftab)
			{
				if (f.h != h) continue;
				const uint32_t kTemp1 = 32, kTemp2 = 33;
				auto where = [&](int o) -> uint32_t {
					switch (o)
					{
					case oD7: return R(dreg & 7); case oD31: return R(dreg); case oS7: return R(sreg & 7); case oS31: return R(sreg);
					case oS1: return R(s1reg & 7); case oT1: return R(kTemp1); default: return R(kTemp2);
					}
				};
				// a memory operand: direct, or indirect through ARn with a constant (1 in the three-operand instructions), IR0
				// or IR1; not the circular forms
				const Ind first = ind_of(op >> 8, f.src == sInd ? (op & 0xff) : 1), second = ind_of(op, 1);
				if ((f.src == sInd || f.src == sInd1a || f.src == sIndInd) && !first.ok) return false;
				if ((f.src == sInd1b || f.src == sIndInd) && !second.ok) return false;
				std::vector<uint8_t *> slow;
				const uint32_t temp = f.src == sInd1b ? R(kTemp2) : R(kTemp1);
				bool have_word = false;   // edx holds the operand as a memory word
				if (f.src == sIndInd)
				{
					// both addresses from the registers as they are, the second register's change at once, the first one's
					// after it (the handlers' "deferred" update)
					address(first, false);
					page_r8(slow);
					e.b({0x44, 0x8B, 0xD8});                                    // mov r11d, eax          (first address)
					address(second, true);
					page_r10(slow, false);
					if (second.changes) { e.b({0x89, 0x8B}); e.d(R(second.areg)); }         // mov [rbx + ARm], ecx
					if (first.changes) { e.b({0x44, 0x89, 0x8B}); e.d(R(first.areg)); }     // mov [rbx + ARn], r9d
					e.b({0x25}); e.d(PAGE_WORDS - 1);                           // and eax, 0xfff
					e.b({0x41, 0x8B, 0x14, 0x82});                              // mov edx, [r10 + rax*4]  (second operand)
					long2fp(R(kTemp2));
					e.b({0x41, 0x81, 0xE3}); e.d(PAGE_WORDS - 1);               // and r11d, 0xfff
					e.b({0x43, 0x8B, 0x14, 0x98});                              // mov edx, [r8 + r11*4]   (first operand)
					long2fp(R(kTemp1));
				}
				else if (f.src == sDir || f.src == sInd || f.src == sInd1a || f.src == sInd1b)
				{
					const Ind &i = f.src == sInd1b ? second : first;
					if (f.src == sDir)
					{
						e.b({0x0F, 0xB6, 0x83}); e.d(R(16));                    // movzx eax, byte [rbx + DP]
						e.b({0xC1, 0xE0, 0x10});                                // shl eax, 16
						e.b({0x0D}); e.d(uimm);                                 // or eax, the address' low word
					}
					else address(i, false);
					page_r8(slow);
					if (f.src != sDir && i.changes) { e.b({0x44, 0x89, 0x8B}); e.d(R(i.areg)); }   // mov [rbx + ARn], r9d
					e.b({0x25}); e.d(PAGE_WORDS - 1);                           // and eax, 0xfff
					e.b({0x41, 0x8B, 0x14, 0x80});                              // mov edx, [r8 + rax*4]
					have_word = true;
				}
				if (f.fn == fnFloat)
				{
					// FLOAT: the integer goes into the register, int2float turns it into a float in place
					if (f.src == sNone) load_edx(R(sreg)); else if (f.src == sImm) { e.b({0xBA}); e.d(simm); }
					e.b({0x89, 0x93}); e.d(where(oD7));                         // mov [rbx + register], edx
					if (jit_float) emit_float(where(oD7));
					else
					{
						void (D::*fn)(tmsreg &) = &D::int2float;
						uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
						e.b({0x48, 0x89, 0xD9});                                // mov rcx, rbx
						e.b({0x48, 0x8D, 0x93}); e.d(where(oD7));               // lea rdx, [rbx + register]
						e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});      // mov rax, int2float / call rax
					}
					tail(slow);
					return true;
				}
				// the operand as a float in TEMP1 (TEMP2)
				if (have_word) long2fp(temp);
				else if (f.src == sImm)
				{
					// SHORT2FP
					const bool zero = uint16_t(op) == 0x8000;
					e.b({0xC7, 0x83}); e.d(temp); e.d(zero ? 0u : op << 20);
					e.b({0xC7, 0x83}); e.d(temp + 4); e.d(zero ? uint32_t(-128) : uint32_t(int32_t(int16_t(op)) >> 12));
				}
				if (f.fn == fnFix)
				{
					// FIX: the float in TEMP1 becomes an integer there (float2int), its mantissa word is the result
					if (f.src == sNone)
					{
						load_eax(R(sreg & 7)); store_eax(R(kTemp1));
						e.b({0x8B, 0x83}); e.d(R(sreg & 7) + 4); e.b({0x89, 0x83}); e.d(R(kTemp1) + 4);   // (the exponent word)
					}
					if (jit_float) emit_fix(R(kTemp1), flags);
					else
					{
						void (D::*fn)(tmsreg &, bool) = &D::float2int;
						uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
						e.b({0x48, 0x89, 0xD9});                                // mov rcx, rbx
						e.b({0x48, 0x8D, 0x93}); e.d(R(kTemp1));                // lea rdx, [rbx + TEMP1]
						e.b({0x41, 0xB8}); e.d(flags ? 1u : 0u);                // mov r8d, set the flags?
						e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});      // mov rax, float2int / call rax
					}
					load_eax(R(kTemp1)); store_eax(R(dreg));                    // the result
					tail(slow);
					return true;
				}
				if (f.fn == fnMpy && jit_float) { emit_mpyf(where(f.dst), where(f.a), where(f.b)); tail(slow); return true; }
				if (f.fn != fnMpy && jit_float) { emit_addf(where(f.dst), where(f.a), where(f.b), f.fn == fnSub); tail(slow); return true; }
				void (D::*fn)(tmsreg &, tmsreg &, tmsreg &) = f.fn == fnAdd ? &D::addf : f.fn == fnSub ? &D::subf : &D::mpyf;
				uint64_t fnaddr;
				static_assert(sizeof(fn) == sizeof(fnaddr), "member function pointers are plain addresses in this build");
				std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
				e.b({0x48, 0x89, 0xD9});                                        // mov rcx, rbx
				e.b({0x48, 0x8D, 0x93}); e.d(where(f.dst));                     // lea rdx, [rbx + destination]
				e.b({0x4C, 0x8D, 0x83}); e.d(where(f.a));                       // lea r8, [rbx + first operand]
				e.b({0x4C, 0x8D, 0x8B}); e.d(where(f.b));                       // lea r9, [rbx + second operand]
				e.b({0x48, 0xB8}); e.q(fnaddr);                                 // mov rax, the routine
				e.b({0xFF, 0xD0});                                              // call rax
				tail(slow);
				return true;
			}
		}
		// ---- parallel instructions. Both addresses are taken from the registers as they are; the change of the register of the
		// operand the handler takes second is made at once, that of the first ("deferred") after it.
		{
			const uint32_t kTemp1 = 32, kTemp2 = 33, kTemp3 = 34;
			const uint32_t d22 = R((op >> 22) & 7), s19 = R((op >> 19) & 7), r16 = R((op >> 16) & 7);
			auto call3 = [&](void (D::*fn)(tmsreg &, tmsreg &, tmsreg &), uint32_t dst, uint32_t a1, uint32_t a2) {
				uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
				e.b({0x48, 0x89, 0xD9});                                        // mov rcx, rbx
				e.b({0x48, 0x8D, 0x93}); e.d(dst);                              // lea rdx, [rbx + destination]
				e.b({0x4C, 0x8D, 0x83}); e.d(a1);                               // lea r8, [rbx + first operand]
				e.b({0x4C, 0x8D, 0x8B}); e.d(a2);                               // lea r9, [rbx + second operand]
				e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});              // mov rax, the routine / call rax
			};
			// MPYF3 || ADDF3 and MPYF3 || SUBF3: two memory operands (TEMP1, TEMP2), the product to R0 / R1 through TEMP3,
			// the sum to R2 / R3
			enum { pT1, pT2, pS19, pS16 };
			static const struct { void (D::*h)(uint32_t); int ma, mb, sa, sb; bool sub; } ptab[] = {
				{&D::mpyaddf_0, pT1, pT2, pS19, pS16, false}, {&D::mpyaddf_1, pT1, pS19, pT2, pS16, false}, {&D::mpyaddf_2, pS19, pS16, pT1, pT2, false}, {&D::mpyaddf_3, pT1, pS19, pS16, pT2, false},
				{&D::mpysubf_0, pT1, pT2, pS19, pS16, true}, {&D::mpysubf_1, pT1, pS19, pT2, pS16, true}, {&D::mpysubf_2, pS19, pS16, pT1, pT2, true}, {&D::mpysubf_3, pT1, pS19, pS16, pT2, true},
			};
			for (const auto &pm : ptab)
			{
				if (pm.h != h) continue;
				const Ind first = ind_of(op >> 8, 1), second = ind_of(op, 1);
				if (!first.ok || !second.ok) return false;
				std::vector<uint8_t *> slow;
				address(first, false);
				page_r8(slow);
				e.b({0x44, 0x8B, 0xD8});                                        // mov r11d, eax
				address(second, true);
				page_r10(slow, false);
				if (second.changes) { e.b({0x89, 0x8B}); e.d(R(second.areg)); }             // mov [rbx + ARm], ecx
				if (first.changes) { e.b({0x44, 0x89, 0x8B}); e.d(R(first.areg)); }         // mov [rbx + ARn], r9d
				e.b({0x25}); e.d(PAGE_WORDS - 1);                               // and eax, 0xfff
				e.b({0x41, 0x8B, 0x14, 0x82});                                  // mov edx, [r10 + rax*4]
				long2fp(R(kTemp2));
				e.b({0x41, 0x81, 0xE3}); e.d(PAGE_WORDS - 1);                   // and r11d, 0xfff
				e.b({0x43, 0x8B, 0x14, 0x98});                                  // mov edx, [r8 + r11*4]
				long2fp(R(kTemp1));
				auto at = [&](int k) { return k == pT1 ? R(kTemp1) : k == pT2 ? R(kTemp2) : k == pS19 ? s19 : r16; };
				if (jit_float) emit_mpyf(R(kTemp3), at(pm.ma), at(pm.mb));
				else call3(&D::mpyf, R(kTemp3), at(pm.ma), at(pm.mb));
				if (jit_float) emit_addf(R(((op >> 22) & 1) | 2), at(pm.sa), at(pm.sb), pm.sub);
				else call3(pm.sub ? &D::subf : &D::addf, R(((op >> 22) & 1) | 2), at(pm.sa), at(pm.sb));
				const uint32_t prod = R((op >> 23) & 1);
				load_eax(R(kTemp3)); store_eax(prod);                           // the product: both words
				e.b({0x8B, 0x83}); e.d(R(kTemp3) + 4); e.b({0x89, 0x83}); e.d(prod + 4);
				tail(slow);
				return true;
			}
			// <operation> || STF and <operation> || STI: a memory operand read, a register stored (its value from before the
			// operation) to a second place
			enum { xMpyf, xAddf, xSubf, xLdf, xFix, xLdi, xFloat };
			static const struct { void (D::*h)(uint32_t); int what; bool storef; } stab[] = {
				{&D::mpyf3stf, xMpyf, true}, {&D::addf3stf, xAddf, true}, {&D::subf3stf, xSubf, true}, {&D::ldfstf, xLdf, true}, {&D::floatstf, xFloat, true},
				{&D::fixsti, xFix, false}, {&D::ldisti, xLdi, false},
			};
			for (const auto &st : stab)
			{
				if (st.h != h) continue;
				const Ind rd = ind_of(op, 1), wr = ind_of(op >> 8, 1);
				if (!rd.ok || !wr.ok) return false;
				std::vector<uint8_t *> slow;
				// the word to store, kept in the frame ([rsp + 48]) across the routine calls
				if (st.storef)
				{
					e.b({0x8B, 0x8B}); e.d(r16 + 4); e.b({0xC1, 0xE1, 0x18});   // mov ecx, [exponent] / shl ecx, 24
					e.b({0x8B, 0x93}); e.d(r16); e.b({0xC1, 0xEA, 0x08});       // mov edx, [mantissa] / shr edx, 8
					e.b({0x0B, 0xCA});                                          // or ecx, edx
				}
				else { e.b({0x8B, 0x8B}); e.d(r16); }                           // mov ecx, [rbx + register]
				e.b({0x89, 0x4C, 0x24, 0x30});                                  // mov [rsp + 48], ecx
				address(rd, false);
				page_r8(slow);
				e.b({0x44, 0x8B, 0xD8});                                        // mov r11d, eax          (where the operand is read)
				address(wr, true);
				// the store's page: a host pointer, or 0 for the board's registers (the polygon FIFO) and the pages blocks were
				// made from - those are written through WMEM at the end, with what the bus may look at put in place first
				e.b({0x89, 0x44, 0x24, 0x34});                                  // mov [rsp + 52], eax    (the address)
				e.b({0x8B, 0xD0, 0xC1, 0xEA, uint8_t(PAGE_SHIFT)});             // mov edx, eax / shr edx, 12
				e.b({0x49, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(m_jit_wpage.data())));   // mov r10, the write pages
				e.b({0x4D, 0x8B, 0x14, 0xD2});                                  // mov r10, [r10 + rdx*8]
				if (wr.changes) { e.b({0x89, 0x8B}); e.d(R(wr.areg)); }         // mov [rbx + ARm], ecx
				if (rd.changes) { e.b({0x44, 0x89, 0x8B}); e.d(R(rd.areg)); }   // mov [rbx + ARn], r9d
				e.b({0x25}); e.d(PAGE_WORDS - 1);                               // and eax, 0xfff
				e.b({0x49, 0x8D, 0x04, 0x82});                                  // lea rax, [r10 + rax*4]
				e.b({0x4D, 0x85, 0xD2, 0x49, 0x0F, 0x44, 0xC2});                // test r10, r10 / cmovz rax, r10
				e.b({0x48, 0x89, 0x44, 0x24, 0x38});                            // mov [rsp + 56], rax    (where the register is stored, or 0)
				e.b({0x41, 0x81, 0xE3}); e.d(PAGE_WORDS - 1);                   // and r11d, 0xfff
				e.b({0x43, 0x8B, 0x14, 0x98});                                  // mov edx, [r8 + r11*4]
				switch (st.what)
				{
				case xLdi: e.b({0x89, 0x93}); e.d(d22); break;                  // mov [rbx + register], edx
				case xLdf: long2fp(d22); break;
				case xFix:
				{
					long2fp(d22);
					if (jit_float) { emit_fix(d22, true); break; }
					void (D::*fn)(tmsreg &, bool) = &D::float2int;
					uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
					e.b({0x48, 0x89, 0xD9}); e.b({0x48, 0x8D, 0x93}); e.d(d22); // mov rcx, rbx / lea rdx, [rbx + register]
					e.b({0x41, 0xB8}); e.d(1u);                                 // mov r8d, 1
					e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});          // mov rax, float2int / call rax
					break;
				}
				case xFloat:
				{
					e.b({0x89, 0x93}); e.d(d22);                                // mov [rbx + register], edx
					if (jit_float) { emit_float(d22); break; }
					void (D::*fn)(tmsreg &) = &D::int2float;
					uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
					e.b({0x48, 0x89, 0xD9}); e.b({0x48, 0x8D, 0x93}); e.d(d22); // mov rcx, rbx / lea rdx, [rbx + register]
					e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});          // mov rax, int2float / call rax
					break;
				}
				case xMpyf: long2fp(R(kTemp1)); if (jit_float) emit_mpyf(d22, s19, R(kTemp1)); else call3(&D::mpyf, d22, s19, R(kTemp1)); break;
				case xAddf: long2fp(R(kTemp1)); if (jit_float) emit_addf(d22, s19, R(kTemp1), false); else call3(&D::addf, d22, s19, R(kTemp1)); break;
				case xSubf: long2fp(R(kTemp1)); if (jit_float) emit_addf(d22, R(kTemp1), s19, true); else call3(&D::subf, d22, R(kTemp1), s19); break;
				}
				e.b({0x48, 0x8B, 0x44, 0x24, 0x38});                            // mov rax, [rsp + 56]
				e.b({0x8B, 0x4C, 0x24, 0x30});                                  // mov ecx, [rsp + 48]
				e.b({0x48, 0x85, 0xC0, 0x74, 0x04});                            // test rax, rax / jz bus
				e.b({0x89, 0x08});                                              // mov [rax], ecx
				e.b({0xEB, uint8_t(nat_slots ? 48 : 61)});                      // jmp done
				// bus: what the handler's way gives the bus (the cycle count, the program counter), the write, the count back
				e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(nat_pending)});    // sub dword [rbx + icount], pending          7
				e.b({0xC7, 0x83}); e.d(pc_off); e.d(nat_next);                  // mov dword [rbx + pc], next                10
				{
					void (D::*fn)(uint32_t, uint32_t) = &D::jit_wmem;
					uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
					e.b({0x48, 0x89, 0xD9});                                    // mov rcx, rbx                              3
					e.b({0x8B, 0x54, 0x24, 0x34});                              // mov edx, [rsp + 52]                       4
					e.b({0x44, 0x8B, 0x44, 0x24, 0x30});                        // mov r8d, [rsp + 48]                       5
					e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});          // mov rax, jit_wmem / call rax              12
				}
				if (!nat_slots)
				{
					e.b({0x83, 0xBB}); e.d(ic_off); e.b({0x00});                // cmp dword [rbx + icount], 0                7
					e.b({0x0F, 0x8E}); exits.push_back(e.p); e.d(0);            // jle out     (the time slice was ended)     6
				}
				e.b({0x83, 0x83}); e.d(ic_off); e.b({uint8_t(nat_pending)});    // add dword [rbx + icount], pending          7
				tail(slow);
				return true;
			}
		}
		if (h == &D::nop_reg) return true;
		if (h == &D::ldiu_imm) { e.b({0xC7, 0x83}); e.d(R(dreg)); e.d(simm); return true; }
		if (h == &D::ldi_imm)
		{
			e.b({0xC7, 0x83}); e.d(R(dreg)); e.d(simm);                     // mov dword [rbx + dreg], value
			if (flags)
			{
				const uint8_t nz = uint8_t(((simm >> 28) & 8) | ((simm == 0) << 2));
				e.b({0x83, 0xA3}); e.d(st_off); e.b({0xE1});                // and dword [rbx + ST], ~(N|Z|V|UF)
				if (nz) { e.b({0x83, 0x8B}); e.d(st_off); e.b({nz}); }      // or dword [rbx + ST], nz
			}
			return true;
		}
		// LDIcond with a register or a constant: the load happens when the condition holds; no flags
		if ((op >> 24) >= 0x50 && (op >> 24) < 0x60 && (((op >> 21) & 3) == 0 || ((op >> 21) & 3) == 3))
		{
			const bool imm = ((op >> 21) & 3) == 3;
			e.b({0x0F, 0xB6, 0x83}); e.d(st_off);       // movzx eax, byte [rbx + ST]
			e.b({0x83, 0xE0, 0x7F});                    // and eax, 0x7f
			e.b({0x48, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(jit_conditions())));   // mov rdx, table
			e.b({0x8B, 0x04, 0x82});                    // mov eax, [rdx + rax*4]
			e.b({0xA9}); e.d(1u << ((op >> 23) & 31));  // test eax, 1 << condition
			e.b({0x74, uint8_t(imm ? 10 : 12)});        // jz over
			if (imm) { e.b({0xC7, 0x83}); e.d(R(dreg)); e.d(simm); }
			else { load_edx(R(sreg)); e.b({0x89, 0x93}); e.d(R(dreg)); }
			return true;
		}
		// LDFcond between registers: both words of the register when the condition holds; no flags
		if ((op >> 24) >= 0x40 && (op >> 24) < 0x50 && ((op >> 21) & 3) == 0)
		{
			const uint32_t from = R(sreg & 7), to = R(dreg & 7);
			e.b({0x0F, 0xB6, 0x83}); e.d(st_off);       // movzx eax, byte [rbx + ST]
			e.b({0x83, 0xE0, 0x7F});                    // and eax, 0x7f
			e.b({0x48, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(jit_conditions())));   // mov rdx, table
			e.b({0x8B, 0x04, 0x82});                    // mov eax, [rdx + rax*4]
			e.b({0xA9}); e.d(1u << ((op >> 23) & 31));  // test eax, 1 << condition
			e.b({0x74, 24});                            // jz over
			load_edx(from); e.b({0x89, 0x93}); e.d(to);
			load_edx(from + 4); e.b({0x89, 0x93}); e.d(to + 4);
			return true;
		}
		// ASH and LSH by a register's value: the handler's macro as a routine of its own (jit_ash / jit_lsh), called with the
		// destination, the value and the count
		if (h == &D::ash_reg || h == &D::lsh_reg || h == &D::ash3_regreg || h == &D::lsh3_regreg)
		{
			const bool three = h == &D::ash3_regreg || h == &D::lsh3_regreg;
			void (D::*fn)(uint32_t, uint32_t, uint32_t) = (h == &D::ash_reg || h == &D::ash3_regreg) ? &D::jit_ash : &D::jit_lsh;
			uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
			e.b({0x48, 0x89, 0xD9});                                // mov rcx, rbx
			e.b({0xBA}); e.d(dreg);                                 // mov edx, destination
			e.b({0x44, 0x8B, 0x83}); e.d(R(three ? s1reg : dreg));  // mov r8d, [rbx + value]
			e.b({0x44, 0x8B, 0x8B}); e.d(R(sreg));                  // mov r9d, [rbx + count]
			e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});      // mov rax, the routine / call rax
			return true;
		}
		// NOP with an indirect operand: the register's change; the dummy read only matters outside plain memory
		if (h == &D::nop_ind)
		{
			const Ind i = ind_of(op >> 8, op & 0xff);
			if (!i.ok) return false;
			std::vector<uint8_t *> slow;
			address(i, false);
			page_r8(slow);
			if (i.changes) { e.b({0x44, 0x89, 0x8B}); e.d(R(i.areg)); }   // mov [rbx + ARn], r9d
			tail(slow);
			return true;
		}
		if (h == &D::lsh_imm || h == &D::ash_imm)
		{
			const bool arith = h == &D::ash_imm;
			const int32_t count = int32_t(op << 25) >> 25;   // 7 bits, signed
			load_eax(R(dreg));
			if (flags) e.b({0x44, 0x8B, 0xC0});                             // mov r8d, eax
			if (count < -31 && arith) e.b({0xC1, 0xF8, 0x1F});              // sar eax, 31
			else if (count < -31 || count > 31) e.b({0x33, 0xC0});          // xor eax, eax
			else if (count < 0) e.b({0xC1, uint8_t(arith ? 0xF8 : 0xE8), uint8_t(-count)});   // sar / shr eax, -count
			else if (count > 0) e.b({0xC1, 0xE0, uint8_t(count)});          // shl eax, count
			store_eax(R(dreg));
			if (flags)
			{
				flags_begin(0x1F);
				if (count < 0 && count >= -32)
				{
					if (-count - 1 > 0) e.b({0x41, 0xC1, 0xE8, uint8_t(-count - 1)});   // shr r8d, -count - 1
					e.b({0x41, 0x83, 0xE0, 0x01, 0x41, 0x0B, 0xC8});                    // and r8d, 1 / or ecx, r8d
				}
				else if (count < -32 && arith) e.b({0x41, 0xC1, 0xE8, 0x1F, 0x41, 0x0B, 0xC8});   // shr r8d, 31 / or ecx, r8d   (the sign)
				else if (count > 0 && count <= 32)
				{
					if (count - 1 > 0) e.b({0x41, 0xC1, 0xE0, uint8_t(count - 1)});     // shl r8d, count - 1
					e.b({0x41, 0xC1, 0xE8, 0x1F, 0x41, 0x0B, 0xC8});                    // shr r8d, 31 / or ecx, r8d
				}
				flags_nz_end();
			}
			return true;
		}
		int what = -1, form = 0;
		for (const auto &t : table) if (t.h == h) { what = t.what; form = t.form; break; }
		if (what < 0) return false;

		// the memory operand's address. Indirect: *+ARn(d), *-ARn(d), *++ARn(d), *--ARn(d), *ARn++(d), *ARn--(d) with a constant,
		// IR0 or IR1 as d, and *ARn; the circular and bit-reversed forms stay with the handlers.
		// PUSH, PUSHF, POP, POPF are *++SP(1) and *SP--(1).
		uint32_t mode = (op >> 11) & 31, areg = 8 + ((op >> 8) & 7), disp = op & 0xff;
		if (h == &D::push || h == &D::pushf) { mode = 2; areg = 20; disp = 1; }
		if (h == &D::pop || h == &D::popf) { mode = 5; areg = 20; disp = 1; }
		const uint32_t how = mode & 7, by = mode >> 3;
		const uint32_t freg = (op >> 16) & 7;   // the floating point instructions' register
		const bool changes_ar = form == fInd && mode != 0x18 && how >= 2;
		if (form == fInd && mode != 0x18 && (by > 2 || how > 5)) return false;
		if (what == kStore && changes_ar && dreg == areg) return false;   // (which value is stored is the compiler's choice there)
		std::vector<uint8_t *> slow;
		if (what == kAdd || what == kSub || what == kMul)
		{
			e.b({0xF6, 0x83}); e.d(st_off); e.b({0x80});                    // test byte [rbx + ST], OVM
			e.b({0x0F, 0x85}); slow.push_back(e.p); e.d(0);                 // jnz slow
		}
		if (form == fDir || form == fInd)
		{
			if (form == fDir)
			{
				e.b({0x0F, 0xB6, 0x83}); e.d(R(16));                        // movzx eax, byte [rbx + DP]
				e.b({0xC1, 0xE0, 0x10});                                    // shl eax, 16
				e.b({0x0D}); e.d(uimm);                                     // or eax, the address' low word
			}
			else
			{
				load_eax(R(areg));
				if (mode != 0x18 && how <= 3)
				{
					if (by == 0) { e.b({uint8_t((how & 1) ? 0x2D : 0x05)}); e.d(disp); }             // add / sub eax, d
					else { e.b({uint8_t((how & 1) ? 0x2B : 0x03), 0x83}); e.d(R(by == 1 ? 17 : 18)); }   // add / sub eax, [rbx + IRn]
					if (how >= 2) e.b({0x44, 0x8B, 0xC8});                  // mov r9d, eax      (the register's new value)
				}
				e.b({0x25}); e.d(0xffffff);                                 // and eax, 0xffffff
			}
			// the page's host pointer; none: the handler
			// (stores go through the blocks' own table: a page with code in it has no pointer there, so the handler writes
			// and the write is noticed, see WMEM)
			const uintptr_t pages = (what == kStore || what == kStoreF) ? reinterpret_cast<uintptr_t>(m_jit_wpage.data()) : reinterpret_cast<uintptr_t>(&m_bus->rpage[0]);
			e.b({0x8B, 0xD0, 0xC1, 0xEA, uint8_t(PAGE_SHIFT)});             // mov edx, eax / shr edx, 12
			e.b({0x49, 0xBA}); e.q(uint64_t(pages));                        // mov r10, the page table
			e.b({0x4D, 0x8B, 0x04, 0xD2});                                  // mov r8, [r10 + rdx*8]
			e.b({0x4D, 0x85, 0xC0});                                        // test r8, r8
			e.b({0x0F, 0x84}); slow.push_back(e.p); e.d(0);                 // jz slow
			if (changes_ar)
			{
				if (how <= 3) { e.b({0x44, 0x89, 0x8B}); e.d(R(areg)); }    // mov [rbx + ARn], r9d
				else if (by == 0) { e.b({0x81, uint8_t(how == 4 ? 0x83 : 0xAB)}); e.d(R(areg)); e.d(disp); }   // add / sub dword [rbx + ARn], d
				else
				{
					load_edx(R(by == 1 ? 17 : 18));
					e.b({uint8_t(how == 4 ? 0x01 : 0x29), 0x93}); e.d(R(areg));                               // add / sub [rbx + ARn], edx
				}
			}
			e.b({0x25}); e.d(PAGE_WORDS - 1);                               // and eax, 0xfff
			if (what == kStore)
			{
				load_edx(R(dreg));
				e.b({0x41, 0x89, 0x14, 0x80});                              // mov [r8 + rax*4], edx
			}
			else if (what == kStoreF)
			{
				// FP2LONG: the exponent's low byte on top of the mantissa's upper 24 bits
				e.b({0x8B, 0x93}); e.d(R(freg) + 4); e.b({0xC1, 0xE2, 0x18});   // mov edx, [exponent] / shl edx, 24
				e.b({0x8B, 0x8B}); e.d(R(freg)); e.b({0xC1, 0xE9, 0x08});       // mov ecx, [mantissa] / shr ecx, 8
				e.b({0x0B, 0xD1});                                              // or edx, ecx
				e.b({0x41, 0x89, 0x14, 0x80});                                  // mov [r8 + rax*4], edx
			}
			else e.b({0x41, 0x8B, 0x14, 0x80});                             // mov edx, [r8 + rax*4]
		}
		else if (form == fImm) { e.b({0xBA}); e.d(what >= kAdd ? simm : uimm); }   // mov edx, constant
		else load_edx(R(sreg));

		const uint32_t first = R(form == fRegReg ? s1reg : dreg);   // the other operand
		switch (what)
		{
		case kLoadU: e.b({0x89, 0x93}); e.d(R(dreg)); break;                // mov [rbx + dreg], edx
		case kLoad: e.b({0x8B, 0xC2}); break;                               // mov eax, edx
		case kNot: e.b({0x8B, 0xC2, 0xF7, 0xD0}); break;                    // mov eax, edx / not eax
		case kAnd: case kTstb: load_eax(first); e.b({0x23, 0xC2}); break;   // and eax, edx
		case kOr: load_eax(first); e.b({0x0B, 0xC2}); break;                // or eax, edx
		case kXor: load_eax(first); e.b({0x33, 0xC2}); break;               // xor eax, edx
		case kAndn: load_eax(first); e.b({0xF7, 0xD2, 0x23, 0xC2}); break;  // not edx / and eax, edx
		case kAdd: load_eax(first); e.b({0x03, 0xC2}); break;               // add eax, edx
		case kSub: case kCmp: load_eax(first); e.b({0x2B, 0xC2}); break;    // sub eax, edx
		case kMul:
			// MPYI: the 24-bit operands' 64-bit product; the register gets its low word, V and LV when it does not fit
			load_eax(first);
			e.b({0xC1, 0xE0, 0x08, 0xC1, 0xF8, 0x08, 0x48, 0x63, 0xC0});    // shl eax, 8 / sar eax, 8 / movsxd rax, eax
			e.b({0xC1, 0xE2, 0x08, 0xC1, 0xFA, 0x08, 0x48, 0x63, 0xD2});    // shl edx, 8 / sar edx, 8 / movsxd rdx, edx
			e.b({0x48, 0x0F, 0xAF, 0xC2});                                  // imul rax, rdx
			store_eax(R(dreg));
			if (flags)
			{
				e.b({0x48, 0x63, 0xC8, 0x48, 0x3B, 0xC8, 0x41, 0x0F, 0x95, 0xC1});   // movsxd rcx, eax / cmp rcx, rax / setne r9b
				flags_begin(0x1E);
				e.b({0x45, 0x0F, 0xB6, 0xC9, 0x45, 0x6B, 0xC9, 0x22, 0x41, 0x0B, 0xC9});   // movzx r9d, r9b / imul r9d, r9d, V|LV / or ecx, r9d
				flags_nz_end();
			}
			break;
		case kLoadF:
			// LONG2FP (from memory) or a register copy, then N from the mantissa's sign and Z from the exponent -128
			if (form == fReg) { load_eax(R(sreg & 7)); e.b({0x8B, 0x93}); e.d(R(sreg & 7) + 4); }   // mov eax, [mantissa] / mov edx, [exponent]
			else e.b({0x8B, 0xC2, 0xC1, 0xE0, 0x08, 0xC1, 0xFA, 0x18});     // mov eax, edx / shl eax, 8 / sar edx, 24
			store_eax(R(freg));
			e.b({0x89, 0x93}); e.d(R(freg) + 4);                            // mov [exponent], edx
			flags_begin(0x1E);
			e.b({0x44, 0x8B, 0xC0, 0x41, 0xC1, 0xE8, 0x1C, 0x41, 0x83, 0xE0, 0x08, 0x41, 0x0B, 0xC8});   // mov r8d, eax / shr r8d, 28 / and r8d, 8 / or ecx, r8d
			e.b({0x83, 0xFA, 0x80, 0x41, 0x0F, 0x94, 0xC0, 0x45, 0x0F, 0xB6, 0xC0});                     // cmp edx, -128 / sete r8b / movzx r8d, r8b
			e.b({0x41, 0xC1, 0xE0, 0x02, 0x41, 0x0B, 0xC8});                                             // shl r8d, 2 / or ecx, r8d
			e.b({0x89, 0x8B}); e.d(st_off);                                                              // mov [rbx + ST], ecx
			break;
		}
		if (what <= kTstb)
		{
			if (what != kTstb) store_eax(R(dreg));
			if (flags || what == kTstb) { flags_begin(0x1E); flags_nz_end(); }
		}
		else if (what <= kCmp)
		{
			const bool f = flags || what == kCmp;
			if (f) e.b({0x41, 0x0F, 0x92, 0xC0, 0x41, 0x0F, 0x90, 0xC1});   // setc r8b / seto r9b   (carry or borrow; signed overflow)
			if (what != kCmp) store_eax(R(dreg));
			if (f)
			{
				flags_begin(0x1F);
				e.b({0x45, 0x0F, 0xB6, 0xC0, 0x41, 0x0B, 0xC8});            // movzx r8d, r8b / or ecx, r8d              (C)
				e.b({0x45, 0x0F, 0xB6, 0xC9, 0x45, 0x6B, 0xC9, 0x22, 0x41, 0x0B, 0xC9});   // movzx r9d, r9b / imul r9d, r9d, V|LV / or ecx, r9d
				flags_nz_end();
			}
		}
		tail(slow);
		return true;
	};
	// Instructions that end a block (the program counter holds the next address and the cycle count is up to date when they
	// run): branch, call, return, decrement-and-branch, repeat block. A taken one costs three cycles more.
	auto flow_native = [&](uint32_t op, void (tms320c3x_device::*h)(uint32_t), uint64_t target, uint32_t next) -> bool {
		using D = tms320c3x_device;
		const uint32_t rel = uint32_t(int32_t(int16_t(op)));
		auto taken = [&]() { e.b({0x83, 0xAB}); e.d(ic_off); e.b({0x03}); };            // sub dword [rbx + icount], 3
		auto condition_to_eax = [&](uint32_t cond) {
			e.b({0x0F, 0xB6, 0x83}); e.d(st_off);       // movzx eax, byte [rbx + ST]
			e.b({0x83, 0xE0, 0x7F});                    // and eax, 0x7f
			e.b({0x48, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(jit_conditions())));   // mov rdx, table
			e.b({0x8B, 0x04, 0x82});                    // mov eax, [rdx + rax*4]
			e.b({0x25}); e.d(1u << cond);               // and eax, 1 << condition
		};
		if (h == &D::br_imm) { e.b({0xC7, 0x83}); e.d(pc_off); e.d(op & 0xffffff); taken(); return true; }
		if (h == &D::rptb_imm)
		{
			e.b({0xC7, 0x83}); e.d(R(25)); e.d(next);               // mov dword [rbx + RS], next
			e.b({0xC7, 0x83}); e.d(R(26)); e.d(op & 0xffffff);      // mov dword [rbx + RE], the block's end
			e.b({0x81, 0x8B}); e.d(st_off); e.d(0x100);             // or dword [rbx + ST], RM
			taken();
			return true;
		}
		if (h == &D::call_imm)
		{
			e.b({0x8B, 0x83}); e.d(R(20));                          // mov eax, [rbx + SP]
			e.b({0x83, 0xC0, 0x01, 0x44, 0x8B, 0xC8});              // add eax, 1 / mov r9d, eax
			e.b({0x25}); e.d(0xffffff);                             // and eax, 0xffffff
			e.b({0x8B, 0xD0, 0xC1, 0xEA, uint8_t(PAGE_SHIFT)});     // mov edx, eax / shr edx, 12
			e.b({0x49, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(m_jit_wpage.data())));   // mov r10, the page table (stores)
			e.b({0x4D, 0x8B, 0x04, 0xD2, 0x4D, 0x85, 0xC0});        // mov r8, [r10 + rdx*8] / test r8, r8
			e.b({0x0F, 0x84}); uint8_t *slow = e.p; e.d(0);         // jz slow
			e.b({0x44, 0x89, 0x8B}); e.d(R(20));                    // mov [rbx + SP], r9d
			e.b({0x25}); e.d(PAGE_WORDS - 1);                       // and eax, 0xfff
			e.b({0x41, 0xC7, 0x04, 0x80}); e.d(next);               // mov dword [r8 + rax*4], the return address
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(op & 0xffffff);     // mov dword [rbx + pc], the routine
			taken();
			e.b({0xEB, 20});                                        // jmp over the call
			{ const int32_t r = int32_t(e.p - (slow + 4)); std::memcpy(slow, &r, 4); }
			call_handler(op, target);
			return true;
		}
		if (h == &D::retsc_reg)
		{
			condition_to_eax((op >> 16) & 31);
			e.b({0x0F, 0x84}); uint8_t *skip = e.p; e.d(0);         // jz done
			e.b({0x8B, 0x83}); e.d(R(20));                          // mov eax, [rbx + SP]
			e.b({0x44, 0x8B, 0xC8, 0x41, 0x83, 0xE9, 0x01});        // mov r9d, eax / sub r9d, 1
			e.b({0x25}); e.d(0xffffff);                             // and eax, 0xffffff
			e.b({0x8B, 0xD0, 0xC1, 0xEA, uint8_t(PAGE_SHIFT)});     // mov edx, eax / shr edx, 12
			e.b({0x49, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(&m_bus->rpage[0])));   // mov r10, the page table
			e.b({0x4D, 0x8B, 0x04, 0xD2, 0x4D, 0x85, 0xC0});        // mov r8, [r10 + rdx*8] / test r8, r8
			e.b({0x0F, 0x84}); uint8_t *slow = e.p; e.d(0);         // jz slow
			e.b({0x44, 0x89, 0x8B}); e.d(R(20));                    // mov [rbx + SP], r9d
			e.b({0x25}); e.d(PAGE_WORDS - 1);                       // and eax, 0xfff
			e.b({0x41, 0x8B, 0x04, 0x80});                          // mov eax, [r8 + rax*4]
			e.b({0x89, 0x83}); e.d(pc_off);                         // mov [rbx + pc], eax
			taken();
			e.b({0xEB, 20});                                        // jmp over the call
			{ const int32_t r = int32_t(e.p - (slow + 4)); std::memcpy(slow, &r, 4); }
			call_handler(op, target);
			{ const int32_t r = int32_t(e.p - (skip + 4)); std::memcpy(skip, &r, 4); }
			return true;
		}
		if (h == &D::dbc_imm)
		{
			const uint32_t ar = R(8 + ((op >> 22) & 7));
			e.b({0x8B, 0x83}); e.d(ar);                             // mov eax, [rbx + ARn]
			e.b({0x8D, 0x50, 0xFF, 0x81, 0xE2}); e.d(0xffffff);     // lea edx, [rax - 1] / and edx, 0xffffff
			e.b({0x25}); e.d(0xff000000); e.b({0x0B, 0xC2});        // and eax, 0xff000000 / or eax, edx
			e.b({0x89, 0x83}); e.d(ar);                             // mov [rbx + ARn], eax
			e.b({0xF7, 0xC2}); e.d(0x800000);                       // test edx, 0x800000
			e.b({0x75, uint8_t(23 + 5 + 2 + 17)});                  // jnz done    (the counter ran out)
			condition_to_eax((op >> 16) & 31);                      // (23 + 5 bytes)
			e.b({0x74, 17});                                        // jz done
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(next + rel);        // mov dword [rbx + pc], target
			taken();
			return true;
		}
		return false;
	};
	int pending = 0;       // cycles of instructions that cannot see the cycle count, not yet subtracted
	bool chain = true;     // the block's end goes straight to the next block
	bool pc_stored = false;
	for (int k = 0; k < n; k++)
	{
		const uint32_t op = blk.words[k], next = pc + uint32_t(k) + 1;
		const int cls = jit_class(op);
		void (tms320c3x_device::*handler)(uint32_t) = s_tms320c3x_ops[op >> 21];
		static_assert(sizeof(handler) == sizeof(uint64_t), "member function pointers are plain addresses in this build");
		uint64_t target;
		std::memcpy(&target, &handler, sizeof(target));
		pending++;
		if (k == delay)
		{
			const bool by_reg = handler == &tms320c3x_device::brcd_reg || handler == &tms320c3x_device::dbcd_reg;
			const bool counts = handler == &tms320c3x_device::dbcd_imm || handler == &tms320c3x_device::dbcd_reg;
			if (counts)
			{
				// the counter (the low 24 bits of ARn) is decremented now; the branch goes when the condition holds and the
				// counter has not run out
				const uint32_t ar = R(8 + ((op >> 22) & 7));
				e.b({0x8B, 0x83}); e.d(ar);                             // mov eax, [rbx + ARn]
				e.b({0x8D, 0x50, 0xFF, 0x81, 0xE2}); e.d(0xffffff);     // lea edx, [rax - 1] / and edx, 0xffffff
				e.b({0x25}); e.d(0xff000000); e.b({0x0B, 0xC2});        // and eax, 0xff000000 / or eax, edx
				e.b({0x89, 0x83}); e.d(ar);                             // mov [rbx + ARn], eax
				e.b({0xF7, 0xC2}); e.d(0x800000);                       // test edx, 0x800000
				e.b({0x41, 0x0F, 0x94, 0xC0});                          // setz r8b
			}
			if (handler != &tms320c3x_device::brd_imm)
			{
				e.b({0x0F, 0xB6, 0x83}); e.d(st_off);       // movzx eax, byte [rbx + ST]
				e.b({0x83, 0xE0, 0x7F});                    // and eax, 0x7f
				e.b({0x48, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(jit_conditions())));   // mov rdx, table
				e.b({0x8B, 0x04, 0x82});                    // mov eax, [rdx + rax*4]
				e.b({0xA9}); e.d(1u << ((op >> 16) & 31));  // test eax, 1 << condition
				e.b({0x0F, 0x95, 0xC0});                    // setnz al
				if (counts) e.b({0x41, 0x22, 0xC0});        // and al, r8b
				e.b({0x88, 0x44, 0x24, 0x20});              // mov [rsp + 32], al
			}
			if (by_reg)
			{
				// the target is the register's value now (the three may change the register)
				e.b({0x8B, 0x83}); e.d(R(op & 31));         // mov eax, [rbx + register]
				e.b({0x89, 0x44, 0x24, 0x24});              // mov [rsp + 36], eax
			}
			if (delay_special) { e.b({0xC6, 0x83}); e.d(dl_off); e.b({0x01}); }   // mov byte [rbx + m_delayed], 1
			pc_stored = false;
			continue;
		}
		// a memory instruction written out here keeps its books itself, and only on the way that reaches the bus
		nat_pending = pending; nat_next = next; nat_mem = cls == kMemory; nat_slots = delay >= 0 && k > delay;
		if (cls == kMemory && jit_native && native(op, handler, target)) { pc_stored = false; continue; }
		pc_stored = cls != kPure;
		if (cls != kPure)
		{
			e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(pending)});   // sub dword [rbx + icount], pending
			pending = 0;
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(next);                 // mov dword [rbx + pc], next
		}
		if (handler == &tms320c3x_device::brc_imm)
		{
			// the conditional branch: the condition table's word for the flags, the condition's bit in it; taken costs 3 cycles more
			const uint32_t cond = (op >> 16) & 31;
			e.b({0x0F, 0xB6, 0x83}); e.d(st_off);       // movzx eax, byte [rbx + ST]
			e.b({0x83, 0xE0, 0x7F});                    // and eax, 0x7f
			e.b({0x48, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(jit_conditions())));   // mov rdx, table
			e.b({0x8B, 0x04, 0x82});                    // mov eax, [rdx + rax*4]
			e.b({0xA9}); e.d(1u << cond);               // test eax, 1 << condition
			e.b({0x74, 17});                            // jz over
			e.b({0xC7, 0x83}); e.d(pc_off); e.d(next + uint32_t(int32_t(int16_t(op))));   // mov dword [rbx + pc], target
			e.b({0x83, 0xAB}); e.d(ic_off); e.b({0x03});                                  // sub dword [rbx + icount], 3
		}
		else if (jit_native && cls == kFlow && flow_native(op, handler, target, next)) {}
		else if (!jit_native || cls != kPure || !native(op, handler, target))
		{
			call_handler(op, target); blk.calls++;
			if (cls == kFlow) chain = false;   // (IDLE, the power modes, a trap: the run loop looks at what they left)
		}
		if (cls == kPure || k + 1 == n || delay >= 0 && k > delay) continue;   // (nothing interrupts a delayed branch's three)
		if (cls == kSpecial)
		{
			e.b({0x81, 0xBB}); e.d(pc_off); e.d(next);         // cmp dword [rbx + pc], next
			e.b({0x0F, 0x85}); exits.push_back(e.p); e.d(0);   // jne out     (an interrupt was taken)
			if (!jit_keeps_repeat(op))
			{
				e.b({0xF6, 0x83}); e.d(st_off + 1); e.b({0x01});   // test byte [rbx + ST + 1], 1      (RM is bit 8)
				e.b({0x0F, 0x85}); exits.push_back(e.p); e.d(0);   // jnz out     (repeat mode: the run loop's test decides)
			}
		}
		e.b({0x83, 0xBB}); e.d(ic_off); e.b({0x00});           // cmp dword [rbx + icount], 0
		e.b({0x0F, 0x8E}); exits.push_back(e.p); e.d(0);       // jle out     (the time slice was ended)
	}
	if (pending) { e.b({0x83, 0xAB}); e.d(ic_off); e.b({uint8_t(pending)}); }       // sub dword [rbx + icount], pending
	if (delay >= 0)
	{
		const uint32_t op = blk.words[delay], after = pc + uint32_t(n);
		const auto h = s_tms320c3x_ops[op >> 21];
		const bool by_reg = h == &tms320c3x_device::brcd_reg || h == &tms320c3x_device::dbcd_reg;
		if (h == &tms320c3x_device::brd_imm) { e.b({0xC7, 0x83}); e.d(pc_off); e.d(op & 0xffffff); }
		else
		{
			e.b({0xB8}); e.d(after);                                    // mov eax, the address after the three
			if (by_reg) e.b({0x8B, 0x54, 0x24, 0x24});                  // mov edx, [rsp + 36]     (the register as it was)
			else { e.b({0xBA}); e.d(after - 1 + uint32_t(int32_t(int16_t(op)))); }   // mov edx, the branch's target (counted from its third word on)
			e.b({0x80, 0x7C, 0x24, 0x20, 0x00});                        // cmp byte [rsp + 32], 0
			e.b({0x0F, 0x45, 0xC2});                                    // cmovne eax, edx
			e.b({0x89, 0x83}); e.d(pc_off);                             // mov [rbx + pc], eax
		}
		if (delay_special)
		{
			// the end of execute_delayed: an interrupt that came up during the three is taken now
			void (tms320c3x_device::*fn)() = &tms320c3x_device::jit_delay_end;
			uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
			e.b({0x48, 0x89, 0xD9});                                    // mov rcx, rbx
			e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});          // mov rax, jit_delay_end / call rax
		}
	}
	else if (!pc_stored) { e.b({0xC7, 0x83}); e.d(pc_off); e.d(pc + uint32_t(n)); }  // mov dword [rbx + pc], the block's end
	if (chain)
	{
		// straight to the block at the new program counter, through the table of entries (which holds the way out below
		// for an address that has no block the run loop has compared, or a hook)
		// In repeat mode first what the run loop does between two instructions: after the repeat block's last instruction
		// the counter is decremented and the block begins again, or the mode ends. (Only with time left in the slice: the
		// run loop takes the interrupts of the next slice before it looks at the repeat block.)
		auto jcc = [&](std::initializer_list<uint8_t> op) { e.b(op); uint8_t *at = e.p; e.d(0); return at; };
		auto land = [&](uint8_t *at) { const int32_t rel = int32_t(e.p - (at + 4)); std::memcpy(at, &rel, 4); };
		e.b({0xF6, 0x83}); e.d(st_off + 1); e.b({0x01});            // test byte [rbx + ST + 1], 1
		uint8_t *const go1 = jcc({0x0F, 0x84});                     // jz go
		e.b({0x83, 0xBB}); e.d(ic_off); e.b({0x00});                // cmp dword [rbx + icount], 0
		e.b({0x0F, 0x8E}); exits.push_back(e.p); e.d(0);            // jle out
		e.b({0x8B, 0x83}); e.d(pc_off);                             // mov eax, [rbx + pc]
		e.b({0x8B, 0x93}); e.d(R(kRegRE));                          // mov edx, [rbx + RE]
		e.b({0x83, 0xC2, 0x01, 0x3B, 0xC2});                        // add edx, 1 / cmp eax, edx
		uint8_t *const go2 = jcc({0x0F, 0x85});                     // jne go
		e.b({0x83, 0xAB}); e.d(R(27)); e.b({0x01});                 // sub dword [rbx + RC], 1
		uint8_t *const done = jcc({0x0F, 0x88});                    // js done
		e.b({0x8B, 0x83}); e.d(R(25));                              // mov eax, [rbx + RS]
		e.b({0x89, 0x83}); e.d(pc_off);                             // mov [rbx + pc], eax
		uint8_t *const go3 = jcc({0xE9});                           // jmp go
		land(done);
		{
			void (tms320c3x_device::*fn)() = &tms320c3x_device::jit_repeat_end;
			uint64_t fnaddr; std::memcpy(&fnaddr, &fn, sizeof(fnaddr));
			e.b({0x48, 0x89, 0xD9});                                // mov rcx, rbx
			e.b({0x48, 0xB8}); e.q(fnaddr); e.b({0xFF, 0xD0});      // mov rax, jit_repeat_end / call rax
		}
		land(go1); land(go2); land(go3);
		e.b({0x8B, 0x83}); e.d(pc_off);                             // mov eax, [rbx + pc]
		e.b({0x3D}); e.d(kJitSpan);                                 // cmp eax, the table's size
		e.b({0x73, 13});                                            // jae out
		e.b({0x48, 0xBA}); e.q(uint64_t(reinterpret_cast<uintptr_t>(m_jit_entry.data())));   // mov rdx, the table
		e.b({0xFF, 0x24, 0xC2});                                    // jmp [rdx + rax*8]
	}
	for (uint8_t *x : exits) { const int32_t rel = int32_t(e.p - (x + 4)); std::memcpy(x, &rel, 4); }
	e.b({0x48, 0x83, 0xC4, 0x50});       // add rsp, 80
	e.b({0x5B});                         // pop rbx
	e.b({0xC3});                         // ret
	m_jit_used += size_t(e.p - begin);
	FlushInstructionCache(GetCurrentProcess(), begin, size_t(e.p - begin));
	blk.code = reinterpret_cast<void (*)(tms320c3x_device *)>(start);
	m_jit_blocks.push_back(blk);
	return uint32_t(m_jit_blocks.size() - 1);
#else
	(void)exits; (void)delay; (void)delay_special; (void)pc_off; (void)ic_off; (void)st_off; (void)dl_off;
	return kJitNone;   // (not reached: the branch above returns where nothing is translated)
#endif
}

// The program translated before it runs.
//
// When the game's program is in memory (the machine has found its hooks, which is when refresh_hooks() is called), every
// place a block can start at is looked for and compiled at once: the word after each instruction that ends a block and the
// target of each branch and call with a fixed address, over the whole code area. Words that are data give a few blocks that
// never run. What cannot be found this way (jumps through registers and tables into the middle of such a run) is compiled
// when it is first reached, as before; code the game loads later is recognised by the comparison at a block's entry.
// Blocks are made without a repeat block in mind: where one ends inside a block, the run loop compiles it again.
void tms320c3x_device::jit_precompile()
{
	jit_ahead = 0;
	if (!m_jit_mem && jit_compile(m_pc, true) == kJitNone && !m_jit_mem) return;   // (allocates)
	std::vector<uint8_t> leader(kJitSpan, 0);
	std::vector<uint32_t> work;
	auto add = [&](uint32_t a) { if (a < kJitSpan && !leader[a] && m_bus->rpage[a >> PAGE_SHIFT]) { leader[a] = 1; work.push_back(a); } };
	for (uint32_t a = 0; a < kJitSpan; a++)
	{
		const uint32_t *page = m_bus->rpage[a >> PAGE_SHIFT];
		if (!page) { a |= PAGE_WORDS - 1; continue; }
		const uint32_t op = page[a & (PAGE_WORDS - 1)];
		if (a < 0x40) { add(op); continue; }   // the reset and interrupt vectors
		if (jit_class(op) != kFlow) continue;
		const auto h = s_tms320c3x_ops[op >> 21];
		const uint32_t rel = uint32_t(int32_t(int16_t(op)));
		add(a + 1); add(a + 4);
		if (h == &tms320c3x_device::brc_imm || h == &tms320c3x_device::dbc_imm) add(a + 1 + rel);
		else if (h == &tms320c3x_device::brcd_imm || h == &tms320c3x_device::dbcd_imm) add(a + 3 + rel);
		else if (h == &tms320c3x_device::br_imm || h == &tms320c3x_device::brd_imm || h == &tms320c3x_device::call_imm) add(op & 0xffffff);
		else if (h == &tms320c3x_device::callc_imm) add(a + 1 + rel);
	}
	for (uint32_t h : hook_pc) if (h != ~0u) add(h);
	for (uint32_t a : jit_leaders) add(a);
	while (!work.empty())
	{
		const uint32_t a = work.back(); work.pop_back();
		if (*jit_slot(a, 0) != 0) continue;
		const uint32_t bi = jit_compile(a, true);
		if (bi == kJitNone) { if (m_jit_used + size_t(kJitMax) * kBytesPerInst + kBlockOverhead > kCodeBytes) break; continue; }
		*jit_slot(a, 0) = bi;
		jit_ahead++;
		add(a + m_jit_blocks[bi].count);   // where a block was cut (its length, a hook) the next one begins
	}
}

uint32_t tms320c3x_device::jit_guest_pc(const void *host) const
{
	// blocks lie in the buffer in the order they were made; a block's code begins at its count word (genp)
	const uint8_t *h = static_cast<const uint8_t *>(host);
	// (a linear search: the recompiled program's blocks keep their count elsewhere, so the order is not the buffer's)
	if (!m_jit_mem || h < m_jit_mem || h >= m_jit_mem + m_jit_used) return ~0u;
	const JitBlock *best = nullptr;
	for (const JitBlock &b : m_jit_blocks)
		if (!b.rfn && !b.rpart && b.genp && reinterpret_cast<const uint8_t *>(b.genp) <= h && (!best || b.genp > best->genp)) best = &b;
	return best ? best->pc : ~0u;
}

// the end of a delayed branch whose three instructions could change the status (see execute_delayed)
void tms320c3x_device::jit_delay_end()
{
	m_delayed = false;
	if (m_irq_pending)
	{
		m_irq_pending = false;
		check_irqs();
	}
}

// the end of the repeat mode, as the run loop does it: the counter has run out after the repeat block's last instruction
void tms320c3x_device::jit_repeat_end()
{
	m_r[kRegST].i32[0] &= ~0x100u;
	if (m_delayed)
	{
		m_delayed = false;
		if (m_irq_pending)
		{
			m_irq_pending = false;
			check_irqs();
		}
	}
}

// the index word of an address: [0] the block that starts there, [1] the one-step block (a single instruction, or a delayed
// branch with its three) for the end of a time slice. The tables are made page by page as code is found.
uint32_t *tms320c3x_device::jit_slot(uint32_t pc, int kind)
{
	uint32_t *&t = m_jit_ipage[kind][pc >> PAGE_SHIFT];
	if (!t)
	{
		m_jit_istore.emplace_back(new uint32_t[PAGE_WORDS]());
		t = m_jit_istore.back().get();
	}
	return t + (pc & (PAGE_WORDS - 1));
}
