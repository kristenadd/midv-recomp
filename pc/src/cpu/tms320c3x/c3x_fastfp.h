// The TMS320C3x's floating point add, subtract and multiply for a small 32-bit processor (C3X_FAST_FP: the recompiled
// Cruis'n Exotica on the cabinet's Cortex-A53, where they are a large part of the main CPU's time): the usual case in few
// instructions, in halves of 32 bits; everything else - 0 - x, a zero result of others, overflow, underflow,
// operands far apart - returns false and is left to the handlers' own way (320c3x_ops.ipp), which is the
// reference. The results are the same to the bit (tools/recomp/fastfp_test.cpp).
//
// A number: exponent -128..127 (-128 is zero), mantissa 1.31 with the sign in place of the implied one.
#pragma once

#include <cstdint>

namespace c3x_fastfp {

// the sum hi:lo of two mantissas in 2.31, exponent e -> the number; false: not a usual case
inline __attribute__((always_inline)) bool pack(uint32_t lo, int32_t hi, int e, int32_t &m, int &x)
{
	const int32_t r = int32_t(lo ^ 0x80000000u);
	if (hi == (r >> 31)) { m = r; x = e; return true; }                 // -2.0 <= it < -1.0 or 1.0 <= it < 2.0
	if (hi == 0 || hi == -1)                                            // between -1.0 and 1.0: to the left
	{
		const uint32_t v = lo ^ uint32_t(hi);
		if (v == 0) return false;                                       // (nothing left, or the last bit of a negative one)
		const int n = __builtin_clz(v);
		m = int32_t((lo << n) ^ 0x80000000u);
		x = e - n;
		return x > -128;
	}
	if (e >= 127) return false;
	m = int32_t(((lo >> 1) | (uint32_t(hi) << 31)) ^ 0x80000000u);
	x = e + 1;
	return true;
}

template <bool Sub>
inline __attribute__((always_inline)) bool add(int32_t am, int ae, int32_t bm, int be, int32_t &m, int &x)
{
	if (!Sub && ae == -128) { m = bm; x = be; return true; }            // (zero and a number, in the handlers' order)
	if (be == -128) { m = am; x = ae; return true; }
	if (Sub && ae == -128) return false;
	uint32_t al = uint32_t(am) ^ 0x80000000u, bl = uint32_t(bm) ^ 0x80000000u;
	const int32_t ah = am >> 31, bh = bm >> 31;
	int e = be, n = be - ae;
	if (n < 0) { n = -n; e = ae; if (n > 31) return false; bl = (bl >> n) | ((uint32_t(bh) << 1) << (31 - n)); }
	else { if (n > 31) return false; al = (al >> n) | ((uint32_t(ah) << 1) << (31 - n)); }
	const uint64_t a = uint64_t(uint32_t(ah)) << 32 | al, b = uint64_t(uint32_t(bh)) << 32 | bl, s = Sub ? a - b : a + b;
	return pack(uint32_t(s), int32_t(s >> 32), e, m, x);
}

inline __attribute__((always_inline)) bool mul(int32_t am, int ae, int32_t bm, int be, int32_t &m, int &x)
{
	if (ae == -128 || be == -128) { m = 0; x = -128; return true; }
	const int64_t p = int64_t((am >> 8) ^ 0x800000) * int64_t((bm >> 8) ^ 0x800000);
	const int32_t ph = int32_t(p >> 32), hi = ph >> 15;
	const uint32_t lo = uint32_t(p) >> 15 | uint32_t(ph) << 17;
	if (hi == 2) return false;                                          // (-2.0 x -2.0)
	return pack(lo, hi, ae + be, m, x) && x > -128 && x <= 127;
}

} // namespace c3x_fastfp
