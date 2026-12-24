// license:BSD-3-Clause
// copyright-holders:Aaron Giles
// Freestanding adaptation of MAME's TMS320C3x core for the Cruis'n USA PC port.

#include <chrono>
#include "tms320c3x.h"

//  CONSTANTS
//**************************************************************************

// indexes into the register file
enum
{
	TMR_R0 = 0,
	TMR_R1,
	TMR_R2,
	TMR_R3,
	TMR_R4,
	TMR_R5,
	TMR_R6,
	TMR_R7,
	TMR_AR0,
	TMR_AR1,
	TMR_AR2,
	TMR_AR3,
	TMR_AR4,
	TMR_AR5,
	TMR_AR6,
	TMR_AR7,
	TMR_DP,
	TMR_IR0,
	TMR_IR1,
	TMR_BK,
	TMR_SP,
	TMR_ST,
	TMR_IE,
	TMR_IF,
	TMR_IOF,
	TMR_RS,
	TMR_RE,
	TMR_RC,
	TMR_R8,     // 3204x only
	TMR_R9,     // 3204x only
	TMR_R10,    // 3204x only
	TMR_R11,    // 3204x only
	TMR_TEMP1,  // used by the interpreter
	TMR_TEMP2,  // used by the interpreter
	TMR_TEMP3   // used by the interpreter
};

// flags
const int CFLAG     = 0x0001;
const int VFLAG     = 0x0002;
const int ZFLAG     = 0x0004;
const int NFLAG     = 0x0008;
const int UFFLAG    = 0x0010;
const int LVFLAG    = 0x0020;
const int LUFFLAG   = 0x0040;
const int OVMFLAG   = 0x0080;
const int RMFLAG    = 0x0100;
//const int CFFLAG    = 0x0400;
//const int CEFLAG    = 0x0800;
//const int CCFLAG    = 0x1000;
const int GIEFLAG   = 0x2000;

#define IREG(rnum)  (m_r[rnum].i32[0])

float tms320c3x_device::tmsreg::as_float() const
{
	int_double id;

	// map 0 to 0
	if (mantissa() == 0 && exponent() == -128)
		return 0;

	// handle positive numbers
	else if (mantissa() >= 0)
	{
		int exp = (exponent() + 127) << 23;
		id.i[0] = exp + (mantissa() >> 8);
	}

	// handle negative numbers
	else
	{
		int exp = (exponent() + 127) << 23;
		int32_t man = -mantissa();
		id.i[0] = 0x80000000 + exp + ((man >> 8) & 0x00ffffff);
	}

	// return the converted float
	return id.f[0];
}


//-------------------------------------------------
//  as_double - interpret the contents of a tmsreg
//  as a DSP-encoded floating-point value, and
//  extract a 64-bit IEEE double from it
//-------------------------------------------------

double tms320c3x_device::tmsreg::as_double() const
{
	int_double id;

	// map 0 to 0
	if (mantissa() == 0 && exponent() == -128)
		return 0;

	// handle positive numbers
	else if (mantissa() >= 0)
	{
		int exp = (exponent() + 1023) << 20;
		id.i[BYTE_XOR_BE(0)] = exp + (mantissa() >> 11);
		id.i[BYTE_XOR_BE(1)] = (mantissa() << 21) & 0xffe00000;
	}

	// handle negative numbers
	else
	{
		int exp = (exponent() + 1023) << 20;
		int32_t man = -mantissa();
		id.i[BYTE_XOR_BE(0)] = 0x80000000 + exp + ((man >> 11) & 0x001fffff);
		id.i[BYTE_XOR_BE(1)] = (man << 21) & 0xffe00000;
	}

	// return the converted double
	return id.d;
}


//-------------------------------------------------
//  from_double - import a 64-bit IEEE double into
//  the DSP's internal floating point format
//-------------------------------------------------

