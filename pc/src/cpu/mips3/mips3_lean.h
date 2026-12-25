// What the lean generator's files (mips3_recomp_lean.cpp, RECOMP_LEAN) include: the guest's registers live in the C++
// function's own variables there, and this file has what is left to do outside the straight code - the accesses that are
// not plain memory, the exceptions - out of line, so that the straight code has no call in its way.
//
// The conventions between a function and the program (Mips3's lean_* members):
//   ic            the function's copy of icount, less lean_bias. A block's cycles are taken at its end, as ever.
//   lean_bias     0, or kLeanBias: then every block's end finds ic below zero and leaves to the run loop. That one test
//                 stands for all the reasons a block may not go on by itself: the slice is over, the chunk's words are not
//                 all known to be memory's, a hook that the generator did not know, an overclock (its book-keeping is
//                 the run loop's), a write into code in this very block (lean_recheck).
//   lean_pre      a block that runs on into the next label has taken the cycles so far already: how many, valid while
//   lean_pre_ic   the count is still this one. A device must see the time of the block's start (Mips3::interpret_block).
//   lean_exc      the last access took an exception: pc is the vector
#pragma once

#include "mips3_ops.h"

namespace mips {

#define LEAN_LIKELY(x) __builtin_expect(!!(x), 1)
#define LEAN_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define LEAN_COLD static __attribute__((noinline, cold, unused))

typedef uint8_t gu8;                                       // (a byte may alias everything)
typedef uint16_t __attribute__((may_alias)) gu16;
typedef uint32_t __attribute__((may_alias)) gu32;
typedef uint64_t __attribute__((may_alias)) gu64;
typedef float __attribute__((may_alias)) gf32;

constexpr uint32_t kLeanFpu = SR_COP1 | SR_FR;             // the Status bits the compiled FPU code takes for granted

MIPS_INLINE uint32_t lsx(uint32_t v) { return uint32_t(int32_t(v) >> 31); }
MIPS_INLINE uint64_t lu64(uint32_t lo, uint32_t hi) { return uint64_t(hi) << 32 | lo; }
MIPS_INLINE float lf(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
MIPS_INLINE uint32_t lw(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
MIPS_INLINE gf32 *lfp(Mips3 &c, int i) { return reinterpret_cast<gf32 *>(&c.cpr1[i]); }

// before and after anything that may look at the time or change it; c.icount is the function's ic
MIPS_INLINE int lean_enter(Mips3 &c, uint32_t ipc, uint32_t next)
{
	const int pre = c.lean_pre_ic == c.icount ? c.lean_pre : 0;
	c.icount += pre + c.lean_bias;
	c.pc = ipc + 4;
	c.nextpc = next;
	return pre;
}
MIPS_INLINE void lean_leave(Mips3 &c, int pre, bool ok)
{
	if (!ok) { c.lean_exc = 1; c.icount -= pre; return; }   // (icount: only the cycles since the last label are left to take)
	c.nextpc = ~0u;
	if (c.lean_recheck) { c.lean_recheck = 0; c.lean_bias = kLeanBias; }
	c.icount -= pre + c.lean_bias;
	if (pre) c.lean_pre_ic = c.icount;
}

LEAN_COLD uint32_t lean_rd8(Mips3 &c, uint32_t a, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0; uint32_t v;
	if (fast::rd8(c, a, v)) return v;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, RBYTE(c, a, v, ipc)); return v;
}
LEAN_COLD uint32_t lean_rd16(Mips3 &c, uint32_t a, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0; uint32_t v;
	if (fast::rd16(c, a, v)) return v;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, RHALF(c, a, v, ipc)); return v;
}
LEAN_COLD uint32_t lean_rd32(Mips3 &c, uint32_t a, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0; uint32_t v;
	if (fast::rd32(c, a, v)) return v;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, RWORD(c, a, v, ipc)); return v;
}
LEAN_COLD uint64_t lean_rd64(Mips3 &c, uint32_t a, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0; uint64_t v;
	if (fast::rd64(c, a, v)) return v;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, RDOUBLE(c, a, v, ipc)); return v;
}
LEAN_COLD void lean_wr8(Mips3 &c, uint32_t a, uint32_t d, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0;
	if (fast::wr8(c, a, d)) return;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, WBYTE(c, a, d, ipc));
}
LEAN_COLD void lean_wr16(Mips3 &c, uint32_t a, uint32_t d, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0;
	if (fast::wr16(c, a, d)) return;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, WHALF(c, a, d, ipc));
}
// (the words that go to a device most often are the 3D board's: its uncached window straight to the board's function,
// without a look at the tables)
LEAN_COLD void lean_wr32(Mips3 &c, uint32_t a, uint32_t d, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0;
	if (LEAN_LIKELY(a - 0xa8000000u < 0x08000000u && !(a & 3) && c.lean_write))
	{
		const int pre = lean_enter(c, ipc, next);
		c.lean_write(c.lean_write_ctx, a & 0x1fffffffu, uint32_t(d), 0xffffffffu);
		lean_leave(c, pre, true);
		return;
	}
	if (fast::wr32(c, a, d)) return;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, WWORD(c, a, d, ipc));
}
LEAN_COLD void lean_wr64(Mips3 &c, uint32_t a, uint64_t d, uint32_t ipc, uint32_t next)
{
	c.lean_exc = 0;
	if (LEAN_LIKELY(a - 0xa8000000u < 0x08000000u && !(a & 7) && c.lean_write))
	{
		const int pre = lean_enter(c, ipc, next);
		c.lean_write(c.lean_write_ctx, a & 0x1fffffffu, uint32_t(d), 0xffffffffu);
		c.lean_write(c.lean_write_ctx, (a & 0x1fffffffu) + 4, uint32_t(d >> 32), 0xffffffffu);
		lean_leave(c, pre, true);
		return;
	}
	if (fast::wr64(c, a, d)) return;
	const int pre = lean_enter(c, ipc, next); lean_leave(c, pre, WDOUBLE(c, a, d, ipc));
}
// the block's rest left to the interpreter, from an instruction not yet run (Mips3::resume; `done`: the cycles since the
// last label): its cycles are taken at its end, so the count goes back to the block's start
LEAN_COLD void lean_rest(Mips3 &c, int ic, uint32_t pc, int done)
{
	const int pre = c.lean_pre_ic == ic ? c.lean_pre : 0;
	c.pc = pc;
	c.icount = ic + pre + c.lean_bias;
	c.resume = 1u | uint32_t(pre + done) << 2;
}
// an instruction run by its handler on the core's own registers (the function has written the ones it reads, and takes
// the ones it writes back afterwards)
#define LEAN_CALL(h, op, ipc, next) \
	{ c.lean_exc = 0; const int pre_ = lean_enter(c, ipc, next); lean_leave(c, pre_, h(c, op, ipc) != R_EXC); }

} // namespace mips
