// The lean generator (mips3_recomp_lean.h). What a block is, where it may be entered, when its cycles are taken and what a
// device sees are the other generator's rules (mips3_recomp.cpp's head); what differs is the C++ that says it:
//
// - The guest's registers a chunk uses are variables of its function: r<n> and h<n> the two halves of a general register,
//   f<n> the lower half of an FPU register (its upper half stays in the core), k<n> an FPU condition. A way in from
//   outside (E<k>) loads those that are live there, a way out writes back those that may have changed since. A branch
//   inside the chunk is a goto and keeps them; a call or a return inside the chunk writes back and loads.
// - For each point the generator knows which general registers are certainly sign-extended 32-bit values (S): their upper
//   half is never read. Where branches meet it is what holds on all of them; a way in from outside checks it for the
//   registers it loads and leaves the block to the interpreter if it does not hold.
// - The FPU code is written for FR = 1 and COP1 on (kLeanFpu); a way in that leads to FPU code tests that once, as does a
//   write of Status. The program counter is written only where somebody looks at it: a slow access, an exception, the end.
// - An access is compared once with the RAM's range (stores: the part of it with no code in it); everything else is a call
//   out of line (mips3_lean.h) that returns into the straight code. Several accesses from one base register share one
//   comparison; when that fails, the interpreter runs the rest of the block (Mips3::resume).
//
// How it is made: a segment is the code from a label to the next label or the block's end. walk() runs through one with
// what is known at its beginning and gives its text, what it reads and writes, and what is known at its ways out; that is
// repeated until nothing changes, then the liveness is worked out backwards, and the text of the last pass is the function.
#include "mips3_recomp_lean.h"
#include "mips3_ops.h"

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace mips {

std::string lean_layout_text()
{
	char buf[256];
	std::string t;
#define RC_AT(m) std::snprintf(buf, sizeof(buf), "static_assert(sizeof(void *) != %zu || offsetof(mips::Mips3, " #m ") == %zu, \"the core's layout: " #m "\");\n", sizeof(void *), offsetof(Mips3, m)); t += buf;
	RC_AT(lean_ram) RC_AT(lean_exc) RC_AT(lean_recheck) RC_AT(lean_bias) RC_AT(lean_pre) RC_AT(lean_pre_ic) RC_AT(lean_write) RC_AT(lean_write_ctx) RC_AT(hooks_idle)
#undef RC_AT
	return t;
}

namespace {

bool branchy(Flow f) { return f == Flow::branch || f == Flow::branch_likely || f == Flow::jump || f == Flow::jump_reg; }
bool ends_here(Flow f) { return f == Flow::eret || f == Flow::exception; }

std::string fmt(const char *f, ...)
{
	char b[256];
	va_list a, again;
	va_start(a, f);
	va_copy(again, a);
	const int n = std::vsnprintf(b, sizeof(b), f, a);
	va_end(a);
	std::string s;
	if (n < int(sizeof(b))) s = b;
	else { s.resize(size_t(n) + 1); std::vsnprintf(&s[0], s.size(), f, again); s.resize(size_t(n)); }
	va_end(again);
	return s;
}

// a set of registers: g the general ones (32 HI, 33 LO), f the FPU's, k the conditions
struct Regs
{
	uint64_t g = 0; uint32_t f = 0; uint32_t k = 0;
	Regs &operator|=(const Regs &o) { g |= o.g; f |= o.f; k |= o.k; return *this; }
	Regs without(const Regs &o) const { return { g & ~o.g, f & ~o.f, k & ~o.k }; }
	bool operator==(const Regs &o) const { return g == o.g && f == o.f && k == o.k; }
	bool any() const { return g || f || k; }
};
constexpr int kStackMost = 0x4000, kStackLost = 1;
constexpr uint64_t G(int r) { return r ? 1ull << r : 0; }

struct State
{
	Regs dirty;         // may differ from the core's copy
	uint64_t s = 1;     // certainly sign-extended
	int stack = 0;      // 0: the stack pointer is the one looked at at the way in (whether all that the code reaches from it is
	                    // RAM above the code), but for constants added since; kStackLost: nobody knows
	bool operator==(const State &o) const { return dirty == o.dirty && s == o.s && stack == o.stack; }
};

// what one step reads and writes, for the liveness: hi the upper halves read
struct Event { Regs use; uint64_t hi = 0; Regs def; bool fpu = false, status = false; int slo = 0, shi = 0, moved = 0; };   // (slo, shi: the bytes from the stack pointer; moved: added to it)

struct Out { int to; State st; size_t events; };   // an edge that keeps the variables, and the events before it

struct Access { size_t at; uint32_t id; int32_t off; int size; bool store; int reg; };

class Emitter
{
public:
	Emitter(const LeanJob &j, const std::vector<LeanPiece> &p, const std::vector<uint32_t> &words, bool t) : job(j), pieces(p), w(words), trusted(t) {}
	const LeanJob &job;
	const std::vector<LeanPiece> &pieces;
	const std::vector<uint32_t> &w;
	const bool trusted;               // its stores into the RAM above the code need no look at the page table (LeanChunk::top)
	std::vector<int> cyc;
	std::vector<uint8_t> label;       // a way in
	std::vector<uint8_t> hooked;
	bool has_fpu = false, any_hook = false;

	struct Segment
	{
		size_t from = 0;
		bool falls_in = false;        // the code before runs into it
		State in; bool reached = false;   // from inside the chunk
		std::vector<Event> ev;
		std::vector<Out> outs;
		std::string text;
		Regs live; uint64_t live_hi = 0; bool live_fpu = false, live_stack = false; int lo = 0, hi = 0;   // (lo, hi: what is reached from the stack pointer, from here on)
	};
	std::vector<Segment> seg;
	std::vector<int> seg_of;          // by word: the segment that begins there

	uint32_t addr(size_t k) const
	{
		size_t at = 0;
		for (const LeanPiece &p : pieces) { if (k - at < p.words) return p.pc + 4 * uint32_t(k - at); at += p.words; }
		return 0;
	}
	int word_at(uint32_t pc) const
	{
		size_t at = 0;
		for (const LeanPiece &p : pieces) { if (pc >= p.pc && pc - p.pc < 4 * p.words) { const size_t k = at + ((pc - p.pc) >> 2); if (label[k] || p.words == w.size()) return int(k); } at += p.words; }
		return -1;
	}
	bool no_stack = false;            // (the reach from the stack pointer has no end: a loop moves it)
	bool feature(uint32_t f) const { return (job.features & f) != 0; }

	// ---- one pass through a segment
	std::string t;
	State st;
	Segment *cur = nullptr;
	int cons = 0;                     // cycles since the label, the instruction at hand included
	std::string next;                 // c.nextpc for whoever looks: a delay slot's branch target
	std::map<size_t, int> direct;     // accesses a group's comparison has covered
	std::map<size_t, std::string> before;   // text before an access: a group's comparison

	Event &event() { cur->ev.emplace_back(); return cur->ev.back(); }
	static std::string lo(int r) { return r ? fmt("r%d", r) : std::string("0u"); }
	std::string hi(int r) const { return !r ? std::string("0u") : (st.s >> r & 1) ? fmt("lsx(r%d)", r) : fmt("h%d", r); }
	std::string wide(int r) const { return !r ? std::string("0ull") : "lu64(" + lo(r) + ", " + hi(r) + ")"; }
	bool sx(int r) const { return st.s >> r & 1; }
	void uses(Event &e, int r, bool upper = false) const
	{
		if (!r) return;
		if (!upper) e.use.g |= G(r);
		else if (sx(r)) e.use.g |= G(r);
		else e.hi |= G(r);
	}
	void wrote(Event &e, int r, bool sext)
	{
		if (!r) return;
		if (r == 29) st.stack = kStackLost;
		e.def.g |= G(r);
		st.dirty.g |= G(r);
		if (sext && feature(LEAN_NARROW)) st.s |= G(r); else st.s &= ~G(r);
	}
	void wrote_f(Event &e, int f) { e.def.f |= 1u << f; st.dirty.f |= 1u << f; }
	std::string set32(int r, const std::string &x) const { return r ? fmt("r%d = %s; h%d = lsx(r%d);", r, x.c_str(), r, r) : std::string(); }
	std::string set64(int r, const std::string &x) const { return r ? fmt("{ const uint64_t t_ = %s; r%d = uint32_t(t_); h%d = uint32_t(t_ >> 32); }", x.c_str(), r, r) : std::string(); }

	// the registers written back; what that reads is an event of its own
	std::string write_back(const Regs &r)
	{
		Event &e = event();
		std::string o;
		for (int i = 1; i < 34; i++)
			if (r.g >> i & 1) { uses(e, i); uses(e, i, true); o += fmt(" c.r[%d] = %s;", i, wide(i).c_str()); }
		for (int i = 0; i < 32; i++) if (r.f >> i & 1) { e.use.f |= 1u << i; o += fmt(" *lfp(c, %d) = f%d;", i, i); }
		for (int i = 0; i < 8; i++) if (r.k >> i & 1) { e.use.k |= 1u << i; o += fmt(" c.cf1[%d] = k%d;", i, i); }
		return o;
	}
	// the way out after an exception
	std::string excepted() { return fmt("if (LEAN_UNLIKELY(c.lean_exc)) { c.icount -= %d;%s return; }", cons, write_back(st.dirty).c_str()); }
	std::string raise(const char *what, uint32_t a)
	{
		return fmt("{ c.icount = ic; const int pre_ = lean_enter(c, 0x%08Xu, %s); c.generate_exception(%s, 0x%08Xu); lean_leave(c, pre_, false); c.icount -= %d;%s return; }",
		           a, next.c_str(), what, a, cons, write_back(st.dirty).c_str());
	}
	// the way out to the run loop at an address
	std::string leave(const std::string &pc) { return fmt("{ c.pc = %s; c.icount = ic + c.lean_bias;%s return; }", pc.c_str(), write_back(st.dirty).c_str()); }
	// the rest of the block to the interpreter, from the instruction at hand (not yet run)
	std::string rest(uint32_t a, int done) { return fmt("{ lean_rest(c, ic, 0x%08Xu, %d);%s return; }", a, done, write_back(st.dirty).c_str()); }

	void generic(uint32_t op, uint32_t a, const Regs &use, const Regs &use_hi, const Regs &def, bool sext)
	{
		// (the handler works on the core's registers: those it reads are written back when they may differ, those it writes taken over)
		Regs u = use; u |= use_hi;
		Regs need{ u.g & st.dirty.g, u.f & st.dirty.f, u.k & st.dirty.k };
		const std::string wb = write_back(need);
		const bool status = decode(op) == Op::mtc0 || decode(op) == Op::dmtc0;
		t += fmt("\t{%s%s c.icount = ic; LEAN_CALL(%s, 0x%08Xu, 0x%08Xu, %s) ", wb.c_str(), status && next != "~0u" ? " c.lean_recheck = 1;" : "", handler_name(decode(op)), op, a, next.c_str());
		t += excepted() + " ic = c.icount;";
		Event &e = event();
		e.def = def;
		for (int i = 1; i < 34; i++)
			if (def.g >> i & 1) { if (i == 29) st.stack = kStackLost; t += fmt(" r%d = uint32_t(c.r[%d]); h%d = uint32_t(c.r[%d] >> 32);", i, i, i, i); if (sext && feature(LEAN_NARROW)) st.s |= G(i); else st.s &= ~G(i); }
		for (int i = 0; i < 32; i++) if (def.f >> i & 1) t += fmt(" f%d = *lfp(c, %d);", i, i);
		for (int i = 0; i < 8; i++) if (def.k >> i & 1) t += fmt(" k%d = c.cf1[%d];", i, i);
		st.dirty = st.dirty.without(def);
		if (status && ((op >> 11) & 31) == COP0_Status && has_fpu && next == "~0u")
		{
			e.status = true;
			t += fmt(" if (LEAN_UNLIKELY((uint32_t(c.cpr0[COP0_Status]) & kLeanFpu) != kLeanFpu)) ") + rest(a + 4, cons);
		}
		t += " }\n";
	}

	bool stacked(int rs, int32_t off, int size, bool store) const { return rs == 29 && !st.stack && !no_stack && feature(LEAN_STACK) && feature(LEAN_RAM) && (!store || trusted) && !(off & (size - 1)); }
	std::string ram_test(const char *a, int size, bool store) const
	{
		if (!feature(LEAN_RAM) || (store && !trusted)) return fmt("%s[%s >> 12]%s", store ? "c.vw" : "c.vr", a, size > 1 ? fmt(" && !(%s & %d)", a, size - 1).c_str() : "");
		// (turned right by the alignment's bits: an odd address is far outside)
		if (feature(LEAN_STACK) && size > 1)
		{
			const int n = size == 8 ? 3 : size == 4 ? 2 : 1;
			const uint32_t from = store ? job.code_top : 0;
			return fmt("(%s >> %d | %s << %d) - 0x%08Xu < 0x%Xu", a, n, a, 32 - n, (0x80000000u + from) >> n, (job.ram_size - from) >> n);
		}
		if (!store) return fmt("(%s & 0x%08Xu) == 0x80000000u", a, ~(job.ram_size - 1) | uint32_t(size - 1));
		return fmt("%s - 0x%08Xu < 0x%Xu%s", a, 0x80000000u + job.code_top, job.ram_size - job.code_top, size > 1 ? fmt(" && !(%s & %d)", a, size - 1).c_str() : "");
	}

	void access(size_t k, uint32_t op, uint32_t a)
	{
		const Op d = decode(op);
		const int rs = int(M_RS), rt = int(M_RT);
		const bool store = d == Op::sb || d == Op::sh || d == Op::sw || d == Op::sd || d == Op::swc1 || d == Op::sdc1;
		const bool fpr = d == Op::lwc1 || d == Op::swc1 || d == Op::ldc1 || d == Op::sdc1;
		const int size = d == Op::lb || d == Op::lbu || d == Op::sb ? 1 : d == Op::lh || d == Op::lhu || d == Op::sh ? 2 : d == Op::ld || d == Op::sd || d == Op::ldc1 || d == Op::sdc1 ? 8 : 4;
		const bool device = job.slow->count(a) != 0;
		if (auto b = before.find(k); b != before.end() && !b->second.empty())
			t += "\tif (LEAN_UNLIKELY(!(" + b->second + "))) " + rest(a, cons - cyc[k]) + "\n";
		const bool on_stack = !device && stacked(rs, M_SIMM, size, store);
		const bool plain = direct.count(k) != 0 || on_stack;
		{
			Event &e = event();
			uses(e, rs);
			e.fpu = fpr; if (on_stack) { e.slo = M_SIMM; e.shi = M_SIMM + size; }
			if (store) { if (fpr) e.use.f |= 1u << rt; else { uses(e, rt); if (size == 8) uses(e, rt, true); } }
		}
		t += "\t{ const uint32_t a = " + (rs ? fmt("r%d + 0x%Xu", rs, uint32_t(M_SIMM)) : fmt("0x%Xu", uint32_t(M_SIMM))) + "; ";
		const char *const type = size == 1 ? "gu8" : size == 2 ? "gu16" : size == 8 ? "gu64" : fpr ? "gf32" : "gu32";
		const std::string at = (feature(LEAN_RAM) && (!store || trusted)) || plain ? fmt("*reinterpret_cast<%s *>(ram + a)", type) : fmt("*reinterpret_cast<%s *>(%s[a >> 12] + a)", type, store ? "c.vw" : "c.vr");
		const std::string test = plain ? "true" : device ? "false" : ram_test("a", size, store);
		if (store)
		{
			std::string v, vslow;
			if (d == Op::swc1) { v = fmt("f%d", rt); vslow = "lw(" + v + ")"; }
			else if (d == Op::sdc1) v = vslow = fmt("lu64(lw(f%d), uint32_t(c.cpr1[%d] >> 32))", rt, rt);
			else if (size == 8) v = vslow = wide(rt);
			else v = vslow = lo(rt);
			if (size < 4) v = fmt("%s(%s)", type, v.c_str());
			if (plain) t += at + " = " + v + "; }\n";
			else
				t += "if (LEAN_LIKELY(" + test + ")) " + at + " = " + v + "; else { c.icount = ic; " +
				     fmt("lean_wr%d(c, a, %s, 0x%08Xu, %s); ", 8 * size, vslow.c_str(), a, next.c_str()) + excepted() + " ic = c.icount; } }\n";
			return;
		}
		t += fmt("%s v; ", d == Op::lwc1 ? "float" : size == 8 ? "uint64_t" : "uint32_t");
		if (plain) t += "v = " + at + "; ";
		else
			t += "if (LEAN_LIKELY(" + test + ")) v = " + at + "; else { c.icount = ic; " +
			     fmt(d == Op::lwc1 ? "v = lf(lean_rd%d(c, a, 0x%08Xu, %s)); " : "v = lean_rd%d(c, a, 0x%08Xu, %s); ", 8 * size, a, next.c_str()) + excepted() + " ic = c.icount; } ";
		Event &e = event();
		switch (d)
		{
			case Op::lb: t += set32(rt, "uint32_t(int32_t(int8_t(v)))"); wrote(e, rt, true); break;
			case Op::lh: t += set32(rt, "uint32_t(int32_t(int16_t(v)))"); wrote(e, rt, true); break;
			case Op::lbu: case Op::lhu: case Op::lw: t += set32(rt, "v"); wrote(e, rt, true); break;
			case Op::lwu: if (rt) t += fmt("r%d = v; h%d = 0;", rt, rt); wrote(e, rt, false); break;
			case Op::ld: t += set64(rt, "v"); wrote(e, rt, false); break;
			case Op::lwc1: t += fmt("f%d = v;", rt); wrote_f(e, rt); break;
			default: t += fmt("c.cpr1[%d] = v; f%d = lf(uint32_t(v));", rt, rt); e.def.f |= 1u << rt; st.dirty.f &= ~(1u << rt); break;   // (LDC1)
		}
		t += " }\n";
	}

	void fpu(uint32_t op, uint32_t a)
	{
		const int fs = int(M_FS), ft = int(M_FT), fd = int(M_FD), fn = int(op & 63), fmt5 = int((op >> 21) & 31);
		const std::string s = fmt("f%d", fs), u = fmt("f%d", ft);
		Event e; e.fpu = true;
		std::string x;
		if (fmt5 == 16)
			switch (fn)
			{
				case 0x00: x = s + " + " + u; break;
				case 0x01: x = s + " - " + u; break;
				case 0x02: x = s + " * " + u; break;
				case 0x03:
				{
					e.use.f = 1u << fs | 1u << ft;
					cur->ev.push_back(e);
					t += fmt("\tif (LEAN_UNLIKELY(lw(%s) == 0) && (c.ccr1[31] & (1u << 10))) { c.ccr1[31] |= (1u << 5) | (1u << 15); ", u.c_str()) + raise("EXC_FPE", a) + " }\n";
					x = s + " / " + u;
					break;
				}
				case 0x04: x = "std::sqrt(" + s + ")"; break;
				case 0x05: x = "std::fabs(" + s + ")"; break;
				case 0x06: x = s; break;
				case 0x07: x = "-" + s; break;
				case 0x15: x = "1.0f / " + s; break;
				case 0x16: x = "float(1.0f / std::sqrt(" + s + "))"; break;
				case 0x0c: x = "lf(uint32_t(int32_t(m_round_half_away(double(" + s + ")))))"; break;
				case 0x0d: case 0x24: x = "lf(uint32_t(int32_t(" + s + ")))"; break;
				case 0x0e: x = "lf(uint32_t(int32_t(std::ceil(double(" + s + ")))))"; break;
				case 0x0f: x = "lf(uint32_t(int32_t(std::floor(double(" + s + ")))))"; break;
				default: break;
			}
		else if (fmt5 == 20 && fn == 0x20) x = "float(int32_t(lw(" + s + ")))";
		if (!x.empty())
		{
			e.use.f = 1u << fs; if (fn <= 3) e.use.f |= 1u << ft;
			t += fmt("\tf%d = %s;\n", fd, x.c_str());
			wrote_f(e, fd);
			cur->ev.push_back(e);
			return;
		}
		if (fmt5 == 16 && fn >= 0x30)
		{
			const int k = int((op >> 8) & 7), q = fn & 7;
			e.use.f = 1u << fs | 1u << ft; e.def.k = 1u << k;
			st.dirty.k |= 1u << k;
			t += fmt("\tk%d = %s;\n", k, q <= 1 ? "false" : fmt("%s %s %s", s.c_str(), q <= 3 ? "==" : q <= 5 ? "<" : "<=", u.c_str()).c_str());
			cur->ev.push_back(e);
			return;
		}
		// the rest (doubles, conversions to and from 64 bits, conditional moves) by the handler
		cur->ev.push_back(e);
		Regs use{ 0, 1u << fs | 1u << ft | 1u << fd, 0 }, use_hi, def;
		if (fn == 0x11) use.k = 1u << ((op >> 18) & 7);
		if (fn == 0x12 || fn == 0x13) use_hi.g = G(int(M_RT));
		if (fn >= 0x30) def.k = 1u << ((op >> 8) & 7); else def.f = 1u << fd;
		generic(op, a, use, use_hi, def, false);
	}

	void cycles_now(int n)
	{
		t += fmt("\tic -= %d;%s\n", n, cur->falls_in ? fmt(" if (c.lean_pre_ic == ic + %d) c.lean_pre_ic = ic;", n).c_str() : "");
	}

	// an instruction that is no branch
	void instruction(size_t k)
	{
		const uint32_t op = w[k], a = addr(k);
		const Op d = decode(op);
		const int rs = int(M_RS), rt = int(M_RT), rd = int(M_RD), sh = int(M_SHIFT);
		t += fmt("\t// %08X: %08X  ", a, op) + disasm(a, op) + "\n";
		auto w32 = [&](int to, std::initializer_list<int> from, const std::string &x) {
			if (!to) return;
			Event &e = event();
			for (int r : from) uses(e, r);
			t += "\t" + set32(to, x) + "\n";
			wrote(e, to, true);
		};
		auto w64 = [&](int to, std::initializer_list<int> from, const std::string &x) {
			if (!to) return;
			Event &e = event();
			for (int r : from) { uses(e, r); uses(e, r, true); }
			t += "\t" + set64(to, x) + "\n";
			wrote(e, to, false);
		};
		auto copy = [&](int to, int from) {
			if (!to || to == from) return;
			Event &e = event();
			uses(e, from); uses(e, from, true);
			const bool s = sx(from);
			t += s ? "\t" + set32(to, lo(from)) + "\n" : fmt("\tr%d = %s; h%d = %s;\n", to, lo(from).c_str(), to, hi(from).c_str());
			wrote(e, to, s);
		};
		auto logic = [&](const char *f, bool inv) {   // f: the C operator
			if (!rd) return;
			const bool s = sx(rs) && sx(rt);
			Event &e = event();
			for (int r : { rs, rt }) { uses(e, r); uses(e, r, true); }
			const std::string l = fmt("%s(%s %s %s)", inv ? "~" : "", lo(rs).c_str(), f, lo(rt).c_str()), h = fmt("%s(%s %s %s)", inv ? "~" : "", hi(rs).c_str(), f, hi(rt).c_str());
			t += s ? "\t" + set32(rd, l) + "\n" : fmt("\t{ const uint32_t l_ = %s, u_ = %s; r%d = l_; h%d = u_; }\n", l.c_str(), h.c_str(), rd, rd);
			wrote(e, rd, s);
		};
		auto less = [&](int to, int x, const std::string &yl, const std::string &yw, bool ys, int y, bool sign) {
			if (!to) return;
			Event &e = event();
			uses(e, x); uses(e, x, true); if (y) { uses(e, y); uses(e, y, true); }
			const bool s = sx(x) && ys;
			t += "\t" + set32(to, s ? fmt(sign ? "int32_t(%s) < int32_t(%s)" : "%s < %s", lo(x).c_str(), yl.c_str()) : fmt(sign ? "int64_t(%s) < int64_t(%s)" : "%s < %s", wide(x).c_str(), yw.c_str())) + "\n";
			wrote(e, to, true);
		};
		auto over = [&](int to, int x, const std::string &y, int yr, bool minus) {
			Event &e = event();
			uses(e, x); if (yr) uses(e, yr);
			t += fmt("\t{ int32_t v; if (LEAN_UNLIKELY(__builtin_%s_overflow(int32_t(%s), int32_t(%s), &v))) ", minus ? "sub" : "add", lo(x).c_str(), y.c_str()) + raise("EXC_OVERFLOW", a) + " " + set32(to, "uint32_t(v)") + " }\n";
			Event &e2 = event();
			wrote(e2, to, true);
		};
		const uint32_t simm = uint32_t(M_SIMM);
		const Regs none;
		switch (d)
		{
		case Op::cache: case Op::pref: case Op::sync: case Op::nop_extra: break;
		case Op::addiu:
		{
			const int was = st.stack;
			w32(rt, { rs }, fmt("%s + 0x%Xu", lo(rs).c_str(), simm));
			if (rt == 29 && rs == 29 && !(simm & 7)) { st.stack = was; cur->ev.back().moved = M_SIMM; }
			break;
		}
		case Op::daddiu: if (!rs) w32(rt, {}, fmt("0x%Xu", simm)); else w64(rt, { rs }, fmt("%s + 0x%llXull", wide(rs).c_str(), (unsigned long long)uint64_t(int64_t(M_SIMM)))); break;
		case Op::addi: over(rt, rs, fmt("0x%Xu", simm), 0, false); break;
		case Op::add: over(rd, rs, lo(rt), rt, false); break;
		case Op::sub: over(rd, rs, lo(rt), rt, true); break;
		case Op::slti: less(rt, rs, fmt("0x%Xu", simm), fmt("0x%llXull", (unsigned long long)uint64_t(int64_t(M_SIMM))), true, 0, true); break;
		case Op::sltiu: less(rt, rs, fmt("0x%Xu", simm), fmt("0x%llXull", (unsigned long long)uint64_t(int64_t(M_SIMM))), true, 0, false); break;
		case Op::slt: less(rd, rs, lo(rt), wide(rt), sx(rt), rt, true); break;
		case Op::sltu: less(rd, rs, lo(rt), wide(rt), sx(rt), rt, false); break;
		case Op::andi: w32(rt, { rs }, fmt("%s & 0x%Xu", lo(rs).c_str(), M_UIMM)); break;
		case Op::ori: case Op::xori:
			if (rt)
			{
				const bool s = sx(rs);
				Event &e = event(); uses(e, rs); uses(e, rs, true);
				t += fmt("\t{ const uint32_t u_ = %s; r%d = %s %c 0x%Xu; h%d = u_; }\n", hi(rs).c_str(), rt, lo(rs).c_str(), d == Op::ori ? '|' : '^', M_UIMM, rt);
				wrote(e, rt, s);
			}
			break;
		case Op::lui: w32(rt, {}, fmt("0x%08Xu", M_UIMM << 16)); break;
		case Op::sll: w32(rd, { rt }, fmt("%s << %d", lo(rt).c_str(), sh)); break;
		case Op::srl: w32(rd, { rt }, fmt("%s >> %d", lo(rt).c_str(), sh)); break;
		case Op::sra: w32(rd, { rt }, fmt("uint32_t(int32_t(%s) >> %d)", lo(rt).c_str(), sh)); break;
		case Op::sllv: w32(rd, { rt, rs }, fmt("%s << (%s & 31)", lo(rt).c_str(), lo(rs).c_str())); break;
		case Op::srlv: w32(rd, { rt, rs }, fmt("%s >> (%s & 31)", lo(rt).c_str(), lo(rs).c_str())); break;
		case Op::srav: w32(rd, { rt, rs }, fmt("uint32_t(int32_t(%s) >> (%s & 31))", lo(rt).c_str(), lo(rs).c_str())); break;
		case Op::addu: w32(rd, { rs, rt }, lo(rs) + " + " + lo(rt)); break;
		case Op::subu: w32(rd, { rs, rt }, lo(rs) + " - " + lo(rt)); break;
		case Op::and_: logic("&", false); break;
		case Op::or_: if (!rt) copy(rd, rs); else if (!rs) copy(rd, rt); else logic("|", false); break;
		case Op::xor_: logic("^", false); break;
		case Op::nor: logic("|", true); break;
		case Op::daddu: if (!rt) copy(rd, rs); else if (!rs) copy(rd, rt); else w64(rd, { rs, rt }, wide(rs) + " + " + wide(rt)); break;
		case Op::dsubu: if (!rt) copy(rd, rs); else w64(rd, { rs, rt }, wide(rs) + " - " + wide(rt)); break;
		case Op::dsll: w64(rd, { rt }, fmt("%s << %d", wide(rt).c_str(), sh)); break;
		case Op::dsrl: w64(rd, { rt }, fmt("%s >> %d", wide(rt).c_str(), sh)); break;
		case Op::dsra: w64(rd, { rt }, fmt("uint64_t(int64_t(%s) >> %d)", wide(rt).c_str(), sh)); break;
		case Op::dsllv: w64(rd, { rt, rs }, fmt("%s << (%s & 63)", wide(rt).c_str(), lo(rs).c_str())); break;
		case Op::dsrlv: w64(rd, { rt, rs }, fmt("%s >> (%s & 63)", wide(rt).c_str(), lo(rs).c_str())); break;
		case Op::dsrav: w64(rd, { rt, rs }, fmt("uint64_t(int64_t(%s) >> (%s & 63))", wide(rt).c_str(), lo(rs).c_str())); break;
		case Op::dsll32:
			if (rd) { Event &e = event(); uses(e, rt); t += fmt("\th%d = %s << %d; r%d = 0;\n", rd, lo(rt).c_str(), sh, rd); wrote(e, rd, false); }
			break;
		case Op::dsrl32:
			if (rd) { Event &e = event(); uses(e, rt, true); t += fmt("\tr%d = %s >> %d; h%d = 0;\n", rd, hi(rt).c_str(), sh, rd); wrote(e, rd, false); }
			break;
		case Op::dsra32:
			if (rd) { Event &e = event(); uses(e, rt, true); t += "\t" + set32(rd, fmt("uint32_t(int32_t(%s) >> %d)", hi(rt).c_str(), sh)) + "\n"; wrote(e, rd, true); }
			break;
		case Op::mfhi: copy(rd, REG_HI); break;
		case Op::mflo: copy(rd, REG_LO); break;
		case Op::mthi: copy(REG_HI, rs); if (!rs) w32(REG_HI, {}, "0u"); break;
		case Op::mtlo: copy(REG_LO, rs); if (!rs) w32(REG_LO, {}, "0u"); break;
		case Op::mult: case Op::multu:
		{
			Event &e = event(); uses(e, rs); uses(e, rt);
			t += d == Op::mult ? fmt("\t{ const uint64_t t_ = uint64_t(int64_t(int32_t(%s)) * int64_t(int32_t(%s))); ", lo(rs).c_str(), lo(rt).c_str())
			                   : fmt("\t{ const uint64_t t_ = uint64_t(%s) * uint64_t(%s); ", lo(rs).c_str(), lo(rt).c_str());
			t += set32(REG_LO, "uint32_t(t_)") + " " + set32(REG_HI, "uint32_t(t_ >> 32)") + " }\n";
			wrote(e, REG_LO, true); wrote(e, REG_HI, true);
			cycles_now(3);
			break;
		}
		case Op::div: case Op::divu:
		{
			Event &e = event(); uses(e, rs); uses(e, rt);
			for (int r : { REG_LO, REG_HI }) { uses(e, r); uses(e, r, true); e.use.g |= G(r); e.hi |= G(r); }   // (a division by zero leaves them)
			const bool s = sx(REG_LO) && sx(REG_HI);
			if (d == Op::div)
				t += fmt("\tif (%s == 0x80000000u && %s == 0xFFFFFFFFu) { r33 = 0x80000000u; h33 = 0xFFFFFFFFu; r32 = h32 = 0; } else if (%s) { const int32_t x_ = int32_t(%s), y_ = int32_t(%s); ",
				         lo(rs).c_str(), lo(rt).c_str(), lo(rt).c_str(), lo(rs).c_str(), lo(rt).c_str()) + set32(REG_LO, "uint32_t(x_ / y_)") + " " + set32(REG_HI, "uint32_t(x_ % y_)") + " }\n";
			else
				t += fmt("\tif (%s) { const uint32_t x_ = %s, y_ = %s; ", lo(rt).c_str(), lo(rs).c_str(), lo(rt).c_str()) + set32(REG_LO, "x_ / y_") + " " + set32(REG_HI, "x_ % y_") + " }\n";
			wrote(e, REG_LO, s); wrote(e, REG_HI, s);
			cycles_now(35);
			break;
		}
		case Op::movz: case Op::movn:
			if (rd)
			{
				Event &e = event();
				for (int r : { rs, rt, rd }) { uses(e, r); uses(e, r, true); }
				e.hi |= G(rd);
				const bool s = sx(rs) && sx(rd);
				t += fmt("\tif ((%s) %s 0) { const uint32_t l_ = %s, u_ = %s; r%d = l_; h%d = u_; }\n", sx(rt) ? lo(rt).c_str() : (lo(rt) + " | " + hi(rt)).c_str(), d == Op::movz ? "==" : "!=", lo(rs).c_str(), hi(rs).c_str(), rd, rd);
				wrote(e, rd, s);
			}
			break;
		case Op::movf:
			if (rd)
			{
				Event &e = event();
				for (int r : { rs, rd }) { uses(e, r); uses(e, r, true); }
				e.hi |= G(rd);
				e.use.k = 1u << ((op >> 18) & 7);
				const bool s = sx(rs) && sx(rd);
				t += fmt("\tif (%sk%d) { const uint32_t l_ = %s, u_ = %s; r%d = l_; h%d = u_; }\n", ((op >> 16) & 1) ? "" : "!", (op >> 18) & 7, lo(rs).c_str(), hi(rs).c_str(), rd, rd);
				wrote(e, rd, s);
			}
			break;
		case Op::lb: case Op::lbu: case Op::lh: case Op::lhu: case Op::lw: case Op::lwu: case Op::ld:
		case Op::sb: case Op::sh: case Op::sw: case Op::sd: case Op::lwc1: case Op::ldc1: case Op::swc1: case Op::sdc1:
			access(k, op, a);
			break;
		case Op::mfc1: { Event &e = event(); e.fpu = true; if (rt) { e.use.f = 1u << rd; t += "\t" + set32(rt, fmt("lw(f%d)", rd)) + "\n"; wrote(e, rt, true); } break; }
		case Op::dmfc1: { Event &e = event(); e.fpu = true; if (rt) { e.use.f = 1u << rd; t += fmt("\tr%d = lw(f%d); h%d = uint32_t(c.cpr1[%d] >> 32);\n", rt, rd, rt, rd); wrote(e, rt, false); } break; }
		case Op::mtc1: { Event &e = event(); e.fpu = true; uses(e, rt); t += fmt("\tf%d = lf(%s);\n", rd, lo(rt).c_str()); wrote_f(e, rd); break; }
		case Op::dmtc1:
		{
			Event &e = event(); e.fpu = true; uses(e, rt); uses(e, rt, true);
			t += fmt("\tc.cpr1[%d] = %s; f%d = lf(%s);\n", rd, wide(rt).c_str(), rd, lo(rt).c_str());
			e.def.f |= 1u << rd; st.dirty.f &= ~(1u << rd);
			break;
		}
		case Op::cop1_arith: fpu(op, a); break;
		case Op::cfc1: event().fpu = true; generic(op, a, { 0, 0, 0xff }, none, { G(rt), 0, 0 }, true); break;
		case Op::ctc1: event().fpu = true; generic(op, a, { G(rt), 0, 0xff }, none, { 0, 0, 0xff }, false); break;
		case Op::cop1x:
		{
			event().fpu = true;
			const int fn = int(op & 63);
			Regs def; if (fn != 8 && fn != 9 && fn != 0x0f) def.f = 1u << M_FD;
			generic(op, a, { G(rs) | G(rt), 1u << M_FS | 1u << M_FT | 1u << M_FD | 1u << M_FR, 0 }, none, def, false);
			break;
		}
		case Op::mfc0: case Op::cfc0: generic(op, a, none, none, { G(rt), 0, 0 }, true); break;
		case Op::dmfc0: generic(op, a, none, none, { G(rt), 0, 0 }, false); break;
		case Op::mtc0: case Op::dmtc0: generic(op, a, none, { G(rt), 0, 0 }, none, false); break;
		case Op::ctc0: case Op::tlbr: case Op::tlbwi: case Op::tlbwr: case Op::tlbp: case Op::cop0_other: case Op::invalid: generic(op, a, none, none, none, false); break;
		case Op::lwl: case Op::lwr: case Op::ll: generic(op, a, { G(rs) | G(rt), 0, 0 }, none, { G(rt), 0, 0 }, true); break;
		case Op::ldl: case Op::ldr: case Op::lld: generic(op, a, { G(rs), 0, 0 }, { G(rt), 0, 0 }, { G(rt), 0, 0 }, false); break;
		case Op::sc: case Op::scd: generic(op, a, { G(rs), 0, 0 }, { G(rt), 0, 0 }, { G(rt), 0, 0 }, true); break;
		case Op::swl: case Op::swr: case Op::sdl: case Op::sdr: case Op::lwc2: case Op::swc2: generic(op, a, { G(rs), 0, 0 }, { G(rt), 0, 0 }, none, false); break;
		case Op::dmult: case Op::dmultu: case Op::ddiv: case Op::ddivu:
			generic(op, a, none, { G(rs) | G(rt) | G(REG_HI) | G(REG_LO), 0, 0 }, { G(REG_HI) | G(REG_LO), 0, 0 }, false); break;
		case Op::dadd: case Op::dsub: generic(op, a, none, { G(rs) | G(rt), 0, 0 }, { G(rd), 0, 0 }, false); break;
		case Op::daddi: generic(op, a, none, { G(rs), 0, 0 }, { G(rt), 0, 0 }, false); break;
		default: generic(op, a, none, { G(rs) | G(rt), 0, 0 }, none, false); break;   // (the traps)
		}
	}

	// the groups: accesses of a segment from one base value with known distances
	void group(size_t from, size_t to, int first_cons)
	{
		(void)first_cons;
		direct.clear(); before.clear();
		if (!feature(LEAN_GROUP) || !feature(LEAN_RAM)) return;
		struct Sym { uint32_t id; int32_t off; };
		Sym y[34]; uint32_t fresh = 0;
		for (Sym &x : y) x = { fresh++, 0 };
		std::map<std::pair<uint32_t, bool>, std::vector<Access>> groups;
		for (size_t k = from; k < to; k++)
		{
			const uint32_t op = w[k];
			const Op d = decode(op);
			const int rs = int(M_RS), rt = int(M_RT), rd = int(M_RD);
			int size = 0; bool store = false;
			switch (d)
			{
				case Op::lb: case Op::lbu: size = 1; break;
				case Op::lh: case Op::lhu: size = 2; break;
				case Op::lw: case Op::lwu: case Op::lwc1: size = 4; break;
				case Op::ld: case Op::ldc1: size = 8; break;
				case Op::sb: size = 1; store = true; break;
				case Op::sh: size = 2; store = true; break;
				case Op::sw: case Op::swc1: size = 4; store = true; break;
				case Op::sd: case Op::sdc1: size = 8; store = true; break;
				default: break;
			}
			if (size && rs && !(rs == 29 && feature(LEAN_STACK)) && (!store || trusted) && !job.slow->count(addr(k)))
				groups[{ y[rs].id, store }].push_back({ k, y[rs].id, y[rs].off + M_SIMM, size, store, rs });
			if (d == Op::addiu || d == Op::daddiu) { if (rt) y[rt] = rs ? Sym{ y[rs].id, y[rs].off + M_SIMM } : Sym{ fresh++, 0 }; continue; }
			if ((d == Op::daddu || d == Op::or_ || d == Op::addu) && (!rs || !rt)) { if (rd) y[rd] = rs || rt ? y[rs ? rs : rt] : Sym{ fresh++, 0 }; continue; }
			// (whatever else may write: both fields that can name a target, and HI and LO)
			const bool no_def = store || d == Op::lwc1 || d == Op::ldc1 || d == Op::cop1_arith || d == Op::mtc1 || d == Op::cache;
			if (no_def) continue;
			if ((op >> 26) == 0) { if (rd) y[rd] = { fresh++, 0 }; y[32] = { fresh++, 0 }; y[33] = { fresh++, 0 }; }
			else if (rt) y[rt] = { fresh++, 0 };
		}
		for (auto &g : groups)
		{
			std::vector<Access> &v = g.second;
			if (v.size() < 2) continue;
			// (an address the code makes itself is known to the compiler: nothing to share)
			int32_t lo_ = v[0].off, hi_ = v[0].off + v[0].size;
			const Access *big = &v[0];
			bool ok = true;
			for (const Access &x : v) { lo_ = std::min(lo_, x.off); hi_ = std::max(hi_, x.off + x.size); if (x.size > big->size) big = &x; }
			for (const Access &x : v) ok = ok && (x.off - big->off) % x.size == 0;
			if (!ok || hi_ - lo_ > 0x10000) continue;
			const Access &f = v[0];
			// the first access' register holds the base value plus (f.off - its immediate)
			const int32_t reg_off = f.off - int32_t(int16_t(w[f.at]));
			const uint32_t span = uint32_t(hi_ - lo_), bottom = 0x80000000u + (f.store ? job.code_top : 0), room = job.ram_size - (f.store ? job.code_top : 0);
			std::string x = fmt("r%d + 0x%Xu < 0x%Xu", f.reg, uint32_t(lo_ - reg_off) - bottom, room - span + 1);
			if (big->size > 1) x += fmt(" && !((r%d + 0x%Xu) & %d)", f.reg, uint32_t(big->off - reg_off) & uint32_t(big->size - 1), big->size - 1);
			before[f.at] = x;
			for (const Access &q : v) direct[q.at] = 1;
		}
	}

	// ---- the ends of a block
	int target_label(uint32_t pc) const
	{
		if (pc & 3) return -1;
		const int k = word_at(pc);
		return k >= 0 && label[size_t(k)] && hooked[size_t(k)] != 1 ? k : -1;
	}
	// on to an address known here, the variables kept if it is in the chunk
	std::string go(uint32_t pc, bool keep)
	{
		const int k = target_label(pc);
		if (k < 0) return leave(fmt("0x%08Xu", pc));
		const char *const on = hooked[size_t(k)] ? "ic >= 0 && c.hooks_idle" : "ic >= 0";
		if (keep)
		{
			std::string o = fmt("{ if (LEAN_LIKELY(%s)) goto L%d; ", on, k);
			cur->outs.push_back({ k, st, cur->ev.size() });
			return o + leave(fmt("0x%08Xu", pc)) + " }";
		}
		const std::string wb = write_back(st.dirty);
		return fmt("{%s if (LEAN_LIKELY(%s)) goto E%d; c.pc = 0x%08Xu; c.icount = ic + c.lean_bias; return; }", wb.c_str(), on, k, pc);
	}

	void walk(Segment &s)
	{
		cur = &s; t.clear(); st = s.in; cons = 0; next = "~0u";
		s.ev.clear(); s.outs.clear();
		size_t e = s.from;
		while (true)
		{
			const Flow f = flow_of(w[e]);
			if (ends_here(f) || branchy(f)) break;
			if (e + 1 < label.size() && label[e + 1]) break;
			e++;
		}
		// (the delay slot of a branch that is not a likely one always runs)
		const Flow f = flow_of(w[e]);
		group(s.from, branchy(f) ? (f == Flow::branch_likely ? e : e) : e + (ends_here(f) ? 0 : 1), 0);
		size_t k = s.from;
		for (; k < e || (k == e && !ends_here(f) && !branchy(f)); k++) { cons += cyc[k]; instruction(k); }
		const uint32_t a = addr(e), op = w[e];
		if (!ends_here(f) && !branchy(f))
		{
			// on into the next label's code, the same block still
			t += s.falls_in ? fmt("\tc.lean_pre = (c.lean_pre_ic == ic ? c.lean_pre : 0) + %d; ic -= %d; c.lean_pre_ic = ic;\n", cons, cons)
			                : fmt("\tc.lean_pre = %d; ic -= %d; c.lean_pre_ic = ic;\n", cons, cons);
			s.outs.push_back({ int(e + 1), st, s.ev.size() });
			s.text = t;
			return;
		}
		cons += cyc[e];
		t += fmt("\t// %08X: %08X  ", a, op) + disasm(a, op) + "\n";
		if (ends_here(f))
		{
			t += "\t{" + write_back(st.dirty) + fmt(" c.icount = ic; const int pre_ = lean_enter(c, 0x%08Xu, ~0u); %s(c, 0x%08Xu, 0x%08Xu); c.icount -= pre_ + %d; return; }\n", a, handler_name(decode(op)), op, a, cons);
			s.text = t;
			return;
		}
		const Op d = decode(op);
		const int rs = int(M_RS), rt = int(M_RT);
		const uint32_t dop = w[e + 1], fall = a + 8;
		const uint32_t target = f == Flow::jump ? (((a + 4) & 0xf0000000u) | (M_LIMM << 2)) : a + 4 + (uint32_t(M_SIMM) << 2);
		auto link = [&](int r) { if (r) { Event &q = event(); t += "\t" + set32(r, fmt("0x%08Xu", a + 8)) + "\n"; wrote(q, r, true); } };
		if (f == Flow::jump)
		{
			if (d == Op::jal) link(31);
			next = fmt("0x%08Xu", target);
			cons += cyc[e + 1];
			t += "\t// (delay slot)\n"; instruction(e + 1);
			t += fmt("\tic -= %d;\n\t", cons) + go(target, d == Op::j || !feature(LEAN_CHAIN) ? d == Op::j : false) + "\n";
			s.text = t;
			return;
		}
		if (f == Flow::jump_reg)
		{
			{ Event &q = event(); uses(q, rs); t += "\t{ const uint32_t to = " + lo(rs) + ";\n"; }
			if (d == Op::jalr) link(int(M_RD));
			next = "to";
			cons += cyc[e + 1];
			t += "\t// (delay slot)\n"; instruction(e + 1);
			t += fmt("\tic -= %d;", cons) + write_back(st.dirty);
			if (feature(LEAN_CHAIN))
			{
				std::string h;
				for (size_t q = 0; q < hooked.size(); q++) if (hooked[q]) h += fmt(" && to != 0x%08Xu", addr(q));
				if (pieces.size() == 1) t += fmt(" if (ic >= 0 && to - 0x%08Xu < 0x%Xu%s) { pc = to; goto again; }", pieces[0].pc, 4 * pieces[0].words, h.c_str());
				else t += fmt(" if (ic >= 0%s) { pc = to; goto again; }", h.c_str());
			}
			t += " c.pc = to; c.icount = ic + c.lean_bias; return; }\n";
			s.text = t;
			return;
		}
		// a conditional branch: linked first, then tested, then the delay slot
		if (d == Op::bltzal || d == Op::bgezal || d == Op::bltzall || d == Op::bgezall) link(31);
		std::string cond;
		{
			Event &q = event();
			auto both = [&](int r) { uses(q, r); uses(q, r, true); };
			switch (d)
			{
				case Op::beq: case Op::bne: case Op::beql: case Op::bnel:
				{
					both(rs); both(rt);
					const char *const is = d == Op::beq || d == Op::beql ? "==" : "!=";
					if (rs == rt) cond = d == Op::beq || d == Op::beql ? "true" : "false";
					else if (sx(rs) && sx(rt)) cond = lo(rs) + " " + is + " " + lo(rt);
					else if (!rs || !rt) cond = fmt("(%s | %s) %s 0", lo(rs + rt).c_str(), hi(rs + rt).c_str(), is);
					else cond = wide(rs) + " " + is + " " + wide(rt);
					break;
				}
				case Op::blez: case Op::blezl: both(rs); cond = sx(rs) ? "int32_t(" + lo(rs) + ") <= 0" : "int64_t(" + wide(rs) + ") <= 0"; break;
				case Op::bgtz: case Op::bgtzl: both(rs); cond = sx(rs) ? "int32_t(" + lo(rs) + ") > 0" : "int64_t(" + wide(rs) + ") > 0"; break;
				case Op::bltz: case Op::bltzl: case Op::bltzal: case Op::bltzall: uses(q, rs, true); cond = "int32_t(" + (sx(rs) ? lo(rs) : hi(rs)) + ") < 0"; break;
				case Op::bgez: case Op::bgezl: case Op::bgezal: case Op::bgezall: uses(q, rs, true); cond = "int32_t(" + (sx(rs) ? lo(rs) : hi(rs)) + ") >= 0"; break;
				case Op::bc1: { q.fpu = true; const int n = int((op >> 18) & 7); q.use.k = 1u << n; cond = fmt("%sk%d", ((op >> 16) & 1) ? "" : "!", n); break; }
				default: cond = "false"; break;   // (BC0: its condition is never set, MAME)
			}
		}
		if (f == Flow::branch_likely)
		{
			t += "\tif (!(" + cond + ")) { " + fmt("ic -= %d; ", cons) + go(fall, true) + " }\n";
			next = fmt("0x%08Xu", target);
			cons += cyc[e + 1];
			t += "\t// (delay slot)\n"; instruction(e + 1);
			t += fmt("\tic -= %d;\n\t", cons) + go(target, true) + "\n";
			s.text = t;
			return;
		}
		t += "\t{ const bool taken = " + cond + ";\n";
		next = fmt("(taken ? 0x%08Xu : ~0u)", target);
		if (d == Op::bc0) next = "~0u";
		cons += cyc[e + 1];
		t += "\t// (delay slot)\n"; instruction(e + 1);
		t += fmt("\tic -= %d;\n\tif (taken) ", cons) + go(target, true) + "\n\telse " + go(fall, true) + " }\n";
		(void)dop;
		s.text = t;
	}

	// ---- the whole
	void solve()
	{
		// forwards: what may have changed, what is sign-extended
		std::vector<size_t> work;
		for (size_t i = seg.size(); i-- > 0;) work.push_back(i);
		std::vector<uint8_t> queued(seg.size(), 1);
		while (!work.empty())
		{
			const size_t i = work.back();
			work.pop_back(); queued[i] = 0;
			Segment &s = seg[i];
			walk(s);
			const std::vector<Out> outs = s.outs;
			for (const Out &o : outs)
			{
				Segment &n = seg[size_t(seg_of[size_t(o.to)])];
				State m = o.st;
				if (n.reached) { m.dirty |= n.in.dirty; m.s &= n.in.s; m.stack = std::max(m.stack, n.in.stack); }
				if (n.reached && m == n.in) continue;
				n.reached = true; n.in = m;
				const size_t q = size_t(&n - &seg[0]);
				if (!queued[q]) { queued[q] = 1; work.push_back(q); }
			}
		}
		// backwards: what is read
		bool more = true;
		while (more)
		{
			more = false;
			for (size_t i = seg.size(); i-- > 0;)
			{
				Segment &s = seg[i];
				Regs live; uint64_t hi_ = 0; bool fp = false, sp = false; int lo_ = 0, up_ = 0;
				auto reach = [&](int a, int b) { if (a == b) return; if (!sp) { lo_ = a; up_ = b; sp = true; } else { lo_ = std::min(lo_, a); up_ = std::max(up_, b); } };
				size_t o = s.outs.size();
				auto edges = [&](size_t at) {
					while (o > 0 && s.outs[o - 1].events >= at)
					{
						const Segment &n = seg[size_t(seg_of[size_t(s.outs[o - 1].to)])];
						live |= n.live; hi_ |= n.live_hi; fp = fp || n.live_fpu; if (n.live_stack && !n.in.stack) reach(n.lo, n.hi);
						o--;
					}
				};
				edges(s.ev.size());
				for (size_t e = s.ev.size(); e-- > 0;)
				{
					const Event &v = s.ev[e];
					live = live.without(v.def); hi_ &= ~v.def.g;
					if (v.status) fp = false;
					live |= v.use; hi_ |= v.hi; fp = fp || v.fpu; if (v.moved) { lo_ += v.moved; up_ += v.moved; } reach(v.slo, v.shi);
					if (!sp) lo_ = up_ = 0;
					if (lo_ < -kStackMost || up_ > kStackMost) { no_stack = true; return; }
					edges(e);
				}
				if (!(live == s.live) || hi_ != s.live_hi || fp != s.live_fpu || sp != s.live_stack || lo_ != s.lo || up_ != s.hi) { s.live_stack = sp; s.lo = lo_; s.hi = up_; s.live = live; s.live_hi = hi_; s.live_fpu = fp; more = true; }
			}
		}
	}

	// a way in from outside the chunk's own branches
	std::string way_in(const Segment &s) const
	{
		const uint32_t a = addr(s.from);
		std::string o = fmt("E%zu:", s.from), bad;
		if (s.live_fpu) o += fmt(" if (LEAN_UNLIKELY((uint32_t(c.cpr0[COP0_Status]) & kLeanFpu) != kLeanFpu)) { c.pc = 0x%08Xu; c.icount = ic + c.lean_bias; c.resume = 1; return; }", a);
		if (s.live_stack && !s.in.stack)
		{
			const uint32_t from = 0x80000000u + (trusted ? job.code_top : 0) - uint32_t(s.lo & ~7), to = 0x80000000u + job.ram_size - uint32_t((s.hi + 7) & ~7) + 8;
			o += fmt(" { const uint32_t sp = uint32_t(c.r[29]); if (LEAN_UNLIKELY((sp >> 3 | sp << 29) - 0x%08Xu >= 0x%Xu)) { c.pc = 0x%08Xu; c.icount = ic + c.lean_bias; c.resume = 1; return; } }", from >> 3, (to - from) >> 3, a);
		}
		for (int i = 1; i < 34; i++)
		{
			const bool l = s.live.g >> i & 1, h = s.live_hi >> i & 1, sure = s.in.s >> i & 1;
			if (!l && !h) continue;
			o += fmt(" r%d = uint32_t(c.r[%d]);", i, i);
			if (h || sure) o += fmt(" h%d = uint32_t(c.r[%d] >> 32);", i, i);
			if (sure) bad += fmt("%s(h%d ^ lsx(r%d))", bad.empty() ? "" : " | ", i, i);
		}
		for (int i = 0; i < 32; i++) if (s.live.f >> i & 1) o += fmt(" f%d = *lfp(c, %d);", i, i);
		for (int i = 0; i < 8; i++) if (s.live.k >> i & 1) o += fmt(" k%d = c.cf1[%d];", i, i);
		if (!bad.empty()) o += " if (LEAN_UNLIKELY(" + bad + fmt(")) { c.pc = 0x%08Xu; c.icount = ic + c.lean_bias; c.resume = 1; return; }", a);
		return o + fmt(" goto L%zu;\n", s.from);
	}
};

} // namespace

size_t lean_cut(const std::vector<uint32_t> &words, size_t run, size_t from)
{
	constexpr size_t kLeast = 256, kMost = 1536, kFar = 1024;
	if (run - from <= kLeast) return run;
	const size_t end = std::min(run, from + kMost + kFar);
	// how many branches lead across the place before each word
	std::vector<int> cross(end - from + 2, 0);
	for (size_t k = from; k < end; k++)
	{
		const uint32_t op = words[k];
		const Flow f = flow_of(op);
		int64_t to;
		if (f == Flow::branch || f == Flow::branch_likely) to = int64_t(k) + 1 + M_SIMM;
		else if (decode(op) == Op::j) continue;   // (a routine's last jump, as often as one inside it: no reason to keep them together)
		else continue;
		const int64_t a = std::min<int64_t>(int64_t(k), to), b = std::max<int64_t>(int64_t(k) + 1, to);
		if (b - a > int64_t(kFar)) continue;
		const int64_t lo = std::max<int64_t>(a + 1, int64_t(from)), hi = std::min<int64_t>(b, int64_t(end));
		if (lo <= hi) { cross[size_t(lo) - from]++; cross[size_t(hi) + 1 - from]--; }
	}
	size_t spare = 0;
	int n = 0;
	for (size_t t = from; t < end && t < from + kMost; t++)
	{
		n += cross[t - from];
		if (t < from + kLeast || t < 2) continue;
		const uint32_t before = words[t - 2];
		if (!branchy(flow_of(before))) continue;
		spare = t;
		if (n == 0 && (decode(before) == Op::jr || decode(before) == Op::j)) return t;
	}
	if (end == run && run <= from + kMost) return run;
	return spare ? spare : std::min(run, from + kMost);
}

void lean_emit(const LeanJob &job, std::string &o, std::string &table, std::string &chunks, size_t words_at, size_t chunk,
               const std::unordered_map<uint32_t, Mips3::Hotspot> &hot, const std::vector<LeanPiece> &pieces, const std::vector<uint32_t> &w,
               const std::vector<uint8_t> &entry_in, const char *fname, bool trusted)
{
	const size_t len = w.size();
	std::vector<uint8_t> entry = entry_in;
	std::vector<int> end(len, -1);
	std::vector<uint8_t> first(len + 1, 0);   // (a piece begins)
	{ size_t at = 0; for (const LeanPiece &p : pieces) { first[at] = 1; at += p.words; } first[len] = 1; }
	for (size_t k = len; k-- > 0;)
	{
		const Flow f = flow_of(w[k]);
		if (ends_here(f)) end[k] = int(k);
		else if (branchy(f)) end[k] = !first[k + 1] ? int(k + 1) : -1;
		else end[k] = !first[k + 1] ? end[k + 1] : -1;
	}
	Emitter m(job, pieces, w, trusted);
	m.cyc.resize(len); m.label.assign(len, 0); m.hooked.assign(len, 0); m.seg_of.assign(len, -1);
	std::string hooks; size_t nhooks = 0;
	for (size_t k = 0; k < len; k++)
	{
		const uint32_t a = m.addr(k);
		auto h = hot.find(a);
		m.cyc[k] = 1 + (h != hot.end() && h->second.opcode == w[k] ? int(h->second.cycles) : 0);
		if (std::binary_search(job.hooks.begin(), job.hooks.end(), a)) { m.hooked[k] = std::binary_search(job.idle_hooks.begin(), job.idle_hooks.end(), a) ? 2 : 1; hooks += fmt("0x%08Xu, ", a); nhooks++; }
		const uint32_t t = w[k] >> 26;
		if (t == 0x11 || t == 0x13 || t == 0x31 || t == 0x35 || t == 0x39 || t == 0x3d) m.has_fpu = true;
	}
	// a way in that only a number in memory speaks for, in the middle of straight code, is left to the interpreter
	bool runs_on = false;
	for (size_t k = 0; k < len; k++)
	{
		if (first[k]) runs_on = false;
		if (entry[k] == 1 && runs_on && !job.strong->count(m.addr(k))) entry[k] = 2;
		if (entry[k] == 3 && runs_on && !job.strong->count(m.addr(k))) entry[k] = 0;
		m.label[k] = (entry[k] == 1 || entry[k] == 3) && end[k] >= 0;
		if (m.label[k]) runs_on = true;
		if (ends_here(flow_of(w[k])) || (!first[k] && branchy(flow_of(w[k - 1])) && runs_on)) runs_on = false;
		if (!first[k] && branchy(flow_of(w[k - 1])) && m.label[k]) runs_on = !ends_here(flow_of(w[k]));   // (begun at a delay slot: straight on)
	}
	for (size_t k = 0; k < len; k++)
		if (m.label[k])
		{
			m.seg_of[k] = int(m.seg.size());
			m.seg.emplace_back();
			m.seg.back().from = k;
		}
	// (which are run into from above)
	for (auto &s : m.seg)
	{
		size_t e = s.from;
		while (!ends_here(flow_of(w[e])) && !branchy(flow_of(w[e])) && !m.label[e + 1]) e++;
		if (!ends_here(flow_of(w[e])) && !branchy(flow_of(w[e]))) m.seg[size_t(m.seg_of[e + 1])].falls_in = true;
	}
	m.solve();
	if (m.no_stack) { for (auto &s : m.seg) { s.in = State(); s.reached = false; s.live = Regs(); s.live_hi = 0; s.live_fpu = s.live_stack = false; s.lo = s.hi = 0; } m.solve(); }
	o += fmt("static void %s(Mips3 &c)\n{\n", fname);
	{
		uint64_t g = 0; uint32_t f = 0, k = 0;
		for (const auto &s : m.seg)
			for (const Event &e : s.ev) { g |= e.use.g | e.hi | e.def.g; f |= e.use.f | e.def.f; k |= e.use.k | e.def.k; }
		for (int i = 1; i < 34; i++) if (g >> i & 1) o += fmt("\tuint32_t r%d, h%d;\n", i, i);
		for (int i = 0; i < 32; i++) if (f >> i & 1) o += fmt("\tfloat f%d;\n", i);
		for (int i = 0; i < 8; i++) if (k >> i & 1) o += fmt("\tbool k%d;\n", i);
	}
	o += "\tuint8_t *const ram = c.lean_ram; (void)ram;\n\tint ic = c.icount - c.lean_bias;\n\tuint32_t pc = c.pc;\n";
	if (m.feature(LEAN_CHAIN)) o += "\tgoto again; again:\n";
	// (turned right by two: an odd address is no case)
	o += fmt("\tpc -= 0x%08Xu;\n\tswitch (pc >> 2 | pc << 30)\n\t{\n", pieces[0].pc);
	for (const auto &s : m.seg)
		if (m.word_at(m.addr(s.from)) == int(s.from)) o += fmt("\tcase 0x%Xu: goto E%zu;\n", (m.addr(s.from) - pieces[0].pc) >> 2 & 0x3fffffffu, s.from);
	o += fmt("\tdefault: c.pc = pc + 0x%08Xu;", pieces[0].pc) + " c.icount = ic + c.lean_bias; return;\n\t}\n";
	for (const auto &s : m.seg)
	{
		o += fmt("L%zu:\n", s.from) + s.text;
		if (s.text.empty()) o += "\t;\n";
	}
	for (const auto &s : m.seg) o += m.way_in(s);
	o += "}\n";
	if (nhooks) o += fmt("static const uint32_t kHooks%zu[] = { ", chunk) + hooks + "};\n";
	for (size_t k = 0; k < len; k++)
		if (entry[k] && entry[k] != 3 && end[k] >= 0)
			table += entry[k] == 1 ? fmt("\t{0x%08Xu, %d, kWords + %zu, &%s, kChain + %zu},\n", m.addr(k), end[k] - int(k) + 1, words_at + k, fname, words_at)
			                       : fmt("\t{0x%08Xu, %d, kWords + %zu, nullptr, nullptr},\n", m.addr(k), end[k] - int(k) + 1, words_at + k);
	size_t at = 0;
	for (size_t i = 0; i < pieces.size(); i++)
	{
		chunks += fmt("\t{0x%08Xu, %u, kWords + %zu, kChain + %zu, 0x%Xu, ", pieces[i].pc, pieces[i].words, words_at + at, words_at, trusted && m.feature(LEAN_RAM) ? job.code_top : 0);
		chunks += (nhooks && !i ? fmt("kHooks%zu, %zu", chunk, nhooks) : std::string("nullptr, 0")) + fmt(", %zu},\n", pieces.size() - i);
		at += pieces[i].words;
	}
}

} // namespace mips