void tms320c3x_device::tmsreg::from_double(double val)
{
	// extract mantissa and exponent from the IEEE input
	int_double id;
	id.d = val;
	int32_t mantissa = ((id.i[BYTE_XOR_BE(0)] & 0x000fffff) << 11) | ((id.i[BYTE_XOR_BE(1)] & 0xffe00000) >> 21);
	int32_t exponent = ((id.i[BYTE_XOR_BE(0)] & 0x7ff00000) >> 20) - 1023;

	// if we're too small, map to 0
	if (exponent < -128)
	{
		set_mantissa(0);
		set_exponent(-128);
	}

	// if we're too large, map to the maximum value
	else if (exponent > 127)
	{
		if ((int32_t)id.i[BYTE_XOR_BE(0)] >= 0)
			set_mantissa(0x7fffffff);
		else
			set_mantissa(0x80000001);
		set_exponent(127);
	}

	// if we're positive, map directly
	else if ((int32_t)id.i[BYTE_XOR_BE(0)] >= 0)
	{
		set_mantissa(mantissa);
		set_exponent(exponent);
	}

	// if we're negative with a non-zero mantissa, remove the leading sign bit
	else if (mantissa != 0)
	{
		set_mantissa(0x80000000 | -mantissa);
		set_exponent(exponent);
	}

	// if we're negative with a zero mantissa, normalize
	else
	{
		set_mantissa(0x80000000);
		set_exponent(exponent - 1);
	}
}

tms320c3x_device::tms320c3x_device(bus_t *bus, uint32_t chiptype, int clock_per_inst)
	: m_bus(bus), m_chip_type(chiptype), m_pc(0), m_bkmask(0), m_primary_bus_control(0),
	  m_irq_state(0), m_delayed(false), m_irq_pending(false), m_is_idling(false), m_icount(0),
	  m_clock_per_inst(clock_per_inst), m_iotemp(0), m_mcbl_mode(false), m_hold_state(false),
	  m_is_lopower(false)
{
	memset(&m_r, 0, sizeof(m_r));
}

void tms320c3x_device::reset()
{
	m_pc = RMEM(0);

	IREG(TMR_IE) = 0;
	IREG(TMR_IF) = 0;
	IREG(TMR_ST) = 0;
	IREG(TMR_IOF) = 0;
	IREG(TMR_IF) |= m_irq_state & 0x0f;
	m_primary_bus_control = 0x000010f8;
	m_delayed = m_irq_pending = m_is_idling = m_is_lopower = false;
	m_jit_flush = true;
}

float tms320c3x_device::fp_to_float(uint32_t floatdata)
{
	tmsreg gen(floatdata << 8, (int32_t)floatdata >> 24);
	return gen.as_float();
}


//-------------------------------------------------
//  fp_to_double - convert a 32-bit value from DSP
//  floating-point format a 64-bit IEEE double
//-------------------------------------------------

double tms320c3x_device::fp_to_double(uint32_t floatdata)
{
	tmsreg gen(floatdata << 8, (int32_t)floatdata >> 24);
	return gen.as_double();
}


//-------------------------------------------------
//  float_to_fp - convert a 32-bit IEEE float to
//  a 32-bit DSP floating-point value
//-------------------------------------------------

uint32_t tms320c3x_device::float_to_fp(float fval)
{
	tmsreg gen(fval);
	return (gen.exponent() << 24) | ((uint32_t)gen.mantissa() >> 8);
}


//-------------------------------------------------
//  double_to_fp - convert a 64-bit IEEE double to
//  a 32-bit DSP floating-point value
//-------------------------------------------------

uint32_t tms320c3x_device::double_to_fp(double dval)
{
	tmsreg gen(dval);
	return (gen.exponent() << 24) | ((uint32_t)gen.mantissa() >> 8);
}

