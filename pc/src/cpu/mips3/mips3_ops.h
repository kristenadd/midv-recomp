// The instruction handlers of the MIPS core (mips3.h): one inline function per instruction, `int i_<name>(Mips3 &c,
// uint32_t op, uint32_t ipc)` with the instruction word and its address; it returns R_OK, R_EXC (an exception was taken:
// c.pc is the vector) or R_NULLIFY (a branch-likely not taken). A branch taken sets c.nextpc; the caller runs the delay
// slot and then goes there. The interpreter (mips3.cpp) and the recompiled blocks (mips3_recomp.cpp) call these, the latter
// by name with the word as a constant. Semantics and cycle counts as MAME's mips3.cpp (see mips3.h).
#pragma once

#if !defined(__SIZEOF_INT128__) && !defined(_MSC_VER)
#include <cstdint>
static inline uint64_t _umul128(uint64_t a, uint64_t b, uint64_t *hi)
{
	const uint64_t al = uint32_t(a), ah = a >> 32, bl = uint32_t(b), bh = b >> 32;
	const uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, m = (ll >> 32) + uint32_t(lh) + uint32_t(hl);
	*hi = ah * bh + (lh >> 32) + (hl >> 32) + (m >> 32);
	return (m << 32) | uint32_t(ll);
}
static inline int64_t _mul128(int64_t a, int64_t b, int64_t *hi)
{
	uint64_t h; const uint64_t l = _umul128(uint64_t(a), uint64_t(b), &h);
	*hi = int64_t(h - (a < 0 ? uint64_t(b) : 0) - (b < 0 ? uint64_t(a) : 0));
	return int64_t(l);
}
#endif
#include <cmath>
#include "mips3.h"

#if defined(__GNUC__) || defined(__clang__)
#define MIPS_INLINE static inline __attribute__((always_inline))
#else
#define MIPS_INLINE static __forceinline
#endif

namespace mips {

#define M_RS     ((op >> 21) & 31)
#define M_RT     ((op >> 16) & 31)
#define M_RD     ((op >> 11) & 31)
#define M_SHIFT  ((op >> 6) & 31)
#define M_SIMM   int32_t(int16_t(op))
#define M_UIMM   (op & 0xffff)
#define M_LIMM   (op & 0x03ffffff)
#define M_FR     ((op >> 21) & 31)
#define M_FT     ((op >> 16) & 31)
#define M_FS     ((op >> 11) & 31)
#define M_FD     ((op >> 6) & 31)
#define RS32     uint32_t(c.r[M_RS])
#define RT32     uint32_t(c.r[M_RT])
#define RS64     c.r[M_RS]
#define RT64     c.r[M_RT]
#define SRREG    c.cpr0[COP0_Status]
#define CAUSEREG c.cpr0[COP0_Cause]

// ------------------------------------------------------------------ the end of a block
// The overclock's part of the block's cycles back to the slice (mips3.h overclock_q4), and the count the next block's are
// taken from. The run loop after every block; a recompiled chunk before it goes on with its next block.
MIPS_INLINE void block_end(Mips3 &c)
{
	if (c.overclock_q4 > 4 && !c.slice_break && c.block_before > c.icount)
	{
		const int64_t back = int64_t(c.block_before - c.icount) * (c.overclock_q4 - 4) + c.oc_rest;
		// (twice and four times the clock, the ones in use, without the division)
		if (c.overclock_q4 == 8) { c.icount += int(back >> 3); c.oc_rest = int(back & 7); }
		else if (c.overclock_q4 == 16) { c.icount += int(back >> 4); c.oc_rest = int(back & 15); }
		else { c.icount += int(back / c.overclock_q4); c.oc_rest = int(back % c.overclock_q4); }
	}
	c.block_before = c.icount;
}
// A recompiled chunk at the end of a block: true when the slice goes on as the run loop would go on with it (cycles left,
// no interrupt to look at). The chunk then begins the block at c.pc itself if that block's flag is set (Mips3::Block).
MIPS_INLINE bool block_chain(Mips3 &c)
{
	block_end(c);
	return c.icount >= 0 && !c.checkints && c.chain;
}

// ------------------------------------------------------------------ memory
MIPS_INLINE bool m_addr_ok(Mips3 &c, uint32_t a, uint32_t size, bool w, uint32_t ipc)
{
	if (a & (size - 1)) { c.address_error(w ? EXC_ADDRSTORE : EXC_ADDRLOAD, a, ipc); return false; }
	if (c.user_check && (a & 0x80000000))
	{
		if ((SRREG & SR_KSU_MASK) == SR_KSU_USER || (a >> 29) != 6) { c.address_error(w ? EXC_ADDRSTORE : EXC_ADDRLOAD, a, ipc); return false; }
	}
	return true;
}

MIPS_INLINE bool m_rd(Mips3 &c, uint32_t a, uint32_t size, uint32_t &pa, uint32_t ipc)
{
	const uint32_t e = c.vtlb[a >> 12];
	if (!(e & VT_READ)) { c.generate_tlb_exception((e & VT_FIXED) ? EXC_TLBLOAD : EXC_TLBLOAD_FILL, a, ipc); return false; }
	pa = (e & ~0xfffu) | (a & 0xfff);
	return true;
}

MIPS_INLINE bool m_wr(Mips3 &c, uint32_t a, uint32_t &pa, uint32_t ipc)
{
	const uint32_t e = c.vtlb[a >> 12];
	if (!(e & VT_WRITE))
	{
		if (e & VT_READ) c.generate_tlb_exception(EXC_TLBMOD, a, ipc);
		else c.generate_tlb_exception((e & VT_FIXED) ? EXC_TLBSTORE : EXC_TLBSTORE_FILL, a, ipc);
		return false;
	}
	pa = (e & ~0xfffu) | (a & 0xfff);
	return true;
}

MIPS_INLINE bool RBYTE(Mips3 &c, uint32_t a, uint32_t &v, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 1, false, ipc) || !m_rd(c, a, 1, pa, ipc)) { v = 0; return false; }
	if (uint8_t *p = c.rfast[pa >> 12]) v = p[pa & 0xfff];
	else v = (c.read32_slow(pa & ~3u, 0xffu << ((pa & 3) * 8)) >> ((pa & 3) * 8)) & 0xff;
	return true;
}
MIPS_INLINE bool RHALF(Mips3 &c, uint32_t a, uint32_t &v, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 2, false, ipc) || !m_rd(c, a, 2, pa, ipc)) { v = 0; return false; }
	if (uint8_t *p = c.rfast[pa >> 12]) { uint16_t t; memcpy(&t, p + (pa & 0xfff), 2); v = t; }
	else v = (c.read32_slow(pa & ~3u, 0xffffu << ((pa & 2) * 8)) >> ((pa & 2) * 8)) & 0xffff;
	return true;
}
MIPS_INLINE bool RWORD(Mips3 &c, uint32_t a, uint32_t &v, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 4, false, ipc) || !m_rd(c, a, 4, pa, ipc)) { v = 0; return false; }
	if (uint8_t *p = c.rfast[pa >> 12]) memcpy(&v, p + (pa & 0xfff), 4);
	else v = c.read32_slow(pa, 0xffffffffu);
	return true;
}
MIPS_INLINE bool RWORD_MASKED(Mips3 &c, uint32_t a, uint32_t &v, uint32_t mask, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 1, false, ipc) || !m_rd(c, a, 4, pa, ipc)) { v = 0; return false; }
	if (uint8_t *p = c.rfast[pa >> 12]) memcpy(&v, p + (pa & 0xfff), 4);
	else v = c.read32_slow(pa, mask);
	return true;
}
MIPS_INLINE bool RDOUBLE_MASKED(Mips3 &c, uint32_t a, uint64_t &v, uint64_t mask, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, (mask == ~0ull) ? 8 : 1, false, ipc) || !m_rd(c, a, 8, pa, ipc)) { v = 0; return false; }
	if (uint8_t *p = c.rfast[pa >> 12]) memcpy(&v, p + (pa & 0xfff), 8);
	else
	{
		uint64_t lo = uint32_t(mask) ? c.read32_slow(pa, uint32_t(mask)) : 0;
		uint64_t hi = uint32_t(mask >> 32) ? c.read32_slow(pa + 4, uint32_t(mask >> 32)) : 0;
		v = lo | (hi << 32);
	}
	return true;
}
MIPS_INLINE bool RDOUBLE(Mips3 &c, uint32_t a, uint64_t &v, uint32_t ipc) { return RDOUBLE_MASKED(c, a, v, ~0ull, ipc); }

