// The fast floating point (src/cpu/tms320c3x/c3x_fastfp.h) against the handlers' own, whose text is taken from
// 320c3x_ops.ipp by the command below, on edge cases and random numbers.
//   python3 -c "import re;s=open('src/cpu/tms320c3x/320c3x_ops.ipp').read();print('\n'.join(re.findall(r'void tms320c3x_device::(?:negf|C3X_FP\(\w+\))\(tmsreg &dst, tmsreg &src.*?\n}\n',s,re.S)))" > ref.inc
//   c++ -O2 -std=c++20 -I. -Isrc/cpu/tms320c3x -o fastfp_test tools/recomp/fastfp_test.cpp && ./fastfp_test
#include <bit>
#include <cstdio>
#include <cstdlib>
#include "c3x_fastfp.h"
enum { TMR_ST, ZFLAG = 4, NFLAG = 8, VFLAG = 2, UFFLAG = 16, LVFLAG = 32, LUFFLAG = 64 };
struct tmsreg
{
	uint32_t i32[2];
	int32_t mantissa() const { return i32[0]; }
	int8_t exponent() const { return i32[1]; }
	void set_mantissa(int32_t m) { i32[0] = m; }
	void set_exponent(int8_t e) { i32[1] = e; }
};
struct tms320c3x_device
{
	uint32_t st;
	void negf(tmsreg &, tmsreg &);
	void addf(tmsreg &, tmsreg &, tmsreg &);
	void subf(tmsreg &, tmsreg &, tmsreg &);
	void mpyf(tmsreg &, tmsreg &, tmsreg &);
};
#define IREG(x) st
#define CLR_NZVUF() (st &= ~(NFLAG | ZFLAG | VFLAG | UFFLAG))
#define OR_NZF(r) (st |= ((r.mantissa() >> 28) & NFLAG) | ((r.exponent() == -128) << 2))
#define C3X_FP(n) n
#include "ref.inc"

static uint64_t s = 88172645463325252ull;
static uint32_t rnd() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return uint32_t(s >> 16); }
static uint64_t cases, usual;
static void check(int op, tmsreg a, tmsreg b)
{
	tms320c3x_device c; const uint32_t st = rnd() & 0x7f; c.st = st;
	tmsreg d{}, a2 = a, b2 = b;
	if (op == 0) c.addf(d, a2, b2); else if (op == 1) c.subf(d, a2, b2); else c.mpyf(d, a2, b2);
	int32_t m; int x;
	const bool ok = op == 0 ? c3x_fastfp::add<false>(a.mantissa(), a.exponent(), b.mantissa(), b.exponent(), m, x)
		: op == 1 ? c3x_fastfp::add<true>(a.mantissa(), a.exponent(), b.mantissa(), b.exponent(), m, x)
		: c3x_fastfp::mul(a.mantissa(), a.exponent(), b.mantissa(), b.exponent(), m, x);
	cases++;
	if (!ok) return;
	usual++;
	const uint32_t f = (st & ~uint32_t(NFLAG | ZFLAG | VFLAG | UFFLAG)) | ((uint32_t(m) >> 28) & NFLAG) | (uint32_t(x == -128) << 2);
	if (d.mantissa() == m && d.i32[1] == uint32_t(int32_t(int8_t(x))) && c.st == f && x == int8_t(x)) return;
	std::printf("op %d: %08x %d, %08x %d: %08x %d %02x, not %08x %d %02x\n", op, a.i32[0], a.exponent(), b.i32[0], b.exponent(), m, x, f, d.i32[0], d.exponent(), c.st);
	std::exit(1);
}
int main()
{
	const uint32_t ms[] = { 0, 1, 0xff, 0x100, 0x3fffffff, 0x40000000, 0x7fffff00, 0x7fffffff, 0x80000000, 0x80000001, 0x80000100, 0xbfffffff, 0xc0000000, 0xffffff00, 0xffffffff };
	for (int op = 0; op < 3; op++)
	{
		for (uint32_t am : ms) for (uint32_t bm : ms) for (int ae = -128; ae < 128; ae++) for (int be = -128; be < 128; be++)
			check(op, { { am, uint32_t(ae) } }, { { bm, uint32_t(be) } });
		for (int i = 0; i < 100000000; i++)
		{
			const uint32_t r = rnd(); const int ae = int8_t(r), be = (r & 0x10000) ? int8_t(r >> 8) : int8_t(ae + int((r >> 8) % 70) - 35);
			tmsreg a{ { rnd(), uint32_t(ae) } }, b{ { rnd(), uint32_t(be) } };
			if (r & 0x20000) a.i32[0] &= 0xffffff00; if (r & 0x40000) b.i32[0] &= 0xffffff00;
			check(op, a, b);
		}
	}
	std::printf("%llu cases the same, %llu of them the fast way\n", (unsigned long long)cases, (unsigned long long)usual);
}