void tms320c3x_device::check_irqs()
{
	uint16_t validints = IREG(TMR_IF) & IREG(TMR_IE) & 0x0fff;
	if (validints == 0 || (IREG(TMR_ST) & GIEFLAG) == 0)
		return;

	int whichtrap = 0;
	for (int i = 0; i < 12; i++)
		if (validints & (1 << i))
		{
			whichtrap = i + 1;
			break;
		}

	m_is_idling = false;
	if (!m_delayed)
	{
		uint16_t intmask = 1 << (whichtrap - 1);

		IREG(TMR_IF) &= ~intmask;
		trap(whichtrap);

		if (m_chip_type == CHIP_TYPE_TMS320C31 || (IREG(TMR_ST) & 0x4000) == 0)
			IREG(TMR_IF) |= m_irq_state & 0x0f;
	}
	else
		m_irq_pending = true;
}

void tms320c3x_device::set_input(int inputnum, int state)
{
	uint16_t intmask = 1 << inputnum;
	if (state == ASSERT_LINE)
	{
		m_irq_state |= intmask;
		IREG(TMR_IF) |= intmask;
	}
	else
		m_irq_state &= ~intmask;

	if (m_chip_type != CHIP_TYPE_TMS320C32 || (IREG(TMR_ST) & 0x4000) == 0)
		IREG(TMR_IF) |= m_irq_state & 0x0f;
}

#ifndef C3X_RC_COPY   // (the recompiled program's copy of the core: the handlers and what they call, not the run loop)
// Is the block still what memory holds? Its page's write count has not moved since the last comparison: yes. Otherwise
// the words are compared; when they are the same the page becomes a code page (its writes are counted from now on, and
// the blocks' own stores to it go through the handlers) and the block takes the count.
CRUISN_FORCEINLINE bool tms320c3x_device::jit_valid(JitBlock *b)
{
	if (b->compare)
	{
		// always compared: word by word through the page table when the block's end lies in the next page
		if (!b->cross) return std::memcmp(b->source, b->words, size_t(b->count) * sizeof(uint32_t)) == 0;
		for (int i = 0; i < b->count; i++)
		{
			const uint32_t a = (b->pc + uint32_t(i)) & 0xffffff;
			const uint32_t *p = m_bus->rpage[a >> PAGE_SHIFT];
			if (!p || p[a & (PAGE_WORDS - 1)] != b->words[i]) return false;
		}
		return true;
	}
	const uint32_t page = b->pc >> PAGE_SHIFT;
	if (*b->genp != 0 && *b->genp == m_jit_pagegen[page]) return true;
	for (int i = 0; i < b->count; i++) if (b->source[i] != b->words[i]) return false;
	if (!m_jit_codepage[page]) { m_jit_codepage[page] = 1; m_jit_wpage[page] = nullptr; if (m_jit_pagegen[page] == 0) m_jit_pagegen[page] = 1; }
	*b->genp = m_jit_pagegen[page];
	return true;
}