MIPS_INLINE bool WBYTE(Mips3 &c, uint32_t a, uint32_t d, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 1, true, ipc) || !m_wr(c, a, pa, ipc)) return false;
	if (uint8_t *p = c.wfast[pa >> 12]) p[pa & 0xfff] = uint8_t(d);
	else c.write32_slow(pa & ~3u, (d & 0xff) << ((pa & 3) * 8), 0xffu << ((pa & 3) * 8));
	return true;
}
MIPS_INLINE bool WHALF(Mips3 &c, uint32_t a, uint32_t d, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 2, true, ipc) || !m_wr(c, a, pa, ipc)) return false;
	if (uint8_t *p = c.wfast[pa >> 12]) { uint16_t t = uint16_t(d); memcpy(p + (pa & 0xfff), &t, 2); }
	else c.write32_slow(pa & ~3u, (d & 0xffff) << ((pa & 2) * 8), 0xffffu << ((pa & 2) * 8));
	return true;
}
MIPS_INLINE bool WWORD(Mips3 &c, uint32_t a, uint32_t d, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 4, true, ipc) || !m_wr(c, a, pa, ipc)) return false;
	if (uint8_t *p = c.wfast[pa >> 12]) memcpy(p + (pa & 0xfff), &d, 4);
	else c.write32_slow(pa, d, 0xffffffffu);
	return true;
}
MIPS_INLINE bool WWORD_MASKED(Mips3 &c, uint32_t a, uint32_t d, uint32_t mask, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, 1, true, ipc) || !m_wr(c, a, pa, ipc)) return false;
	if (uint8_t *p = c.wfast[pa >> 12]) { uint32_t t; memcpy(&t, p + (pa & 0xfff), 4); t = (t & ~mask) | (d & mask); memcpy(p + (pa & 0xfff), &t, 4); }
	else c.write32_slow(pa, d, mask);
	return true;
}
MIPS_INLINE bool WDOUBLE_MASKED(Mips3 &c, uint32_t a, uint64_t d, uint64_t mask, uint32_t ipc)
{
	uint32_t pa;
	if (!m_addr_ok(c, a, (mask == ~0ull) ? 8 : 1, true, ipc) || !m_wr(c, a, pa, ipc)) return false;
	if (uint8_t *p = c.wfast[pa >> 12]) { uint64_t t; memcpy(&t, p + (pa & 0xfff), 8); t = (t & ~mask) | (d & mask); memcpy(p + (pa & 0xfff), &t, 8); }
	else
	{
		if (uint32_t(mask)) c.write32_slow(pa, uint32_t(d), uint32_t(mask));
		if (uint32_t(mask >> 32)) c.write32_slow(pa + 4, uint32_t(d >> 32), uint32_t(mask >> 32));
	}
	return true;
}
MIPS_INLINE bool WDOUBLE(Mips3 &c, uint32_t a, uint64_t d, uint32_t ipc) { return WDOUBLE_MASKED(c, a, d, ~0ull, ipc); }

// ------------------------------------------------------------------ branches
MIPS_INLINE int br(Mips3 &c, bool cond, uint32_t op, uint32_t ipc) { if (cond) c.nextpc = ipc + 4 + (uint32_t(M_SIMM) << 2); return R_OK; }
MIPS_INLINE int brl(Mips3 &c, bool cond, uint32_t op, uint32_t ipc) { if (cond) { c.nextpc = ipc + 4 + (uint32_t(M_SIMM) << 2); return R_OK; } return R_NULLIFY; }

MIPS_INLINE int i_j(Mips3 &c, uint32_t op, uint32_t ipc) { c.nextpc = ((ipc + 4) & 0xf0000000) | (M_LIMM << 2); return R_OK; }
MIPS_INLINE int i_jal(Mips3 &c, uint32_t op, uint32_t ipc) { c.nextpc = ((ipc + 4) & 0xf0000000) | (M_LIMM << 2); c.r[31] = int64_t(int32_t(ipc + 8)); return R_OK; }
MIPS_INLINE int i_beq(Mips3 &c, uint32_t op, uint32_t ipc) { return br(c, RS64 == RT64, op, ipc); }
MIPS_INLINE int i_bne(Mips3 &c, uint32_t op, uint32_t ipc) { return br(c, RS64 != RT64, op, ipc); }
MIPS_INLINE int i_blez(Mips3 &c, uint32_t op, uint32_t ipc) { return br(c, int64_t(RS64) <= 0, op, ipc); }
MIPS_INLINE int i_bgtz(Mips3 &c, uint32_t op, uint32_t ipc) { return br(c, int64_t(RS64) > 0, op, ipc); }
MIPS_INLINE int i_beql(Mips3 &c, uint32_t op, uint32_t ipc) { return brl(c, RS64 == RT64, op, ipc); }
MIPS_INLINE int i_bnel(Mips3 &c, uint32_t op, uint32_t ipc) { return brl(c, RS64 != RT64, op, ipc); }
MIPS_INLINE int i_blezl(Mips3 &c, uint32_t op, uint32_t ipc) { return brl(c, int64_t(RS64) <= 0, op, ipc); }
MIPS_INLINE int i_bgtzl(Mips3 &c, uint32_t op, uint32_t ipc) { return brl(c, int64_t(RS64) > 0, op, ipc); }
MIPS_INLINE int i_bltz(Mips3 &c, uint32_t op, uint32_t ipc) { return br(c, int64_t(RS64) < 0, op, ipc); }
MIPS_INLINE int i_bgez(Mips3 &c, uint32_t op, uint32_t ipc) { return br(c, int64_t(RS64) >= 0, op, ipc); }
MIPS_INLINE int i_bltzl(Mips3 &c, uint32_t op, uint32_t ipc) { return brl(c, int64_t(RS64) < 0, op, ipc); }
MIPS_INLINE int i_bgezl(Mips3 &c, uint32_t op, uint32_t ipc) { return brl(c, int64_t(RS64) >= 0, op, ipc); }
// (the link is written before the test reads rs, as MAME does)
MIPS_INLINE int i_bltzal(Mips3 &c, uint32_t op, uint32_t ipc) { c.r[31] = int64_t(int32_t(ipc + 8)); return br(c, int64_t(RS64) < 0, op, ipc); }
MIPS_INLINE int i_bgezal(Mips3 &c, uint32_t op, uint32_t ipc) { c.r[31] = int64_t(int32_t(ipc + 8)); return br(c, int64_t(RS64) >= 0, op, ipc); }
MIPS_INLINE int i_bltzall(Mips3 &c, uint32_t op, uint32_t ipc) { c.r[31] = int64_t(int32_t(ipc + 8)); return brl(c, int64_t(RS64) < 0, op, ipc); }
MIPS_INLINE int i_bgezall(Mips3 &c, uint32_t op, uint32_t ipc) { c.r[31] = int64_t(int32_t(ipc + 8)); return brl(c, int64_t(RS64) >= 0, op, ipc); }
MIPS_INLINE int i_jr(Mips3 &c, uint32_t op, uint32_t ipc) { c.nextpc = RS32; return R_OK; }
MIPS_INLINE int i_jalr(Mips3 &c, uint32_t op, uint32_t ipc) { const uint32_t t = RS32; c.nextpc = t; c.r[M_RD] = int64_t(int32_t(ipc + 8)); return R_OK; }

