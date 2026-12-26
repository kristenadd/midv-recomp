// A plain interpreter for the board's processor, for checking the ported functions against the program they came from.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct Mips
{
	uint8_t *ram; uint64_t r[32] = {}, hi = 0, lo = 0; uint64_t f[32] = {}; uint32_t pc = 0; bool cc[8] = {}; uint64_t count = 0;
	bool (*hook)(Mips &) = nullptr;                                // at every jump's target: true: done, go on at ra
	uint32_t watch = 0;                                            // a store here is printed
	template <class T> T ld(uint32_t a) { T v; std::memcpy(&v, ram + (a & 0x7fffff), sizeof v); return v; }
	template <class T> void st(uint32_t a, T v) { if (a >= 0xa0800000u) return; if (watch && (a & ~3u) == watch) std::fprintf(stderr, "store %08x = %llx at %08x\n", a, (unsigned long long)v, pc); std::memcpy(ram + (a & 0x7fffff), &v, sizeof v); }
	float s(int n) { float v; std::memcpy(&v, &f[n], 4); return v; }
	void s(int n, float v) { uint32_t w; std::memcpy(&w, &v, 4); f[n] = w; }
	double d(int n) { double x; std::memcpy(&x, &f[n], 8); return x; }
	void d(int n, double x) { std::memcpy(&f[n], &x, 8); }
	void w(int n, uint64_t v) { if (n) r[n] = v; }
	void w32(int n, uint32_t v) { if (n) r[n] = uint64_t(int64_t(int32_t(v))); }
	[[noreturn]] void bad(uint32_t o) { std::fprintf(stderr, "mips: %08x at %08x\n", o, pc); std::abort(); }

	// runs until the function that begins at `at` returns
	void run(uint32_t at, uint64_t limit = ~0ull)
	{
		const uint32_t stop = 0xdeadbee0; w32(31, stop); pc = at; const uint64_t end = limit == ~0ull ? limit : count + limit;
		if (hook && hook(*this)) return;
		while (pc != stop) { if (count > end) { std::fprintf(stderr, "mips: too long at %08x\n", pc); return; } step(); }
	}
	void jump(uint32_t to) { pc = to; if (hook && hook(*this)) pc = uint32_t(r[31]); }
	void step()
	{
		const uint32_t o = ld<uint32_t>(pc); uint32_t to = 0; bool taken = false, likely = false, branch = false, reg = false;
		const int op = o >> 26, rs = o >> 21 & 31, rt = o >> 16 & 31, rd = o >> 11 & 31, sa = o >> 6 & 31, fn = o & 63;
		const int32_t im = int16_t(o); const uint32_t bt = pc + 4 + uint32_t(im) * 4;
		count++;
		auto br = [&](bool c, bool l) { branch = true; taken = c; likely = l; to = bt; };
		switch (op)
		{
		case 0:
			switch (fn)
			{
			case 0x08: branch = taken = reg = true; to = uint32_t(r[rs]); break;
			case 0x09: branch = taken = reg = true; to = uint32_t(r[rs]); w32(rd, pc + 8); break;
			default: special(o, rs, rt, rd, sa, fn);
			}
			break;
		case 1:
		{
			const int64_t v = int64_t(r[rs]);
			if (rt & 16) w32(31, pc + 8);
			br((rt & 1) ? v >= 0 : v < 0, (rt & 2) != 0); break;
		}
		case 2: case 3: branch = taken = reg = true; to = ((pc + 4) & 0xf0000000) | (o & 0x3ffffff) << 2; if (op == 3) w32(31, pc + 8); break;
		case 4: br(r[rs] == r[rt], false); break;
		case 5: br(r[rs] != r[rt], false); break;
		case 6: br(int64_t(r[rs]) <= 0, false); break;
		case 7: br(int64_t(r[rs]) > 0, false); break;
		case 20: br(r[rs] == r[rt], true); break;
		case 21: br(r[rs] != r[rt], true); break;
		case 22: br(int64_t(r[rs]) <= 0, true); break;
		case 23: br(int64_t(r[rs]) > 0, true); break;
		case 17:
			if (rs == 8) { br(cc[rt >> 2] == ((rt & 1) != 0), (rt & 2) != 0); break; }
			cop1(o, rs, rt, rd, sa, fn); break;
		default: other(o, op, rs, rt, rd, sa, fn, im);
		}
		if (!branch) { pc += 4; return; }
		const uint32_t next = pc + 8;
		if (taken || !likely) { pc += 4; const uint32_t q = pc; step(); if (pc != q + 4) bad(ld<uint32_t>(q)); }
		if (!taken) { pc = next; return; }
		if (reg) jump(to); else pc = to;
	}
	void special(uint32_t o, int rs, int rt, int rd, int sa, int fn)
	{
		const uint32_t a = uint32_t(r[rs]), b = uint32_t(r[rt]);
		switch (fn)
		{
		case 0x00: w32(rd, b << sa); break; case 0x02: w32(rd, b >> sa); break; case 0x03: w32(rd, uint32_t(int32_t(b) >> sa)); break;
		case 0x04: w32(rd, b << (a & 31)); break; case 0x06: w32(rd, b >> (a & 31)); break; case 0x07: w32(rd, uint32_t(int32_t(b) >> (a & 31))); break;
		case 0x0a: if (!r[rt]) w(rd, r[rs]); break; case 0x0b: if (r[rt]) w(rd, r[rs]); break;
		case 0x0d: std::fprintf(stderr, "break at %08x\n", pc); break; case 0x0f: break;
		case 0x01: if (cc[rt >> 2] == ((rt & 1) != 0)) w(rd, r[rs]); break;
		case 0x10: w(rd, hi); break; case 0x11: hi = r[rs]; break; case 0x12: w(rd, lo); break; case 0x13: lo = r[rs]; break;
		case 0x14: w(rd, r[rt] << (a & 63)); break; case 0x16: w(rd, r[rt] >> (a & 63)); break; case 0x17: w(rd, uint64_t(int64_t(r[rt]) >> (a & 63))); break;
		case 0x18: { const int64_t p = int64_t(int32_t(a)) * int32_t(b); lo = uint64_t(int64_t(int32_t(p))); hi = uint64_t(int64_t(int32_t(p >> 32))); break; }
		case 0x19: { const uint64_t p = uint64_t(a) * b; lo = uint64_t(int64_t(int32_t(p))); hi = uint64_t(int64_t(int32_t(p >> 32))); break; }
		case 0x1a: if (b && !(a == 0x80000000u && b == ~0u)) { lo = uint64_t(int64_t(int32_t(a) / int32_t(b))); hi = uint64_t(int64_t(int32_t(a) % int32_t(b))); } break;
		case 0x1b: if (b) { lo = uint64_t(int64_t(int32_t(a / b))); hi = uint64_t(int64_t(int32_t(a % b))); } break;
		case 0x1c: { const __int128 p = __int128(int64_t(r[rs])) * int64_t(r[rt]); lo = uint64_t(p); hi = uint64_t(p >> 64); break; }
		case 0x1d: { const unsigned __int128 p = (unsigned __int128)r[rs] * r[rt]; lo = uint64_t(p); hi = uint64_t(p >> 64); break; }
		case 0x1e: if (r[rt]) { lo = uint64_t(int64_t(r[rs]) / int64_t(r[rt])); hi = uint64_t(int64_t(r[rs]) % int64_t(r[rt])); } break;
		case 0x1f: if (r[rt]) { lo = r[rs] / r[rt]; hi = r[rs] % r[rt]; } break;
		case 0x20: case 0x21: w32(rd, a + b); break; case 0x22: case 0x23: w32(rd, a - b); break;
		case 0x24: w(rd, r[rs] & r[rt]); break; case 0x25: w(rd, r[rs] | r[rt]); break; case 0x26: w(rd, r[rs] ^ r[rt]); break; case 0x27: w(rd, ~(r[rs] | r[rt])); break;
		case 0x2a: w(rd, int64_t(r[rs]) < int64_t(r[rt])); break; case 0x2b: w(rd, r[rs] < r[rt]); break;
		case 0x2c: case 0x2d: w(rd, r[rs] + r[rt]); break; case 0x2e: case 0x2f: w(rd, r[rs] - r[rt]); break;
		case 0x34: if (r[rs] == r[rt]) std::fprintf(stderr, "trap at %08x\n", pc); break;
		case 0x38: w(rd, r[rt] << sa); break; case 0x3a: w(rd, r[rt] >> sa); break; case 0x3b: w(rd, uint64_t(int64_t(r[rt]) >> sa)); break;
		case 0x3c: w(rd, r[rt] << (sa + 32)); break; case 0x3e: w(rd, r[rt] >> (sa + 32)); break; case 0x3f: w(rd, uint64_t(int64_t(r[rt]) >> (sa + 32))); break;
		default: bad(o);
		}
	}
	void other(uint32_t o, int op, int rs, int rt, int rd, int sa, int fn, int32_t im)
	{
		const uint32_t a = uint32_t(r[rs]) + uint32_t(im);
		switch (op)
		{
		case 8: case 9: w32(rt, a); break; case 24: case 25: w(rt, r[rs] + uint64_t(int64_t(im))); break;
		case 10: w(rt, int64_t(r[rs]) < im); break; case 11: w(rt, r[rs] < uint64_t(int64_t(im))); break;
		case 12: w(rt, r[rs] & uint16_t(im)); break; case 13: w(rt, r[rs] | uint16_t(im)); break; case 14: w(rt, r[rs] ^ uint16_t(im)); break;
		case 15: w32(rt, uint32_t(im) << 16); break;
		case 16: if (rs == 0 || rs == 1) w32(rt, rd == 9 ? uint32_t(count) : 0); break;
		case 26: { const int n = a & 7; const uint64_t v = ld<uint64_t>(a & ~7u); const int k = (7 - n) * 8; w(rt, k ? (v << k) | (r[rt] & ((1ull << k) - 1)) : v); break; }
		case 27: { const int k = (a & 7) * 8; const uint64_t v = ld<uint64_t>(a & ~7u); w(rt, k ? (v >> k) | (r[rt] & ~(~0ull >> k)) : v); break; }
		case 32: w(rt, uint64_t(int64_t(ld<int8_t>(a)))); break; case 33: w(rt, uint64_t(int64_t(ld<int16_t>(a)))); break;
		case 34: { const int k = (3 - (a & 3)) * 8; const uint32_t v = ld<uint32_t>(a & ~3u); w32(rt, k ? (v << k) | (uint32_t(r[rt]) & ((1u << k) - 1)) : v); break; }
		case 35: case 48: w32(rt, ld<uint32_t>(a)); break;
		case 36: w(rt, ld<uint8_t>(a)); break; case 37: w(rt, ld<uint16_t>(a)); break;
		case 38: { const int k = (a & 3) * 8; const uint32_t v = ld<uint32_t>(a & ~3u); w32(rt, k ? (v >> k) | (uint32_t(r[rt]) & ~(~0u >> k)) : v); break; }
		case 39: w(rt, ld<uint32_t>(a)); break;
		case 40: st<uint8_t>(a, uint8_t(r[rt])); break; case 41: st<uint16_t>(a, uint16_t(r[rt])); break;
		case 42: { const int k = (3 - (a & 3)) * 8; const uint32_t q = a & ~3u; st<uint32_t>(q, k ? (ld<uint32_t>(q) & ~(~0u >> k)) | uint32_t(r[rt]) >> k : uint32_t(r[rt])); break; }
		case 43: st<uint32_t>(a, uint32_t(r[rt])); break; case 56: st<uint32_t>(a, uint32_t(r[rt])); w(rt, 1); break;
		case 44: { const int k = (7 - (a & 7)) * 8; const uint32_t q = a & ~7u; st<uint64_t>(q, k ? (ld<uint64_t>(q) & ~(~0ull >> k)) | r[rt] >> k : r[rt]); break; }
		case 45: { const int k = (a & 7) * 8; const uint32_t q = a & ~7u; st<uint64_t>(q, k ? (ld<uint64_t>(q) & ((1ull << k) - 1)) | r[rt] << k : r[rt]); break; }
		case 46: { const int k = (a & 3) * 8; const uint32_t q = a & ~3u; st<uint32_t>(q, k ? (ld<uint32_t>(q) & ((1u << k) - 1)) | uint32_t(r[rt]) << k : uint32_t(r[rt])); break; }
		case 47: case 51: break;
		case 49: f[rt] = ld<uint32_t>(a); break; case 57: st<uint32_t>(a, uint32_t(f[rt])); break;
		case 53: f[rt] = ld<uint64_t>(a); break;
		case 61: st<uint64_t>(a, f[rt]); break;
		case 55: w(rt, ld<uint64_t>(a)); break; case 63: st<uint64_t>(a, r[rt]); break;
		case 19:
		{
			const uint32_t x = uint32_t(r[rs] + r[rt]);
			switch (fn)
			{
			case 0: f[sa] = ld<uint32_t>(x); break; case 1: f[sa] = ld<uint64_t>(x); break;
			case 8: st<uint32_t>(x, uint32_t(f[rd])); break; case 9: st<uint64_t>(x, f[rd]); break; case 15: break;
			case 0x20: { volatile float p = s(rd) * s(rt); s(sa, p + s(rs)); break; } case 0x28: { volatile float p = s(rd) * s(rt); s(sa, p - s(rs)); break; }
			case 0x30: { volatile float p = s(rd) * s(rt); s(sa, -(p + s(rs))); break; } case 0x38: { volatile float p = s(rd) * s(rt); s(sa, -(p - s(rs))); break; }
			case 0x21: { volatile double p = d(rd) * d(rt); d(sa, p + d(rs)); break; } case 0x29: { volatile double p = d(rd) * d(rt); d(sa, p - d(rs)); break; }
			default: bad(o);
			}
			break;
		}
		default: bad(o);
		}
	}
	static int32_t cut(double v) { return v >= 2147483648.0 || v != v ? 0x7fffffff : v < -2147483648.0 ? int32_t(0x80000000) : int32_t(v); }
	void cop1(uint32_t o, int rs, int rt, int rd, int sa, int fn)
	{
		switch (rs)
		{
		case 0: w32(rt, uint32_t(f[rd])); return; case 4: f[rd] = uint32_t(r[rt]); return;
		case 1: w(rt, f[rd]); return;
		case 5: f[rd] = r[rt]; return;
		case 2: w32(rt, 0); return; case 6: return;
		case 16:
		{
			const float a = s(rd), b = s(rt);
			switch (fn)
			{
			case 0: s(sa, a + b); return; case 1: s(sa, a - b); return; case 2: s(sa, a * b); return; case 3: s(sa, a / b); return;
			case 4: s(sa, std::sqrt(a)); return; case 5: f[sa] = f[rd] & 0x7fffffff; return; case 6: f[sa] = f[rd]; return; case 7: f[sa] = f[rd] ^ 0x80000000u; return;
			case 12: case 36: f[sa] = uint32_t(cut(std::nearbyint(a))); return; case 13: f[sa] = uint32_t(cut(a)); return; case 14: f[sa] = uint32_t(cut(std::ceil(a))); return; case 15: f[sa] = uint32_t(cut(std::floor(a))); return;
			case 17: if (cc[rt >> 2] == ((rt & 1) != 0)) f[sa] = f[rd]; return; case 18: if (!r[rt]) f[sa] = f[rd]; return; case 19: if (r[rt]) f[sa] = f[rd]; return;
			case 21: s(sa, 1.0f / a); return; case 22: s(sa, 1.0f / std::sqrt(a)); return;
			case 33: d(sa, double(a)); return;
			}
			if (fn >= 48) { const bool un = a != a || b != b; cc[sa >> 2] = ((fn & 1) && un) || ((fn & 2) && a == b) || ((fn & 4) && a < b); return; }
			break;
		}
		case 17:
		{
			const double a = d(rd), b = d(rt);
			switch (fn)
			{
			case 0: d(sa, a + b); return; case 1: d(sa, a - b); return; case 2: d(sa, a * b); return; case 3: d(sa, a / b); return;
			case 4: d(sa, std::sqrt(a)); return; case 5: d(sa, std::fabs(a)); return; case 6: d(sa, a); return; case 7: d(sa, -a); return;
			case 13: f[sa] = uint32_t(cut(a)); return; case 12: case 36: f[sa] = uint32_t(cut(std::nearbyint(a))); return; case 32: s(sa, float(a)); return;
			case 9: { const int64_t v = int64_t(a); f[sa] = uint64_t(v); return; }
			}
			if (fn >= 48) { const bool un = a != a || b != b; cc[sa >> 2] = ((fn & 1) && un) || ((fn & 2) && a == b) || ((fn & 4) && a < b); return; }
			break;
		}
		case 20: if (fn == 32) { s(sa, float(int32_t(f[rd]))); return; } if (fn == 33) { d(sa, double(int32_t(f[rd]))); return; } break;
		case 21: { const int64_t v = int64_t(f[rd]); if (fn == 32) { s(sa, float(v)); return; } if (fn == 33) { d(sa, double(v)); return; } break; }
		}
		bad(o);
	}
};