int tms320c3x_device::run(int cycles)
{
	m_icount = cycles;
	if (recomp_stopped) { m_icount = 0; return cycles; }
	if (m_jit_flush && m_jit_mem) jit_flush();
	if (m_jit_ahead_due)
	{
		m_jit_ahead_due = false;
		if (jit_static) recomp_verify();
		if (jit_enabled && jit_translate_ahead)
		{
			const auto t0 = std::chrono::steady_clock::now();
			jit_precompile();
			jit_ahead_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		}
		// (the recompiler: the code is found now as well as at the end of its run - the program as it was loaded, before
		// the game writes its data over the parts of the image it does not run from)
		if (recomp_collect && m_jit_mem) recomp_follow();
	}
	check_irqs();

	if (m_is_idling)
	{
		m_icount = 0;
		return cycles;
	}

	while (m_icount > 0)
	{
		if ((IREG(TMR_ST) & RMFLAG) && m_pc == IREG(TMR_RE) + 1)
		{
			if ((int32_t)--IREG(TMR_RC) >= 0)
				m_pc = IREG(TMR_RS);
			else
			{
				IREG(TMR_ST) &= ~RMFLAG;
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
			continue;
		}

		if (const uint8_t hf = hook_filter[m_pc & kHookMask])
		{
			// (the filter names the hook, unless two share the address's low bits: searched then. The search for every
			// address the filter let through was a twelfth of the time on the cabinet's Cortex-A53.)
			int hit = -1;
			if (hf != kHookMany) { if (hook_pc[hf - 1] == m_pc) hit = hf - 1; }
			else for (int h = 0; h < kHooks && hit < 0; h++) if (m_pc == hook_pc[h]) hit = h;
			// (a hand-written routine at this address, or the machine's hook)
			if (hit >= 0 && native_kind[hit]) { if (native_run(native_kind[hit])) continue; }
			else if (hit >= 0 && on_hook && on_hook()) continue;
		}

		m_jit_why = m_pc > 0xffffff ? 0 : 4;
		if (trace_jumps)
		{
			if (m_pc != trace_last + 1) { trace_ring[trace_pos & (kTrace - 1)] = (uint64_t(trace_last) << 32) | m_pc; trace_pos++; }
			trace_last = m_pc;
			if (trace_step) trace_step();
		}
#ifndef C3X_PROFILE
		else if (jit_enabled && m_pc <= 0xffffff && !m_is_lopower)
		{
			// Everything runs as translated code: the block that starts here, or, when the time slice has no room for all of
			// it, the one-step block (so that a slice ends at the same instruction as in the interpreter).
			m_jit_why = 1;
			if (!m_jit_mem && jit_compile(m_pc, true) == kJitNone && !m_jit_mem) { jit_enabled = false; continue; }   // (allocates)
			// (jit_compile empties the cache when the code buffer is full, and with it the table the slot is in: the slot is
			// looked up again after every call. Off Road Challenge, whose program is half as large again as Cruis'n's,
			// fills the buffer in a race; writing through the old pointer ended the program.)
			auto slot_of = [&]() { uint32_t *sl = m_jit_ipage[0][m_pc >> PAGE_SHIFT]; return sl ? sl + (m_pc & (PAGE_WORDS - 1)) : jit_slot(m_pc, 0); };
#if !CRUISN_X86_JIT
			if (recomp_collect)
			{
				// The recompiler's run where nothing is translated: the interpreter runs every instruction (the reference),
				// and where a block begins - not at an instruction of the block recorded last - the translator's block is
				// formed and kept, as its run would have made it. What ran is noted as the translated run notes it.
				if (m_collect_left > 0 && m_pc == m_collect_next) { m_collect_left--; m_collect_next++; goto interpret; }
				m_collect_left = 0;
				uint32_t *cs = slot_of();
				if (*cs == 0) { const uint32_t made = jit_compile(m_pc); cs = slot_of(); *cs = made; jit_compiled++; }
				if (*cs != kJitNone)
				{
					JitBlock *b = &m_jit_blocks[*cs];
					if (!jit_valid(b)) { *cs = 0; continue; }   // (the code there has changed: formed again)
					if (b->pc < kJitSpan)
					{
						if (m_recomp_ran.empty()) m_recomp_ran.assign(kJitSpan, 0);
						for (uint32_t w = 0; w < b->count && b->pc + w < kJitSpan; w++) m_recomp_ran[b->pc + w] = 1;
					}
					m_collect_next = m_pc + 1;
					m_collect_left = b->count - 1u;
				}
				goto interpret;
			}
#endif
			uint32_t *slot = slot_of();
			if (*slot == 0) { const uint32_t made = jit_compile(m_pc); slot = slot_of(); *slot = made; jit_compiled++; jit_late[m_pc < kJitSpan ? 0 : 1]++; }
			if (*slot != kJitNone)
			{
				JitBlock *b = &m_jit_blocks[*slot];
				// a repeat block that ends inside this block (it was compiled without it, or with another one): compile it again
				if ((IREG(TMR_ST) & RMFLAG) && uint32_t(IREG(TMR_RE) - m_pc) < uint32_t(b->rep_span))
				{
					const uint32_t made = jit_compile(m_pc);
					slot = slot_of();
					*slot = made;
					jit_late[3]++;
					if (*slot == kJitNone) continue;
					b = &m_jit_blocks[*slot];
				}
				if (m_icount < b->count)
				{
					slot = jit_slot(m_pc, 1);
					if (*slot == 0) { const uint32_t made = jit_compile(m_pc, false, true); slot = jit_slot(m_pc, 1); *slot = made; jit_compiled++; jit_late[2]++; }
					if (*slot == kJitNone) { m_jit_why = 2; goto interpret; }
					b = &m_jit_blocks[*slot];
					jit_single_run++;
				}
				if (jit_linkstat)
				{
					const bool single = slot != &m_jit_ipage[0][m_pc >> PAGE_SHIFT][m_pc & (PAGE_WORDS - 1)];
					jit_linkwhy[(IREG(TMR_ST) & RMFLAG) ? 0 : single ? 4 : b->compare ? 1 : !b->published ? 2 : *b->genp != m_jit_pagegen[b->pc >> PAGE_SHIFT] ? 3 : hook_filter[m_pc & kHookMask] ? 6 : 5]++;
				}
				if (!jit_valid(b))
				{
					// the code there has changed: it is compiled again at once
					*slot = 0;
					if (m_pc < kJitSpan) m_jit_entry[m_pc] = m_jit_mem;
					continue;
				}
				if (b->interp) { m_jit_why = 1; goto interpret; }   // (the static program: no block for this address)
				// from now on a block that ends here goes straight on to this one (not to a hooked address: the run loop
				// calls the hook; not while the instructions are counted)
				if (!b->published && jit_link && !jit_stats && !b->compare && m_pc < kJitSpan && slot == &m_jit_ipage[0][m_pc >> PAGE_SHIFT][m_pc & (PAGE_WORDS - 1)])
				{
					bool hooked = false;
					if (hook_filter[m_pc & kHookMask]) for (uint32_t h : hook_pc) hooked |= m_pc == h;
					if (!hooked) { m_jit_entry[m_pc] = b->linked; b->published = true; }
				}
				// From one block straight to the next, as long as this loop would have got there with nothing else to
				// do: time left, no repeat block, no hook, a block that is already compiled, fits and is unchanged.
				C3xRecompFn next = nullptr;   // (the block to run is known from m_jit_direct: b is not looked at)
				const bool direct = !recomp_collect && !jit_stats;
				for (;;)
				{
					jit_blocks_run++;
					if (recomp_collect && b->pc < kJitSpan)
					{
						if (m_recomp_ran.empty()) m_recomp_ran.assign(kJitSpan, 0);
						for (uint32_t w = 0; w < b->count && b->pc + w < kJitSpan; w++) m_recomp_ran[b->pc + w] = 1;
					}
					if (jit_stats) { jit_insts_run += b->count; jit_calls_run += b->calls; if (!b->rfn && !b->rpart) { jit_translated_run++; jit_translated_insts += b->count; if (recomp_missed) recomp_missed->push_back(b->pc | 0x40000000u); } }
					if (next) { for (void *f = next(this); f; f = reinterpret_cast<C3xRecompFn>(f)(this)) {} next = nullptr; }
					else if (b->rfn) { for (void *f = b->rfn(this); f; f = reinterpret_cast<C3xRecompFn>(f)(this)) {} }
					else if (b->rpart) { recomp_part_runs++; if (IREG(TMR_ST) & RMFLAG) recomp_rep_part_runs++; b->rpart(this, b->rfrom, b->rto); }
					else b->code(this);
					// In repeat mode too: only the repeat block's end (the step above) and a block it ends inside of are the
					// loop's own. (Cruis'n USA leaves a repeat block by a branch with the mode still on - its polygon loop
					// skips the polygons facing away so - and its program ran on in repeat mode until it came back there: in
					// a race with many polygons a fifth of the main CPU's time went to the loop around blocks.)
					if (m_icount <= 0 || m_is_lopower || m_pc > 0xffffff || hook_filter[m_pc & kHookMask]) break;
					const bool rm = (IREG(TMR_ST) & RMFLAG) != 0;
					if (rm && m_pc == IREG(TMR_RE) + 1) break;
					if (direct && m_pc < kJitSpan)
					{
						const JitDirect &d = m_jit_direct[m_pc];
						if (d.fn && d.gen == m_jit_pagegen[m_pc >> PAGE_SHIFT] && m_icount >= d.count && !(rm && uint32_t(IREG(TMR_RE) - m_pc) < uint32_t(d.rep_span)))
						{
							next = d.fn;
							continue;
						}
					}
					const uint32_t *t = m_jit_ipage[0][m_pc >> PAGE_SHIFT];
					const uint32_t ni = t ? t[m_pc & (PAGE_WORDS - 1)] : 0;
					if (ni == 0 || ni == kJitNone) break;
					b = &m_jit_blocks[ni];
					if (m_icount < b->count || b->interp || !jit_valid(b)) break;
					if (rm && uint32_t(IREG(TMR_RE) - m_pc) < uint32_t(b->rep_span)) break;
					if (direct && b->rfn && !b->compare && m_pc < kJitSpan) m_jit_direct[m_pc] = {b->rfn, *b->genp, b->count, b->rep_span};
				}
				continue;
			}
		}
	interpret:
#endif
		if (jit_strict) { recomp_stopped = true; recomp_stop_pc = m_pc; m_icount = 0; break; }
		if (jit_stats && jit_enabled) { jit_interp[m_jit_why]++; }
		execute_one();
	}
	return cycles - m_icount;
}

#endif

void tms320c3x_device::trace_dump(int n) const
{
	const uint32_t count = std::min<uint32_t>(std::min<uint32_t>(trace_pos, kTrace), uint32_t(n));
	uint64_t prev[2] = {0, 0};
	int rep = 0;
	for (uint32_t k = trace_pos - count; k != trace_pos; k++)
	{
		const uint64_t e = trace_ring[k & (kTrace - 1)];
		if (e == prev[0] || e == prev[1]) { rep++; continue; }   // a loop of one or two jumps
		if (rep) { std::fprintf(stderr, "    ... %d more times\n", rep); rep = 0; }
		std::fprintf(stderr, "  J %06X -> %06X\n", uint32_t(e >> 32), uint32_t(e));
		prev[1] = prev[0]; prev[0] = e;
	}
	if (rep) std::fprintf(stderr, "    ... %d more times\n", rep);
	std::fprintf(stderr, "  now at %06X  SP %06X  AR0-7 %06X %06X %06X %06X %06X %06X %06X %06X  R0-3 %08X %08X %08X %08X\n", m_pc, m_r[20].i32[0],
	             m_r[8].i32[0], m_r[9].i32[0], m_r[10].i32[0], m_r[11].i32[0], m_r[12].i32[0], m_r[13].i32[0], m_r[14].i32[0], m_r[15].i32[0],
	             m_r[0].i32[0], m_r[1].i32[0], m_r[2].i32[0], m_r[3].i32[0]);
}

void tms320c3x_device::primary_bus_control_w(uint32_t data, uint32_t mem_mask)
{
	if ((m_primary_bus_control ^ data) & HIZ)
	{
		if (m_primary_bus_control & HOLDST)
			m_primary_bus_control &= ~HOLDST;
		else
			m_primary_bus_control |= HOLDST;
	}
	m_primary_bus_control = (m_primary_bus_control & ~(mem_mask | WMASK)) | (data & mem_mask & WMASK);
}

#include "320c3x_ops.ipp"

const uint32_t *tms320c3x_device::jit_conditions() { return condition_table; }

void tms320c3x_device::jit_ash(uint32_t dreg, uint32_t src, uint32_t count) { ASH(dreg, src, count); }
void tms320c3x_device::jit_lsh(uint32_t dreg, uint32_t src, uint32_t count) { LSH(dreg, src, count); }

#ifndef C3X_RC_COPY
#include "c3x_native.ipp"
#endif