// ------------------------------------------------------------------ immediate arithmetic
MIPS_INLINE int i_addi(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t addend = uint32_t(M_SIMM), sum = RS32 + addend;
	if (!((RS32 ^ addend) >> 31) && ((RS32 ^ sum) >> 31)) { c.generate_exception(EXC_OVERFLOW, ipc); return R_EXC; }
	if (M_RT) c.r[M_RT] = int64_t(int32_t(sum));
	return R_OK;
}
MIPS_INLINE int i_addiu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = int64_t(int32_t(RS32 + uint32_t(M_SIMM))); return R_OK; }
MIPS_INLINE int i_slti(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = int64_t(RS64) < int64_t(M_SIMM); return R_OK; }
MIPS_INLINE int i_sltiu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = RS64 < uint64_t(int64_t(M_SIMM)); return R_OK; }
MIPS_INLINE int i_andi(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = RS64 & M_UIMM; return R_OK; }
MIPS_INLINE int i_ori(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = RS64 | M_UIMM; return R_OK; }
MIPS_INLINE int i_xori(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = RS64 ^ M_UIMM; return R_OK; }
MIPS_INLINE int i_lui(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = int64_t(int32_t(M_UIMM << 16)); return R_OK; }
MIPS_INLINE int i_daddi(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint64_t addend = uint64_t(int64_t(M_SIMM)), sum = RS64 + addend;
	if (!((RS64 ^ addend) >> 63) && ((RS64 ^ sum) >> 63)) { c.generate_exception(EXC_OVERFLOW, ipc); return R_EXC; }
	if (M_RT) c.r[M_RT] = sum;
	return R_OK;
}
MIPS_INLINE int i_daddiu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RT) c.r[M_RT] = RS64 + uint64_t(int64_t(M_SIMM)); return R_OK; }

// ------------------------------------------------------------------ loads and stores
MIPS_INLINE int i_lb(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!RBYTE(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = int64_t(int8_t(t)); return R_OK; }
MIPS_INLINE int i_lh(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!RHALF(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = int64_t(int16_t(t)); return R_OK; }
MIPS_INLINE int i_lw(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!RWORD(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = int64_t(int32_t(t)); return R_OK; }
MIPS_INLINE int i_lbu(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!RBYTE(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = uint8_t(t); return R_OK; }
MIPS_INLINE int i_lhu(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!RHALF(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = uint16_t(t); return R_OK; }
MIPS_INLINE int i_lwu(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!RWORD(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = t; return R_OK; }
MIPS_INLINE int i_ld(Mips3 &c, uint32_t op, uint32_t ipc) { uint64_t t; if (!RDOUBLE(c, M_SIMM + RS32, t, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = t; return R_OK; }
MIPS_INLINE int i_sb(Mips3 &c, uint32_t op, uint32_t ipc) { return WBYTE(c, M_SIMM + RS32, RT32, ipc) ? R_OK : R_EXC; }
MIPS_INLINE int i_sh(Mips3 &c, uint32_t op, uint32_t ipc) { return WHALF(c, M_SIMM + RS32, RT32, ipc) ? R_OK : R_EXC; }
MIPS_INLINE int i_sw(Mips3 &c, uint32_t op, uint32_t ipc) { return WWORD(c, M_SIMM + RS32, RT32, ipc) ? R_OK : R_EXC; }
MIPS_INLINE int i_sd(Mips3 &c, uint32_t op, uint32_t ipc) { return WDOUBLE(c, M_SIMM + RS32, RT64, ipc) ? R_OK : R_EXC; }

MIPS_INLINE int i_lwl(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (~offs & 3); const uint32_t mask = 0xffffffffu << shift; uint32_t t;
	if (!RWORD_MASKED(c, offs & ~3u, t, mask >> shift, ipc)) return R_EXC;
	if (M_RT) c.r[M_RT] = int64_t(int32_t((RT32 & ~mask) | (t << shift)));
	return R_OK;
}
MIPS_INLINE int i_lwr(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (offs & 3); const uint32_t mask = 0xffffffffu >> shift; uint32_t t;
	if (!RWORD_MASKED(c, offs & ~3u, t, mask << shift, ipc)) return R_EXC;
	if (M_RT) c.r[M_RT] = int64_t(int32_t((RT32 & ~mask) | (t >> shift)));
	return R_OK;
}
MIPS_INLINE int i_ldl(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (~offs & 7); const uint64_t mask = ~0ull << shift; uint64_t t;
	if (!RDOUBLE_MASKED(c, offs & ~7u, t, mask >> shift, ipc)) return R_EXC;
	if (M_RT) c.r[M_RT] = (RT64 & ~mask) | (t << shift);
	return R_OK;
}
MIPS_INLINE int i_ldr(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (offs & 7); const uint64_t mask = ~0ull >> shift; uint64_t t;
	if (!RDOUBLE_MASKED(c, offs & ~7u, t, mask << shift, ipc)) return R_EXC;
	if (M_RT) c.r[M_RT] = (RT64 & ~mask) | (t >> shift);
	return R_OK;
}
MIPS_INLINE int i_swl(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (~offs & 3); const uint32_t mask = 0xffffffffu >> shift;
	return WWORD_MASKED(c, offs & ~3u, RT32 >> shift, mask, ipc) ? R_OK : R_EXC;
}
MIPS_INLINE int i_swr(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (offs & 3); const uint32_t mask = 0xffffffffu << shift;
	return WWORD_MASKED(c, offs & ~3u, RT32 << shift, mask, ipc) ? R_OK : R_EXC;
}
MIPS_INLINE int i_sdl(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (~offs & 7); const uint64_t mask = ~0ull >> shift;
	return WDOUBLE_MASKED(c, offs & ~7u, RT64 >> shift, mask, ipc) ? R_OK : R_EXC;
}
MIPS_INLINE int i_sdr(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t offs = M_SIMM + RS32; const int shift = 8 * (offs & 7); const uint64_t mask = ~0ull << shift;
	return WDOUBLE_MASKED(c, offs & ~7u, RT64 << shift, mask, ipc) ? R_OK : R_EXC;
}
MIPS_INLINE void m_set_link(Mips3 &c, uint32_t a)
{
	c.lladdr = a;
	c.cpr0[COP0_LLAddr] = ((c.vtlb[a >> 12] & ~0xfffu) | (a & 0xfff)) >> 4;
	c.llbit = 1;
}
MIPS_INLINE int i_ll(Mips3 &c, uint32_t op, uint32_t ipc)
{
	uint32_t t; const uint32_t a = M_SIMM + RS32;
	if (!RWORD(c, a, t, ipc)) return R_EXC;
	m_set_link(c, a);
	if (M_RT) c.r[M_RT] = int64_t(int32_t(t));
	return R_OK;
}
MIPS_INLINE int i_lld(Mips3 &c, uint32_t op, uint32_t ipc)
{
	uint64_t t; const uint32_t a = M_SIMM + RS32;
	if (!RDOUBLE(c, a, t, ipc)) return R_EXC;
	m_set_link(c, a);
	if (M_RT) c.r[M_RT] = t;
	return R_OK;
}
MIPS_INLINE int i_sc(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t a = M_SIMM + RS32;
	if (c.llbit && c.lladdr == a)
	{
		const bool stored = WWORD(c, a, RT32, ipc);
		c.llbit = 0;
		if (!stored) return R_EXC;
		if (M_RT) c.r[M_RT] = 1;
	}
	else if (M_RT) c.r[M_RT] = 0;
	return R_OK;
}
MIPS_INLINE int i_scd(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t a = M_SIMM + RS32;
	if (c.llbit && c.lladdr == a)
	{
		const bool stored = WDOUBLE(c, a, RT64, ipc);
		c.llbit = 0;
		if (!stored) return R_EXC;
		if (M_RT) c.r[M_RT] = 1;
	}
	else if (M_RT) c.r[M_RT] = 0;
	return R_OK;
}
MIPS_INLINE int i_cache(Mips3 &c, uint32_t op, uint32_t ipc) { return R_OK; }   // (no cache is modelled for the R5000, as in MAME)
MIPS_INLINE int i_pref(Mips3 &c, uint32_t op, uint32_t ipc) { return R_OK; }
MIPS_INLINE int i_invalid(Mips3 &c, uint32_t op, uint32_t ipc) { c.generate_exception(EXC_INVALIDOP, ipc); return R_EXC; }
MIPS_INLINE int i_nop_extra(Mips3 &c, uint32_t op, uint32_t ipc) { return R_OK; }   // (MAME's handle_extra_*: logged, no exception)

// ------------------------------------------------------------------ SPECIAL
MIPS_INLINE int i_sll(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RT32 << M_SHIFT)); return R_OK; }
MIPS_INLINE int i_srl(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RT32 >> M_SHIFT)); return R_OK; }
MIPS_INLINE int i_sra(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RT32) >> M_SHIFT); return R_OK; }
MIPS_INLINE int i_sllv(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RT32 << (RS32 & 31))); return R_OK; }
MIPS_INLINE int i_srlv(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RT32 >> (RS32 & 31))); return R_OK; }
MIPS_INLINE int i_srav(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RT32) >> (RS32 & 31)); return R_OK; }
MIPS_INLINE int i_movf(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD && c.cf1[(op >> 18) & 7] == ((op >> 16) & 1)) c.r[M_RD] = RS64; return R_OK; }
MIPS_INLINE int i_movz(Mips3 &c, uint32_t op, uint32_t ipc) { if (RT64 == 0) { if (M_RD) c.r[M_RD] = RS64; } return R_OK; }
MIPS_INLINE int i_movn(Mips3 &c, uint32_t op, uint32_t ipc) { if (RT64 != 0) { if (M_RD) c.r[M_RD] = RS64; } return R_OK; }
MIPS_INLINE int i_syscall(Mips3 &c, uint32_t op, uint32_t ipc) { c.generate_exception(EXC_SYSCALL, ipc); return R_EXC; }
MIPS_INLINE int i_break_(Mips3 &c, uint32_t op, uint32_t ipc) { c.generate_exception(EXC_BREAK, ipc); return R_EXC; }
MIPS_INLINE int i_sync(Mips3 &c, uint32_t op, uint32_t ipc) { return R_OK; }
MIPS_INLINE int i_mfhi(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = c.r[REG_HI]; return R_OK; }
MIPS_INLINE int i_mthi(Mips3 &c, uint32_t op, uint32_t ipc) { c.r[REG_HI] = RS64; return R_OK; }
MIPS_INLINE int i_mflo(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = c.r[REG_LO]; return R_OK; }
MIPS_INLINE int i_mtlo(Mips3 &c, uint32_t op, uint32_t ipc) { c.r[REG_LO] = RS64; return R_OK; }
MIPS_INLINE int i_dsllv(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RT64 << (RS32 & 63); return R_OK; }
MIPS_INLINE int i_dsrlv(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RT64 >> (RS32 & 63); return R_OK; }
MIPS_INLINE int i_dsrav(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(RT64) >> (RS32 & 63); return R_OK; }
MIPS_INLINE int i_mult(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const int64_t t = int64_t(int32_t(RS32)) * int64_t(int32_t(RT32));
	c.r[REG_LO] = int64_t(int32_t(t)); c.r[REG_HI] = int64_t(int32_t(uint64_t(t) >> 32)); c.icount -= 3; return R_OK;
}
MIPS_INLINE int i_multu(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint64_t t = uint64_t(RS32) * uint64_t(RT32);
	c.r[REG_LO] = int64_t(int32_t(t)); c.r[REG_HI] = int64_t(int32_t(t >> 32)); c.icount -= 3; return R_OK;
}
MIPS_INLINE int i_div(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (RS32 == 0x80000000 && RT32 == 0xffffffff) { c.r[REG_LO] = int64_t(int32_t(0x80000000)); c.r[REG_HI] = 0; }
	else if (RT32) { c.r[REG_LO] = int64_t(int32_t(RS32) / int32_t(RT32)); c.r[REG_HI] = int64_t(int32_t(RS32) % int32_t(RT32)); }
	c.icount -= 35; return R_OK;
}
MIPS_INLINE int i_divu(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (RT32) { c.r[REG_LO] = int64_t(int32_t(RS32 / RT32)); c.r[REG_HI] = int64_t(int32_t(RS32 % RT32)); }
	c.icount -= 35; return R_OK;
}
MIPS_INLINE int i_dmult(Mips3 &c, uint32_t op, uint32_t ipc)
{
#if defined(__SIZEOF_INT128__)
	const __int128 t = __int128(int64_t(RS64)) * __int128(int64_t(RT64));
	c.r[REG_LO] = uint64_t(t); c.r[REG_HI] = uint64_t(t >> 64);
#else
	int64_t hi; const int64_t lo = _mul128(int64_t(RS64), int64_t(RT64), &hi); c.r[REG_LO] = uint64_t(lo); c.r[REG_HI] = uint64_t(hi);
#endif
	c.icount -= 7; return R_OK;
}
MIPS_INLINE int i_dmultu(Mips3 &c, uint32_t op, uint32_t ipc)
{
#if defined(__SIZEOF_INT128__)
	const unsigned __int128 t = (unsigned __int128)RS64 * (unsigned __int128)RT64;
	c.r[REG_LO] = uint64_t(t); c.r[REG_HI] = uint64_t(t >> 64);
#else
	uint64_t hi; const uint64_t lo = _umul128(RS64, RT64, &hi); c.r[REG_LO] = lo; c.r[REG_HI] = hi;
#endif
	c.icount -= 7; return R_OK;
}
MIPS_INLINE int i_ddiv(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (RS64 == 0x8000000000000000ull && RT64 == ~0ull) { c.r[REG_LO] = 0x8000000000000000ull; c.r[REG_HI] = 0; }
	else if (RT64) { c.r[REG_LO] = uint64_t(int64_t(RS64) / int64_t(RT64)); c.r[REG_HI] = uint64_t(int64_t(RS64) % int64_t(RT64)); }
	c.icount -= 67; return R_OK;
}
MIPS_INLINE int i_ddivu(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (RT64) { c.r[REG_LO] = RS64 / RT64; c.r[REG_HI] = RS64 % RT64; }
	c.icount -= 67; return R_OK;
}
MIPS_INLINE int i_add(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t sum = RS32 + RT32;
	if (!((RS32 ^ RT32) >> 31) && ((RS32 ^ sum) >> 31)) { c.generate_exception(EXC_OVERFLOW, ipc); return R_EXC; }
	if (M_RD) c.r[M_RD] = int64_t(int32_t(sum));
	return R_OK;
}
MIPS_INLINE int i_addu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RS32 + RT32)); return R_OK; }
MIPS_INLINE int i_sub(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint32_t d = RS32 - RT32;
	if (((RS32 ^ RT32) >> 31) && ((RS32 ^ d) >> 31)) { c.generate_exception(EXC_OVERFLOW, ipc); return R_EXC; }
	if (M_RD) c.r[M_RD] = int64_t(int32_t(d));
	return R_OK;
}
MIPS_INLINE int i_subu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(int32_t(RS32 - RT32)); return R_OK; }
MIPS_INLINE int i_and_(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RS64 & RT64; return R_OK; }
MIPS_INLINE int i_or_(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RS64 | RT64; return R_OK; }
MIPS_INLINE int i_xor_(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RS64 ^ RT64; return R_OK; }
MIPS_INLINE int i_nor(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = ~(RS64 | RT64); return R_OK; }
MIPS_INLINE int i_slt(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(RS64) < int64_t(RT64); return R_OK; }
MIPS_INLINE int i_sltu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RS64 < RT64; return R_OK; }
MIPS_INLINE int i_dadd(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint64_t sum = RS64 + RT64;
	if (!((RS64 ^ RT64) >> 63) && ((RS64 ^ sum) >> 63)) { c.generate_exception(EXC_OVERFLOW, ipc); return R_EXC; }
	if (M_RD) c.r[M_RD] = sum;
	return R_OK;
}
MIPS_INLINE int i_daddu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RS64 + RT64; return R_OK; }
MIPS_INLINE int i_dsub(Mips3 &c, uint32_t op, uint32_t ipc)
{
	const uint64_t d = RS64 - RT64;
	if (((RS64 ^ RT64) >> 63) && ((RS64 ^ d) >> 63)) { c.generate_exception(EXC_OVERFLOW, ipc); return R_EXC; }
	if (M_RD) c.r[M_RD] = d;
	return R_OK;
}
MIPS_INLINE int i_dsubu(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RS64 - RT64; return R_OK; }
#define M_TRAP(name, cond) MIPS_INLINE int name(Mips3 &c, uint32_t op, uint32_t ipc) { if (cond) { c.generate_exception(EXC_TRAP, ipc); return R_EXC; } return R_OK; }
M_TRAP(i_tge, int64_t(RS64) >= int64_t(RT64))
M_TRAP(i_tgeu, RS64 >= RT64)
M_TRAP(i_tlt, int64_t(RS64) < int64_t(RT64))
M_TRAP(i_tltu, RS64 < RT64)
M_TRAP(i_teq, RS64 == RT64)
M_TRAP(i_tne, RS64 != RT64)
M_TRAP(i_tgei, int64_t(RS64) >= int64_t(M_SIMM))
M_TRAP(i_tgeiu, RS64 >= uint64_t(int64_t(M_SIMM)))
M_TRAP(i_tlti, int64_t(RS64) < int64_t(M_SIMM))
M_TRAP(i_tltiu, RS64 < uint64_t(int64_t(M_SIMM)))
M_TRAP(i_teqi, RS64 == uint64_t(int64_t(M_SIMM)))
M_TRAP(i_tnei, RS64 != uint64_t(int64_t(M_SIMM)))
#undef M_TRAP
MIPS_INLINE int i_dsll(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RT64 << M_SHIFT; return R_OK; }
MIPS_INLINE int i_dsrl(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RT64 >> M_SHIFT; return R_OK; }
MIPS_INLINE int i_dsra(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(RT64) >> M_SHIFT; return R_OK; }
MIPS_INLINE int i_dsll32(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RT64 << (M_SHIFT + 32); return R_OK; }
MIPS_INLINE int i_dsrl32(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = RT64 >> (M_SHIFT + 32); return R_OK; }
MIPS_INLINE int i_dsra32(Mips3 &c, uint32_t op, uint32_t ipc) { if (M_RD) c.r[M_RD] = int64_t(RT64) >> (M_SHIFT + 32); return R_OK; }

// ------------------------------------------------------------------ COP0
MIPS_INLINE bool m_cop0_usable(Mips3 &c, uint32_t ipc)
{
	if ((SRREG & SR_KSU_MASK) != SR_KSU_KERNEL && !(SRREG & SR_COP0) && !(SRREG & (SR_EXL | SR_ERL)))
	{
		c.badcop_value = 0; c.generate_exception(EXC_BADCOP, ipc); return false;
	}
	return true;
}
MIPS_INLINE int i_mfc0(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; const uint64_t v = c.get_cop0_reg(M_RD); if (M_RT) c.r[M_RT] = int64_t(int32_t(v)); return R_OK; }
MIPS_INLINE int i_dmfc0(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; const uint64_t v = c.get_cop0_reg(M_RD); if (M_RT) c.r[M_RT] = v; return R_OK; }
MIPS_INLINE int i_cfc0(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = 0; return R_OK; }
MIPS_INLINE int i_mtc0(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; return c.set_cop0_reg(M_RD, RT32, ipc) ? R_EXC : R_OK; }
MIPS_INLINE int i_dmtc0(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; return c.set_cop0_reg(M_RD, RT64, ipc) ? R_EXC : R_OK; }
MIPS_INLINE int i_ctc0(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; return R_OK; }
MIPS_INLINE int i_bc0(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (!m_cop0_usable(c, ipc)) return R_EXC;
	switch (M_RT)
	{
		case 0: return R_OK;                 // BC0F: m_cf[0][0] is never set
		case 1: return R_OK;
		case 2: return R_NULLIFY;
		case 3: return R_NULLIFY;
		default: c.generate_exception(EXC_INVALIDOP, ipc); return R_EXC;
	}
}
MIPS_INLINE int i_tlbr(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; c.tlbr(); return R_OK; }
MIPS_INLINE int i_tlbwi(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; c.tlbwi(); return R_OK; }
MIPS_INLINE int i_tlbwr(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; c.tlbwr(); return R_OK; }
MIPS_INLINE int i_tlbp(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; c.tlbp(); return R_OK; }
MIPS_INLINE int i_eret(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (!m_cop0_usable(c, ipc)) return R_EXC;
	if (SRREG & SR_ERL) { c.pc = uint32_t(c.cpr0[COP0_ErrorPC]); SRREG &= ~uint64_t(SR_ERL); }
	else { c.pc = uint32_t(c.cpr0[COP0_EPC]); SRREG &= ~uint64_t(SR_EXL); }
	c.nextpc = ~0u;
	c.update_sr();
	c.llbit = 0;
	c.checkints = true;
	// (ERET has no delay slot: the block ends here, and the interrupts are checked, as MAME's DRC does)
	return R_EXC;
}
MIPS_INLINE int i_cop0_other(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop0_usable(c, ipc)) return R_EXC; return R_OK; }

// ------------------------------------------------------------------ COP1 (FPU)
static constexpr uint8_t fcc_shift[8] = { 23, 25, 26, 27, 28, 29, 30, 31 };
MIPS_INLINE bool m_cop1_usable(Mips3 &c, uint32_t ipc)
{
	if (!(SRREG & SR_COP1)) { c.badcop_value = 1; c.generate_exception(EXC_BADCOP, ipc); return false; }
	return true;
}
MIPS_INLINE bool m_fr1(const Mips3 &c) { return (SRREG & SR_FR) != 0; }
// a 32-bit FPU register: in FR0 the even/odd halves of the even 64-bit register
MIPS_INLINE uint32_t *fw(Mips3 &c, int idx) { return m_fr1(c) ? reinterpret_cast<uint32_t *>(&c.cpr1[idx]) : reinterpret_cast<uint32_t *>(&c.cpr1[idx & 0x1e]) + (idx & 1); }
MIPS_INLINE uint64_t *fl(Mips3 &c, int idx) { return m_fr1(c) ? &c.cpr1[idx] : &c.cpr1[idx & 0x1e]; }
MIPS_INLINE float fgs(Mips3 &c, int idx) { float f; memcpy(&f, fw(c, idx), 4); return f; }
MIPS_INLINE void fss(Mips3 &c, int idx, float f) { memcpy(fw(c, idx), &f, 4); }
MIPS_INLINE double fgd(Mips3 &c, int idx) { double d; memcpy(&d, fl(c, idx), 8); return d; }
MIPS_INLINE void fsd(Mips3 &c, int idx, double d) { memcpy(fl(c, idx), &d, 8); }
MIPS_INLINE uint32_t fgw(Mips3 &c, int idx) { return *fw(c, idx); }
MIPS_INLINE void fsw(Mips3 &c, int idx, uint32_t v) { *fw(c, idx) = v; }
MIPS_INLINE uint64_t fgl(Mips3 &c, int idx) { return *fl(c, idx); }
MIPS_INLINE void fsl(Mips3 &c, int idx, uint64_t v) { *fl(c, idx) = v; }

MIPS_INLINE int i_mfc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = int64_t(int32_t(fgw(c, M_RD))); return R_OK; }
MIPS_INLINE int i_dmfc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = fgl(c, M_RD); return R_OK; }
MIPS_INLINE int i_cfc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; if (M_RT) c.r[M_RT] = int64_t(int32_t(c.get_cop1_creg(M_RD))); return R_OK; }
MIPS_INLINE int i_mtc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; fsw(c, M_RD, RT32); return R_OK; }
MIPS_INLINE int i_dmtc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; fsl(c, M_RD, RT64); return R_OK; }
MIPS_INLINE int i_ctc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; c.set_cop1_creg(M_RD, RT32); return R_OK; }
MIPS_INLINE int i_bc1(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (!m_cop1_usable(c, ipc)) return R_EXC;
	const bool f = c.cf1[(op >> 18) & 7] != 0;
	switch ((op >> 16) & 3)
	{
		case 0: return br(c, !f, op, ipc);
		case 1: return br(c, f, op, ipc);
		case 2: return brl(c, !f, op, ipc);
		default: return brl(c, f, op, ipc);
	}
}

MIPS_INLINE double m_round_half_away(double t) { return (t < 0) ? std::ceil(t - 0.5) : std::floor(t + 0.5); }
MIPS_INLINE double m_trunc(double t) { return (t < 0) ? std::ceil(t) : std::floor(t); }

// the arithmetic of COP1 (fmt S or D in bit 21; W / L for the conversions), as MAME's handle_cop1_fr0 / fr1
MIPS_INLINE int i_cop1_arith(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (!m_cop1_usable(c, ipc)) return R_EXC;
	const bool single = ((op >> 21) & 1) == 0;   // IS_SINGLE: fmt 16 (S) or 20 (W)
	const bool integral = ((op >> 21) & 31) >= 20;
	const int fs = M_FS, ft = M_FT, fd = M_FD;
	switch (op & 0x3f)
	{
		case 0x00: if (single) fss(c, fd, fgs(c, fs) + fgs(c, ft)); else fsd(c, fd, fgd(c, fs) + fgd(c, ft)); break;
		case 0x01: if (single) fss(c, fd, fgs(c, fs) - fgs(c, ft)); else fsd(c, fd, fgd(c, fs) - fgd(c, ft)); break;
		case 0x02: if (single) fss(c, fd, fgs(c, fs) * fgs(c, ft)); else fsd(c, fd, fgd(c, fs) * fgd(c, ft)); break;
		case 0x03:
			if (single)
			{
				if (fgw(c, ft) == 0 && (c.ccr1[31] & (1u << (7 + 3)))) { c.ccr1[31] |= (1u << (2 + 3)) | (1u << (12 + 3)); c.generate_exception(EXC_FPE, ipc); return R_EXC; }
				fss(c, fd, fgs(c, fs) / fgs(c, ft));
			}
			else
			{
				if (fgl(c, ft) == 0 && (c.ccr1[31] & (1u << (7 + 3)))) { c.ccr1[31] |= (1u << (2 + 3)) | (1u << (12 + 3)); c.generate_exception(EXC_FPE, ipc); return R_EXC; }
				fsd(c, fd, fgd(c, fs) / fgd(c, ft));
			}
			break;
		case 0x04: if (single) fss(c, fd, std::sqrt(fgs(c, fs))); else fsd(c, fd, std::sqrt(fgd(c, fs))); break;
		case 0x05: if (single) fss(c, fd, std::fabs(fgs(c, fs))); else fsd(c, fd, std::fabs(fgd(c, fs))); break;
		case 0x06: if (single) fss(c, fd, fgs(c, fs)); else fsd(c, fd, fgd(c, fs)); break;
		case 0x07: if (single) fss(c, fd, -fgs(c, fs)); else fsd(c, fd, -fgd(c, fs)); break;
		case 0x08: fsl(c, fd, uint64_t(int64_t(m_round_half_away(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x09: fsl(c, fd, uint64_t(int64_t(m_trunc(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x0a: fsl(c, fd, uint64_t(int64_t(std::ceil(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x0b: fsl(c, fd, uint64_t(int64_t(std::floor(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x0c: fsw(c, fd, uint32_t(int32_t(m_round_half_away(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x0d: fsw(c, fd, uint32_t(int32_t(m_trunc(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x0e: fsw(c, fd, uint32_t(int32_t(std::ceil(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x0f: fsw(c, fd, uint32_t(int32_t(std::floor(single ? double(fgs(c, fs)) : fgd(c, fs))))); break;
		case 0x11:
			if (c.cf1[(op >> 18) & 7] == ((op >> 16) & 1)) { if (single) fss(c, fd, fgs(c, fs)); else fsd(c, fd, fgd(c, fs)); }
			break;
		case 0x12: if (RT64 == 0) { if (single) fss(c, fd, fgs(c, fs)); else fsd(c, fd, fgd(c, fs)); } break;
		case 0x13: if (RT64 != 0) { if (single) fss(c, fd, fgs(c, fs)); else fsd(c, fd, fgd(c, fs)); } break;
		case 0x15: if (single) fss(c, fd, 1.0f / fgs(c, fs)); else fsd(c, fd, 1.0 / fgd(c, fs)); break;
		case 0x16: if (single) fss(c, fd, float(1.0f / std::sqrt(fgs(c, fs)))); else fsd(c, fd, 1.0 / std::sqrt(fgd(c, fs))); break;
		case 0x20:
			if (integral) { if (single) fss(c, fd, float(int32_t(fgw(c, fs)))); else fss(c, fd, float(int64_t(fgl(c, fs)))); }
			else fss(c, fd, float(fgd(c, fs)));
			break;
		case 0x21:
			if (integral) { if (single) fsd(c, fd, double(int32_t(fgw(c, fs)))); else fsd(c, fd, double(int64_t(fgl(c, fs)))); }
			else fsd(c, fd, double(fgs(c, fs)));
			break;
		case 0x24: if (single) fsw(c, fd, uint32_t(int32_t(fgs(c, fs)))); else fsw(c, fd, uint32_t(int32_t(fgd(c, fs)))); break;
		case 0x25: if (single) fsl(c, fd, uint64_t(int64_t(fgs(c, fs)))); else fsl(c, fd, uint64_t(int64_t(fgd(c, fs)))); break;
		case 0x30: case 0x38: case 0x31: case 0x39: c.cf1[(op >> 8) & 7] = 0; break;
		case 0x32: case 0x3a: case 0x33: case 0x3b: c.cf1[(op >> 8) & 7] = single ? (fgs(c, fs) == fgs(c, ft)) : (fgd(c, fs) == fgd(c, ft)); break;
		case 0x34: case 0x3c: case 0x35: case 0x3d: c.cf1[(op >> 8) & 7] = single ? (fgs(c, fs) < fgs(c, ft)) : (fgd(c, fs) < fgd(c, ft)); break;
		case 0x36: case 0x3e: case 0x37: case 0x3f: c.cf1[(op >> 8) & 7] = single ? (fgs(c, fs) <= fgs(c, ft)) : (fgd(c, fs) <= fgd(c, ft)); break;
		default: break;   // (MAME: handle_extra_cop1, logged)
	}
	return R_OK;
}

// COP1X (MIPS IV)
MIPS_INLINE int i_cop1x(Mips3 &c, uint32_t op, uint32_t ipc)
{
	if (!m_cop1_usable(c, ipc)) return R_EXC;
	uint32_t t; uint64_t t64;
	const int fs = M_FS, ft = M_FT, fd = M_FD, fr = M_FR;
	switch (op & 0x3f)
	{
		case 0x00: if (!RWORD(c, RS32 + RT32, t, ipc)) return R_EXC; fsw(c, fd, t); break;
		case 0x01: if (!RDOUBLE(c, RS32 + RT32, t64, ipc)) return R_EXC; fsl(c, fd, t64); break;
		case 0x08: if (!WWORD(c, RS32 + RT32, fgw(c, fs), ipc)) return R_EXC; break;
		case 0x09: if (!WDOUBLE(c, RS32 + RT32, fgl(c, fs), ipc)) return R_EXC; break;
		case 0x0f: break;
		case 0x20: fss(c, fd, fgs(c, fs) * fgs(c, ft) + fgs(c, fr)); break;
		case 0x21: fsd(c, fd, fgd(c, fs) * fgd(c, ft) + fgd(c, fr)); break;
		case 0x28: fss(c, fd, fgs(c, fs) * fgs(c, ft) - fgs(c, fr)); break;
		case 0x29: fsd(c, fd, fgd(c, fs) * fgd(c, ft) - fgd(c, fr)); break;
		case 0x30: fss(c, fd, -(fgs(c, fs) * fgs(c, ft) + fgs(c, fr))); break;
		case 0x31: fsd(c, fd, -(fgd(c, fs) * fgd(c, ft) + fgd(c, fr))); break;
		case 0x38: fss(c, fd, -(fgs(c, fs) * fgs(c, ft) - fgs(c, fr))); break;
		case 0x39: fsd(c, fd, -(fgd(c, fs) * fgd(c, ft) - fgd(c, fr))); break;
		default: break;
	}
	return R_OK;
}
MIPS_INLINE int i_lwc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; uint32_t t; if (!RWORD(c, M_SIMM + RS32, t, ipc)) return R_EXC; fsw(c, M_RT, t); return R_OK; }
MIPS_INLINE int i_ldc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; uint64_t t; if (!RDOUBLE(c, M_SIMM + RS32, t, ipc)) return R_EXC; fsl(c, M_RT, t); return R_OK; }
MIPS_INLINE int i_swc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; return WWORD(c, M_SIMM + RS32, fgw(c, M_RT), ipc) ? R_OK : R_EXC; }
MIPS_INLINE int i_sdc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; return WDOUBLE(c, M_SIMM + RS32, fgl(c, M_RT), ipc) ? R_OK : R_EXC; }
// ------------------------------------------------------------------ memory, the recompiled blocks' short way
// The loads and stores of a recompiled block where nothing but plain memory is expected (mips3_recomp.cpp): one table
// (Mips3::vr / vw) instead of the address check, vtlb and rfast / wfast, and no way round inside the block - an access
// that is not plain memory (a device, a page with recompiled code, no mapping, a misaligned address, user mode) does
// nothing and returns R_SLOW; the block leaves there and the run loop runs the instruction with the handlers above
// (Mips3::resume). So the block's code has no call in it that could change the registers behind the compiler's back, and
// the compiler keeps them in the host's.
// (a 32-bit store's own type: a store through it is known not to touch the core's 64-bit registers, where a memcpy's
//  could. Every other access of guest memory is a memcpy or a byte, which such a store is ordered against.)
#pragma pack(push, 1)
struct GuestWord { uint32_t v; };
#pragma pack(pop)
namespace fast {
MIPS_INLINE bool rd8(Mips3 &c, uint32_t a, uint32_t &v) { const uintptr_t b = c.vr[a >> 12]; if (!b) return false; v = *reinterpret_cast<const uint8_t *>(b + a); return true; }
MIPS_INLINE bool rd16(Mips3 &c, uint32_t a, uint32_t &v) { const uintptr_t b = c.vr[a >> 12]; if (!b || (a & 1)) return false; uint16_t t; memcpy(&t, reinterpret_cast<const void *>(b + a), 2); v = t; return true; }
MIPS_INLINE bool rd32(Mips3 &c, uint32_t a, uint32_t &v) { const uintptr_t b = c.vr[a >> 12]; if (!b || (a & 3)) return false; memcpy(&v, reinterpret_cast<const void *>(b + a), 4); return true; }
MIPS_INLINE bool rd64(Mips3 &c, uint32_t a, uint64_t &v) { const uintptr_t b = c.vr[a >> 12]; if (!b || (a & 7)) return false; memcpy(&v, reinterpret_cast<const void *>(b + a), 8); return true; }
MIPS_INLINE bool wr8(Mips3 &c, uint32_t a, uint32_t d) { const uintptr_t b = c.vw[a >> 12]; if (!b) return false; *reinterpret_cast<uint8_t *>(b + a) = uint8_t(d); return true; }
MIPS_INLINE bool wr16(Mips3 &c, uint32_t a, uint32_t d) { const uintptr_t b = c.vw[a >> 12]; if (!b || (a & 1)) return false; const uint16_t t = uint16_t(d); memcpy(reinterpret_cast<void *>(b + a), &t, 2); return true; }
MIPS_INLINE bool wr32(Mips3 &c, uint32_t a, uint32_t d) { const uintptr_t b = c.vw[a >> 12]; if (!b || (a & 3)) return false; reinterpret_cast<GuestWord *>(b + a)->v = d; return true; }
MIPS_INLINE bool wr64(Mips3 &c, uint32_t a, uint64_t d) { const uintptr_t b = c.vw[a >> 12]; if (!b || (a & 7)) return false; memcpy(reinterpret_cast<void *>(b + a), &d, 8); return true; }

MIPS_INLINE int i_lb(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!rd8(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = int64_t(int8_t(t)); return R_OK; }
MIPS_INLINE int i_lh(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!rd16(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = int64_t(int16_t(t)); return R_OK; }
MIPS_INLINE int i_lw(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!rd32(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = int64_t(int32_t(t)); return R_OK; }
MIPS_INLINE int i_lbu(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!rd8(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = uint8_t(t); return R_OK; }
MIPS_INLINE int i_lhu(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!rd16(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = uint16_t(t); return R_OK; }
MIPS_INLINE int i_lwu(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; if (!rd32(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = t; return R_OK; }
MIPS_INLINE int i_ld(Mips3 &c, uint32_t op, uint32_t ipc) { uint64_t t; if (!rd64(c, M_SIMM + RS32, t)) return R_SLOW; if (M_RT) c.r[M_RT] = t; return R_OK; }
MIPS_INLINE int i_sb(Mips3 &c, uint32_t op, uint32_t ipc) { return wr8(c, M_SIMM + RS32, RT32) ? R_OK : R_SLOW; }
MIPS_INLINE int i_sh(Mips3 &c, uint32_t op, uint32_t ipc) { return wr16(c, M_SIMM + RS32, RT32) ? R_OK : R_SLOW; }
MIPS_INLINE int i_sw(Mips3 &c, uint32_t op, uint32_t ipc) { return wr32(c, M_SIMM + RS32, RT32) ? R_OK : R_SLOW; }
MIPS_INLINE int i_sd(Mips3 &c, uint32_t op, uint32_t ipc) { return wr64(c, M_SIMM + RS32, RT64) ? R_OK : R_SLOW; }
MIPS_INLINE int i_lwc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; uint32_t t; if (!rd32(c, M_SIMM + RS32, t)) return R_SLOW; fsw(c, M_RT, t); return R_OK; }
MIPS_INLINE int i_ldc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; uint64_t t; if (!rd64(c, M_SIMM + RS32, t)) return R_SLOW; fsl(c, M_RT, t); return R_OK; }
MIPS_INLINE int i_swc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; return wr32(c, M_SIMM + RS32, fgw(c, M_RT)) ? R_OK : R_SLOW; }
MIPS_INLINE int i_sdc1(Mips3 &c, uint32_t op, uint32_t ipc) { if (!m_cop1_usable(c, ipc)) return R_EXC; return wr64(c, M_SIMM + RS32, fgl(c, M_RT)) ? R_OK : R_SLOW; }
} // namespace fast

// COP2 is absent: MAME's mips3 COP2 accesses read and write a register file nobody uses; the loads still access memory
MIPS_INLINE int i_lwc2(Mips3 &c, uint32_t op, uint32_t ipc) { uint32_t t; return RWORD(c, M_SIMM + RS32, t, ipc) ? R_OK : R_EXC; }
MIPS_INLINE int i_swc2(Mips3 &c, uint32_t op, uint32_t ipc) { return WWORD(c, M_SIMM + RS32, 0, ipc) ? R_OK : R_EXC; }

// ------------------------------------------------------------------ decoding
// every handler, by name: X(name)
#define MIPS_HANDLERS(X) \
	X(invalid) X(nop_extra) X(j) X(jal) X(beq) X(bne) X(blez) X(bgtz) X(beql) X(bnel) X(blezl) X(bgtzl) X(bltz) X(bgez) X(bltzl) X(bgezl) \
	X(bltzal) X(bgezal) X(bltzall) X(bgezall) X(jr) X(jalr) X(addi) X(addiu) X(slti) X(sltiu) X(andi) X(ori) X(xori) X(lui) X(daddi) X(daddiu) \
	X(lb) X(lh) X(lw) X(lbu) X(lhu) X(lwu) X(ld) X(sb) X(sh) X(sw) X(sd) X(lwl) X(lwr) X(ldl) X(ldr) X(swl) X(swr) X(sdl) X(sdr) \
	X(ll) X(lld) X(sc) X(scd) X(cache) X(pref) X(sll) X(srl) X(sra) X(sllv) X(srlv) X(srav) X(movf) X(movz) X(movn) X(syscall) X(break_) X(sync) \
	X(mfhi) X(mthi) X(mflo) X(mtlo) X(dsllv) X(dsrlv) X(dsrav) X(mult) X(multu) X(div) X(divu) X(dmult) X(dmultu) X(ddiv) X(ddivu) \
	X(add) X(addu) X(sub) X(subu) X(and_) X(or_) X(xor_) X(nor) X(slt) X(sltu) X(dadd) X(daddu) X(dsub) X(dsubu) \
	X(tge) X(tgeu) X(tlt) X(tltu) X(teq) X(tne) X(tgei) X(tgeiu) X(tlti) X(tltiu) X(teqi) X(tnei) \
	X(dsll) X(dsrl) X(dsra) X(dsll32) X(dsrl32) X(dsra32) \
	X(mfc0) X(dmfc0) X(cfc0) X(mtc0) X(dmtc0) X(ctc0) X(bc0) X(tlbr) X(tlbwi) X(tlbwr) X(tlbp) X(eret) X(cop0_other) \
	X(mfc1) X(dmfc1) X(cfc1) X(mtc1) X(dmtc1) X(ctc1) X(bc1) X(cop1_arith) X(cop1x) X(lwc1) X(ldc1) X(swc1) X(sdc1) X(lwc2) X(swc2)

enum class Op : uint16_t {
#define MIPS_ENUM(n) n,
	MIPS_HANDLERS(MIPS_ENUM)
#undef MIPS_ENUM
	count
};

inline Op decode(uint32_t op)
{
	switch (op >> 26)
	{
		case 0x00:
			switch (op & 63)
			{
				case 0x00: return Op::sll; case 0x01: return Op::movf; case 0x02: return Op::srl; case 0x03: return Op::sra;
				case 0x04: return Op::sllv; case 0x06: return Op::srlv; case 0x07: return Op::srav;
				case 0x08: return Op::jr; case 0x09: return Op::jalr; case 0x0a: return Op::movz; case 0x0b: return Op::movn;
				case 0x0c: return Op::syscall; case 0x0d: return Op::break_; case 0x0f: return Op::sync;
				case 0x10: return Op::mfhi; case 0x11: return Op::mthi; case 0x12: return Op::mflo; case 0x13: return Op::mtlo;
				case 0x14: return Op::dsllv; case 0x16: return Op::dsrlv; case 0x17: return Op::dsrav;
				case 0x18: return Op::mult; case 0x19: return Op::multu; case 0x1a: return Op::div; case 0x1b: return Op::divu;
				case 0x1c: return Op::dmult; case 0x1d: return Op::dmultu; case 0x1e: return Op::ddiv; case 0x1f: return Op::ddivu;
				case 0x20: return Op::add; case 0x21: return Op::addu; case 0x22: return Op::sub; case 0x23: return Op::subu;
				case 0x24: return Op::and_; case 0x25: return Op::or_; case 0x26: return Op::xor_; case 0x27: return Op::nor;
				case 0x2a: return Op::slt; case 0x2b: return Op::sltu; case 0x2c: return Op::dadd; case 0x2d: return Op::daddu;
				case 0x2e: return Op::dsub; case 0x2f: return Op::dsubu;
				case 0x30: return Op::tge; case 0x31: return Op::tgeu; case 0x32: return Op::tlt; case 0x33: return Op::tltu;
				case 0x34: return Op::teq; case 0x36: return Op::tne;
				case 0x38: return Op::dsll; case 0x3a: return Op::dsrl; case 0x3b: return Op::dsra;
				case 0x3c: return Op::dsll32; case 0x3e: return Op::dsrl32; case 0x3f: return Op::dsra32;
				default: return Op::nop_extra;
			}
		case 0x01:
			switch ((op >> 16) & 31)
			{
				case 0x00: return Op::bltz; case 0x01: return Op::bgez; case 0x02: return Op::bltzl; case 0x03: return Op::bgezl;
				case 0x08: return Op::tgei; case 0x09: return Op::tgeiu; case 0x0a: return Op::tlti; case 0x0b: return Op::tltiu;
				case 0x0c: return Op::teqi; case 0x0e: return Op::tnei;
				case 0x10: return Op::bltzal; case 0x11: return Op::bgezal; case 0x12: return Op::bltzall; case 0x13: return Op::bgezall;
				default: return Op::nop_extra;
			}
		case 0x02: return Op::j; case 0x03: return Op::jal; case 0x04: return Op::beq; case 0x05: return Op::bne;
		case 0x06: return Op::blez; case 0x07: return Op::bgtz; case 0x08: return Op::addi; case 0x09: return Op::addiu;
		case 0x0a: return Op::slti; case 0x0b: return Op::sltiu; case 0x0c: return Op::andi; case 0x0d: return Op::ori;
		case 0x0e: return Op::xori; case 0x0f: return Op::lui;
		case 0x10:
			switch ((op >> 21) & 31)
			{
				case 0x00: return Op::mfc0; case 0x01: return Op::dmfc0; case 0x02: return Op::cfc0;
				case 0x04: return Op::mtc0; case 0x05: return Op::dmtc0; case 0x06: return Op::ctc0; case 0x08: return Op::bc0;
				default:
					if ((op >> 21) & 0x10)
						switch (op & 0x3f)
						{
							case 0x01: return Op::tlbr; case 0x02: return Op::tlbwi; case 0x06: return Op::tlbwr; case 0x08: return Op::tlbp;
							case 0x10: return Op::invalid; case 0x18: return Op::eret; default: return Op::cop0_other;
						}
					return Op::invalid;
			}
		case 0x11:
			switch ((op >> 21) & 31)
			{
				case 0x00: return Op::mfc1; case 0x01: return Op::dmfc1; case 0x02: return Op::cfc1;
				case 0x04: return Op::mtc1; case 0x05: return Op::dmtc1; case 0x06: return Op::ctc1; case 0x08: return Op::bc1;
				default: return Op::cop1_arith;
			}
		case 0x12: return Op::nop_extra;   // COP2: nothing on this board
		case 0x13: return Op::cop1x;
		case 0x14: return Op::beql; case 0x15: return Op::bnel; case 0x16: return Op::blezl; case 0x17: return Op::bgtzl;
		case 0x18: return Op::daddi; case 0x19: return Op::daddiu; case 0x1a: return Op::ldl; case 0x1b: return Op::ldr;
		case 0x1c: return Op::nop_extra;   // (IDT opcodes: not on the R5000)
		case 0x20: return Op::lb; case 0x21: return Op::lh; case 0x22: return Op::lwl; case 0x23: return Op::lw;
		case 0x24: return Op::lbu; case 0x25: return Op::lhu; case 0x26: return Op::lwr; case 0x27: return Op::lwu;
		case 0x28: return Op::sb; case 0x29: return Op::sh; case 0x2a: return Op::swl; case 0x2b: return Op::sw;
		case 0x2c: return Op::sdl; case 0x2d: return Op::sdr; case 0x2e: return Op::swr; case 0x2f: return Op::cache;
		case 0x30: return Op::ll; case 0x31: return Op::lwc1; case 0x32: return Op::lwc2; case 0x33: return Op::pref;
		case 0x34: return Op::lld; case 0x35: return Op::ldc1; case 0x36: return Op::nop_extra; case 0x37: return Op::ld;
		case 0x38: return Op::sc; case 0x39: return Op::swc1; case 0x3a: return Op::swc2; case 0x3b: return Op::invalid;
		case 0x3c: return Op::scd; case 0x3d: return Op::sdc1; case 0x3e: return Op::nop_extra; case 0x3f: return Op::sd;
		default: return Op::nop_extra;
	}
}

// what kind of instruction ends a block, for the block finder and the recompiler
enum class Flow { none, branch, branch_likely, jump, jump_reg, eret, exception };
inline Flow flow_of(uint32_t op)
{
	switch (decode(op))
	{
		case Op::beq: case Op::bne: case Op::blez: case Op::bgtz: case Op::bltz: case Op::bgez: case Op::bltzal: case Op::bgezal: return Flow::branch;
		case Op::beql: case Op::bnel: case Op::blezl: case Op::bgtzl: case Op::bltzl: case Op::bgezl: case Op::bltzall: case Op::bgezall: return Flow::branch_likely;
		case Op::bc1: return ((op >> 17) & 1) ? Flow::branch_likely : Flow::branch;
		case Op::bc0: return ((op >> 17) & 1) ? Flow::branch_likely : Flow::branch;
		case Op::j: case Op::jal: return Flow::jump;
		case Op::jr: case Op::jalr: return Flow::jump_reg;
		case Op::eret: return Flow::eret;
		case Op::syscall: case Op::break_: return Flow::exception;
		default: return Flow::none;
	}
}

const char *handler_name(Op o);

} // namespace mips
