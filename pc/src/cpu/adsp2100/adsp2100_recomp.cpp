// The recompiler of the DCS sound board's program: C++ made from the user's sound ROMs, compiled into the program.
//
// The same way as the main CPU's (tms320c3x_recomp.cpp): the headless tool runs the game, the translator makes the blocks
// of the sound program as it is booted and runs (adsp2100_jit.hxx), every block is kept, and recomp_write() writes each
// as a C++ function - what jit_compile emits for it, instruction for instruction, with the core's routines called by name
// and the decoded operands as constants. The generated files include the core a second time under a name of their own,
// so the compiler builds the routines into the blocks. At run time a block of the recompiled program is used where the
// translator would make one from the same words with the same ends of DO UNTIL loops in it; everything else is translated
// as before.
#include "adsp2100.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
AdspRecompSet *&set_head() { static AdspRecompSet *head = nullptr; return head; }

// (made again after a set is registered: a module loaded at run time adds its sets)
bool g_index_stale = true;
const std::unordered_multimap<uint32_t, const AdspRecompBlock *> &recomp_index()
{
	static std::unordered_multimap<uint32_t, const AdspRecompBlock *> index;
	if (g_index_stale)
	{
		g_index_stale = false;
		index.clear();
		for (const AdspRecompSet *s = set_head(); s; s = s->next)
			for (size_t i = 0; i < s->count; i++) index.emplace(s->blocks[i].pc, &s->blocks[i]);
	}
	return index;
}

// every address inside a recompiled block -> the block and the instruction's place in it
bool g_parts_stale = true;
const std::unordered_multimap<uint32_t, std::pair<const AdspRecompBlock *, int>> &recomp_parts_index()
{
	static std::unordered_multimap<uint32_t, std::pair<const AdspRecompBlock *, int>> index;
	if (g_parts_stale)
	{
		g_parts_stale = false;
		index.clear();
		for (const AdspRecompSet *s = set_head(); s; s = s->next)
			for (size_t i = 0; i < s->count; i++)
				for (uint32_t k = 0; k < s->blocks[i].count; k++) index.emplace(s->blocks[i].pc + k, std::make_pair(&s->blocks[i], int(k)));
	}
	return index;
}

std::string ident(const char *name)
{
	std::string r;
	for (const char *p = name; *p; p++) r += (std::isalnum(uint8_t(*p)) ? *p : '_');
	return r;
}
uint32_t hash32(const std::string &s)
{
	uint32_t h = 2166136261u;
	for (char ch : s) { h ^= uint8_t(ch); h *= 16777619u; }
	return h;
}
uint32_t bits(uint32_t x, int n, int w) { return (x >> n) & ((1u << w) - 1); }
}

void adsp_recomp_register(AdspRecompSet *set) { set->next = set_head(); set_head() = set; g_index_stale = g_parts_stale = true; }
const AdspRecompSet *adsp_recomp_sets() { return set_head(); }

bool adsp21xx_device::RecompKey::operator<(const RecompKey &o) const
{
	if (pc != o.pc) return pc < o.pc;
	if (count != o.count) return count < o.count;
	if (loopmask != o.loopmask) return loopmask < o.loopmask;
	return std::memcmp(words, o.words, count * sizeof(uint32_t)) < 0;
}

void (*adsp21xx_device::recomp_find(const JitBlock &blk))(adsp21xx_device *)
{
	if (!set_head()) return nullptr;
	// The ends of DO UNTIL loops: the same ones, or more of them. The recompiler knows every DO UNTIL of the program, the
	// running game only the ones it has come to; a test at an address no loop on the stack ends at does nothing.
	const auto range = recomp_index().equal_range(blk.pc);
	const AdspRecompBlock *more = nullptr;
	for (auto it = range.first; it != range.second; ++it)
	{
		const AdspRecompBlock *b = it->second;
		if (b->count != blk.count || (blk.loopmask & ~b->loopmask) != 0 || std::memcmp(b->words, blk.words, size_t(blk.count) * sizeof(uint32_t)) != 0) continue;
		if (b->loopmask == blk.loopmask) return b->fn;
		more = b;
	}
	return more ? more->fn : nullptr;
}

// A run of a recompiled block's instructions for the block formed at blk.pc: the block that has this address in it, with
// the same words and the same ends of DO UNTIL loops from there on, for as many instructions as both have.
const AdspRecompBlock *adsp21xx_device::recomp_find_part(const JitBlock &blk, int &from, int &to)
{
	if (!set_head()) return nullptr;
	const auto range = recomp_parts_index().equal_range(blk.pc);
	for (auto it = range.first; it != range.second; ++it)
	{
		const AdspRecompBlock *b = it->second.first;
		const int k = it->second.second, m = std::min(int(blk.count), int(b->count) - k);
		const uint32_t ends = m >= 32 ? ~0u : (1u << m) - 1;
		if ((blk.loopmask & ~(b->loopmask >> k) & ends) != 0) continue;   // (the same ends of loops, or more: see recomp_find)
		if (std::memcmp(b->words + k, blk.words, size_t(m) * sizeof(uint32_t)) != 0) continue;
		from = k; to = k + m;
		return b;
	}
	return nullptr;
}

void adsp21xx_device::recomp_keep()
{
	for (size_t i = 1; i < m_jit_blocks.size(); i++)
	{
		const JitBlock &b = m_jit_blocks[i];
		if (b.count == 0) continue;
		RecompKey k{};
		k.pc = b.pc; k.count = b.count; k.loopmask = b.loopmask;
		std::memcpy(k.words, b.words, sizeof(k.words));
		m_recomp_kept.push_back(k);
	}
}

// One block as C++: what jit_compile emits for it (adsp2100_jit.hxx), statement for statement.
//
// part: the block's second function instead, `<name>_p(core, from, to)`: any run of its instructions, from one of them up
// to another (not included) - the single instruction at the end of a time slice, the rest of a block a slice ended in -
// so that those are not translated while the game runs either (recomp_find_part). The same statements; the instructions
// not counted yet are a variable there (`pend`), and after each instruction the run may end as a block ends.
static void emit_block(std::string &o, const adsp21xx_device::RecompKey &k, const char *fname, bool is2181, bool part)
{
	char line[512];
	auto put = [&](const char *fmt, auto... a) { std::snprintf(line, sizeof(line), fmt, a...); o += line; };
	const int n = int(k.count);
	int pending = 0;
	bool pc_current = false;
	// the instructions of the block that have run and are not counted yet, as the generated code names them
	auto P = [&]() { return part ? std::string("pend") : std::to_string(pending); };
	if (part)
	{
		put("static void %s_p(adsp21xx_device *core, int from, int to)\n{\n\tD *const c = reinterpret_cast<D *>(core);\n\tint pend = 0;\n\t(void)to;\n\tswitch (from)\n\t{\n", fname);
		for (int i = 0; i < n; i++) put("\tcase %d: goto L%d;\n", i, i);
		o += "\tdefault: return;\n\t}\n";
	}
	else put("static void %s(adsp21xx_device *core)\n{\n\tD *const c = reinterpret_cast<D *>(core);\n", fname);
	auto write_may_interrupt = [&](uint32_t grp, uint32_t reg) { return grp == 3 && (reg == 0x03 || reg == 0x04 || reg == 0x0c); };
	// a register's value as an expression / a register written with one
	auto read_reg = [&](uint32_t grp, uint32_t reg) -> std::string {
		char t[64];
		if (grp == 3 && reg > 7) std::snprintf(t, sizeof(t), "c->j_rd3(%u, %s)", reg, P().c_str());
		else std::snprintf(t, sizeof(t), "c->read_reg%u(%u)", grp, reg);
		return t;
	};
	auto write_reg = [&](uint32_t grp, uint32_t reg, const std::string &v) {
		if (grp == 3 && !(reg == 0x00 || reg == 0x06 || reg == 0x07 || reg == 0x0d)) put("\tc->j_wr3(%u, %s, %s);\n", reg, v.c_str(), P().c_str());
		else put("\tc->write_reg%u(%u, %s);\n", grp, reg, v.c_str());
	};
	auto cond = [&](uint32_t cc) -> std::string {
		char t[96];
		if (cc == 14) std::snprintf(t, sizeof(t), "c->j_cond14()");
		else std::snprintf(t, sizeof(t), "c->m_condition_table[(%u << 8) | c->m_astat]", cc);
		return t;
	};
	auto arith = [&](uint32_t top) { return (top & 2) ? ((top & 4) ? "alu_op_af" : "alu_op_ar") : ((top & 4) ? "mac_op_mf" : "mac_op_mr"); };
	for (int i = 0; i < n; i++)
	{
		const uint32_t op = k.words[i], a = k.pc + uint32_t(i), top = (op >> 16) & 0xff;
		const bool flow = top == 0x03 || top == 0x0a || top == 0x0b || (top >= 0x18 && top <= 0x1f) || (top == 0x02 && (op & 0x8000));
		const bool generic = (top >= 0x01 && top <= 0x09 && !(top == 0x02 && (op & 0x8000))) || top == 0x0b || top == 0x0c ||
			(is2181 && top >= 0x20 && top <= 0x2f);
		const bool irq_write = (top == 0x0d && write_may_interrupt(bits(op, 10, 2), bits(op, 4, 4))) ||
			(top >= 0x30 && top <= 0x3f && write_may_interrupt((top >> 2) & 3, bits(op, 0, 4))) ||
			(top >= 0x80 && top <= 0x8f && write_may_interrupt((top >> 2) & 3, bits(op, 0, 4)));
		const bool loop_end = (k.loopmask >> i) & 1;
		const bool data_write_op = ((top == 0x12 || top == 0x13) && (op & 0x8000)) || (top >= 0x68 && top <= 0x6f) || (top >= 0x78 && top <= 0x7f) ||
			(top >= 0x90 && top <= 0xbf);
		// a read of data memory: the board may end the time slice there (the polling address eats cycles: m_jit_break 2)
		const bool data_read_op = ((top == 0x12 || top == 0x13) && !(op & 0x8000)) || (top >= 0x60 && top <= 0x67) ||
			(top >= 0x70 && top <= 0x77) || (top >= 0x80 && top <= 0x8f) || top >= 0xc0;
		const bool full = generic || irq_write;
		const bool pc_matters = flow || full || loop_end || (top >= 0x14 && top <= 0x17);
		const bool may_leave = (full || loop_end) && !flow;
		if (part) put("L%d:\n", i);
		put("\t// %04X: %06X\n", a, op);
		if (part) { if (flow || full) o += "\tc->m_icount -= pend; pend = 0;\n"; }
		else if ((flow || full) && pending) { put("\tc->m_icount -= %d;\n", pending); pending = 0; }
		if (pc_matters) put("\tc->m_pc = 0x%04X;\n", a + 1);
		pc_current = pc_matters;
		if (loop_end) put("\tif (c->m_loop == 0x%04X) c->j_loop_end();\n", a);

		if (generic) put("\tc->m_ppc = 0x%04X; c->j_generic(0x%06Xu);\n", a, op);
		else if (top == 0x00) {}
		else if (top == 0x02) put("\tc->m_idle = 1; c->m_icount = 0;\n");
		else if (top == 0x0a) put("\tif (%s) c->j_ret(%u);\n", cond(bits(op, 0, 4)).c_str(), bits(op, 4, 1));
		else if (top == 0x0d)
		{
			put("\t{ const int32_t v = %s;\n", read_reg(bits(op, 8, 2), bits(op, 0, 4)).c_str());
			write_reg(bits(op, 10, 2), bits(op, 4, 4), "v");
			put("\t}\n");
		}
		else if (top == 0x0e) put("\tif (%s) c->shift_op(0x%06Xu);\n", cond(bits(op, 0, 4)).c_str(), op);
		else if (top == 0x0f) put("\tc->shift_op_imm(0x%06Xu);\n", op);
		else if (top == 0x10)
		{
			put("\tc->shift_op(0x%06Xu);\n\t{ const int32_t v = %s;\n", op, read_reg(0, bits(op, 0, 4)).c_str());
			write_reg(0, bits(op, 4, 4), "v");
			put("\t}\n");
		}
		else if (top >= 0x11 && top <= 0x13)
		{
			const char *rdf = top == 0x11 ? "j_pr2" : top == 0x12 ? "j_dr1" : "j_dr2";
			const char *wrf = top == 0x11 ? "j_pw2" : top == 0x12 ? "j_dw1" : "j_dw2";
			if (op & 0x8000) put("\tc->%s(0x%06Xu, %s, %s);\n\tc->shift_op(0x%06Xu);\n", wrf, op, read_reg(0, bits(op, 4, 4)).c_str(), P().c_str(), op);
			else
			{
				put("\tc->shift_op(0x%06Xu);\n\t{ const int32_t v = int32_t(c->%s(0x%06Xu, %s));\n", op, rdf, op, P().c_str());
				write_reg(0, bits(op, 4, 4), "v");
				put("\t}\n");
			}
		}
		else if (top >= 0x14 && top <= 0x17) put("\tc->j_do_until(0x%05Xu);\n", op & 0x3ffff);
		else if (top >= 0x18 && top <= 0x1b)
		{
			const uint32_t target = bits(op, 4, 14);
			put("\tif (%s)\n\t{\n\t\tc->m_pc = 0x%04X;\n", cond(bits(op, 0, 4)).c_str(), target);
			if (target <= a && a - target <= 6) put("\t\tc->m_ppc = 0x%04X; c->j_jump_taken(0x%06Xu);\n", a, op);
			put("\t}\n");
		}
		else if (top >= 0x1c && top <= 0x1f) put("\tif (%s) { c->j_push_pc(); c->m_pc = 0x%04X; }\n", cond(bits(op, 0, 4)).c_str(), bits(op, 4, 14));
		else if (top >= 0x20 && top <= 0x27) put("\tif (%s) c->%s(0x%06Xu);\n", cond(bits(op, 0, 4)).c_str(), arith(top), op);
		else if (top >= 0x28 && top <= 0x2f)
		{
			put("\t{ const int32_t v = %s;\n\tc->%s(0x%06Xu);\n", read_reg(0, bits(op, 0, 4)).c_str(), arith(top), op);
			write_reg(0, bits(op, 4, 4), "v");
			put("\t}\n");
		}
		else if (top >= 0x30 && top <= 0x3f)
		{
			char v[24]; std::snprintf(v, sizeof(v), "%d", util::sext(op >> 4, 14));
			write_reg((top >> 2) & 3, bits(op, 0, 4), v);
		}
		else if (top >= 0x40 && top <= 0x4f) { char v[24]; std::snprintf(v, sizeof(v), "%u", bits(op, 4, 16)); write_reg(0, bits(op, 0, 4), v); }
		else if (top >= 0x50 && top <= 0x7f)
		{
			const char *rdf = top < 0x60 ? "j_pr2" : top < 0x70 ? "j_dr1" : "j_dr2";
			const char *wrf = top < 0x60 ? "j_pw2" : top < 0x70 ? "j_dw1" : "j_dw2";
			if (top & 8) put("\tc->%s(0x%06Xu, %s, %s);\n\tc->%s(0x%06Xu);\n", wrf, op, read_reg(0, bits(op, 4, 4)).c_str(), P().c_str(), arith(top), op);
			else
			{
				put("\tc->%s(0x%06Xu);\n\t{ const int32_t v = int32_t(c->%s(0x%06Xu, %s));\n", arith(top), op, rdf, op, P().c_str());
				write_reg(0, bits(op, 4, 4), "v");
				put("\t}\n");
			}
		}
		else if (top >= 0x80 && top <= 0x8f)
		{
			put("\t{ const int32_t v = int32_t(c->j_dread(0x%04X, %s));\n", bits(op, 4, 14), P().c_str());
			write_reg((top >> 2) & 3, bits(op, 0, 4), "v");
			put("\t}\n");
		}
		else if (top >= 0x90 && top <= 0x9f) put("\tc->j_dwrite(0x%04X, uint32_t(%s), %s);\n", bits(op, 4, 14), read_reg((top >> 2) & 3, bits(op, 0, 4)).c_str(), P().c_str());
		else if (top >= 0xa0 && top <= 0xaf) put("\tc->j_dw1(0x%06Xu, %u, %s);\n", op, bits(op, 4, 16), P().c_str());
		else if (top >= 0xb0 && top <= 0xbf) put("\tc->j_dw2(0x%06Xu, %u, %s);\n", op, bits(op, 4, 16), P().c_str());
		else
		{
			static const char *const xr[4] = {"ax0", "ax1", "mx0", "mx1"}, *const yr[4] = {"ay0", "ay1", "my0", "my1"};
			put("\tc->%s(0x%06Xu);\n", (top & 2) ? "alu_op_ar" : "mac_op_mr", op);
			put("\tc->m_core.%s.u = uint16_t(c->j_dr1(0x%06Xu, %s));\n", xr[(top >> 2) & 3], op, P().c_str());
			put("\tc->m_core.%s.u = uint16_t(c->j_pr2(0x%06Xu, %s));\n", yr[(top >> 4) & 3], op >> 4, P().c_str());
		}

		pending++;
		if (part) o += "\tpend++;\n";
		if (i + 1 == n || part)
		{
			// the block's end (in a run: after any instruction, when the run ends there): its instructions are counted
			if (i + 1 == n) put("\tc->m_icount -= %s;\n", P().c_str());
			else put("\tif (to == %d)\n\t{\n\t\tc->m_icount -= pend;\n", i + 1);
			const char *in = i + 1 == n ? "\t" : "\t\t";
			if (data_write_op && !pc_current) put("%sif (c->m_jit_break == 1) return;\n", in);   // (2: the slice ended - the block ends here)
			if (!pc_current) put("%sc->m_pc = 0x%04X;\n", in, a + 1);
			if (i + 1 != n) o += "\t\treturn;\n\t}\n";
		}
		if (i + 1 != n)
		{
			if (may_leave) put("\tif (c->m_pc != 0x%04X) { c->m_icount -= %s; return; }\n", a + 1, P().c_str());
			// (m_jit_break 1: the CPU was restarted; 2: the slice ended - on at the next instruction)
			if (data_write_op || data_read_op) put("\tif (c->m_jit_break) { c->m_icount -= %s; if (c->m_jit_break == 2) c->m_pc = 0x%04X; return; }\n", P().c_str(), a + 1);
		}
	}
	o += "}\n";
}

// The places of the members the blocks use, as the checks a generated file makes when it is compiled; and a number made
// of them and the object's size, which a set carries: a module made by another build of the program is not loaded
// (recomp_module.cpp).
std::string adsp21xx_device::recomp_layout_text()
{
	char buf[256];
	std::string layout;
#define RC_AT(m) std::snprintf(buf, sizeof(buf), "\tstatic_assert(offsetof(D, " #m ") == %zu, \"the core's layout: " #m "\");\n", offsetof(adsp21xx_device, m)); layout += buf;
	ADSP_RC_LAYOUT(RC_AT)
#undef RC_AT
	return layout;
}

uint32_t adsp21xx_device::recomp_layout()
{
	uint32_t h = rc_layout::kSeed;
#define RC_AT(m) h = rc_layout::mix(h, uint32_t(offsetof(adsp21xx_device, m)));
	ADSP_RC_LAYOUT(RC_AT)
#undef RC_AT
	return rc_layout::mix(h, uint32_t(sizeof(adsp21xx_device)));
}

// The layout function a generated file holds: the module computes the number itself, with its own compiler (see
// cpu/recomp_layout.h); a module generated on another machine than the one it is compiled for still fits.
static std::string rc_layout_function(const char *const *members, size_t n)
{
	std::string o = "\tstatic uint32_t layout()\n\t{\n\t\tuint32_t h = rc_layout::kSeed;\n";
	for (size_t i = 0; i < n; i++) o += std::string("\t\th = rc_layout::mix(h, uint32_t(offsetof(D, ") + members[i] + ")));\n";
	return o + "\t\treturn rc_layout::mix(h, uint32_t(sizeof(D)));\n\t}\n";
}
// what the generated files say about the program's std::function (the copy of the core keeps the program's as storage):
// on Windows the program's sizes as numbers (the program is MSVC's, the module Zig's); elsewhere the module's compiler
// is the program's, and the target's own sizes are right on any machine the files are made on
static std::string rc_function_defines(size_t size, size_t align)
{
#ifdef _WIN32
	char buf[160];
	std::snprintf(buf, sizeof(buf), "#define CRUISN_RC_COPY\n#define CRUISN_RC_FUNCTION_SIZE %zu\n#define CRUISN_RC_FUNCTION_ALIGN %zu\n", size, align);
	return buf;
#else
	(void)size; (void)align;
	return "#include <functional>\n#define CRUISN_RC_COPY\n#define CRUISN_RC_FUNCTION_SIZE sizeof(std::function<void()>)\n#define CRUISN_RC_FUNCTION_ALIGN alignof(std::function<void()>)\n";
#endif
}


// The code the run did not reach. The translator makes a block of the sound program when it is first run, so the
// recompiler had only what its run played: the sounds of one race. Every other sound's code was translated when it was
// first heard (30 to 140 blocks in a longer game). From every block that ran and is still in memory as it ran, the jumps,
// the calls and the word after it are followed and made into blocks, and so on from those. A DO UNTIL found on the way
// names a loop's end, which the blocks made before do not test for: then everything is made once more.
// This is done at the end of the run and every 256 time slices during it: the program memory does not stay as it is (the
// loader runs again when the game resets the sound board, another way than at power-on, and is written over).
// A block made here is the one the run loop would make at that address, and is entered in its table.
// Routines that are reached through a register only (a sound command's, 2E2 to 312 in Cruis'n USA) are not found by
// following. At the end of the run the program's code is found in its memory, not from what ran (see below): in every
// stretch of 64 words that is code, the word after each instruction that ends a block begins one too, and its jump's or
// call's target, and what is left gets blocks of its own.
void adsp21xx_device::recomp_follow(bool report)
{
	if (!m_jit_mem) return;
	std::vector<RecompKey> ran(m_recomp_kept.begin(), m_recomp_kept.end());
	for (size_t i = 1; i < m_jit_blocks.size(); i++)
	{
		const JitBlock &b = m_jit_blocks[i];
		if (b.count == 0) continue;
		RecompKey k{};
		k.pc = b.pc; k.count = b.count; k.loopmask = b.loopmask;
		std::memcpy(k.words, b.words, sizeof(k.words));
		ran.push_back(k);
	}
	size_t made = 0, seeds = 0, filled = 0, ran_outside = 0;
	constexpr uint32_t kStretch = 64;
	std::vector<uint8_t> code(0x4000 / kStretch, 0);
	auto pm = [&](uint32_t a) -> const uint32_t * { const uint32_t *page = m_bus->ppage[a >> PAGE_SHIFT]; return page ? page + (a & (PAGE_WORDS - 1)) : nullptr; };
	// a jump or a call with its address (also the one on the flag input)
	auto target = [](uint32_t op, uint32_t &t) {
		const uint32_t top = (op >> 16) & 0xff;
		if (top == 0x03) { t = ((op >> 4) & 0x0fff) | ((op << 10) & 0x3000); return true; }
		if (top >= 0x18 && top <= 0x1f) { t = (op >> 4) & 0x3fff; return true; }
		return false;
	};
	if (report)
	{
		// At the end of the run: where the program has code, found in its memory alone (as the main program's is,
		// tms320c3x_device::recomp_follow). A stretch of 64 words is code when it has a return (RTS, RTI: 0A000Fh,
		// 0A001Fh - the program memory also holds data, and one word in thirty of it reads as a jump, but none as these),
		// when it holds an interrupt vector, or when a jump or a call in a stretch with a return leads to it; and so is
		// what lies between two of them less than 512 words apart (the tables of calls a sound command jumps into through
		// a register have no return of their own).
		std::vector<uint8_t> has_return(code.size(), 0);
		for (uint32_t a = 0; a < 0x4000; a++) if (const uint32_t *w = pm(a)) if (*w == 0x0a000fu || *w == 0x0a001fu) code[a / kStretch] = has_return[a / kStretch] = 1;
		for (uint32_t v = 0; v < 0x20; v += 4) code[v / kStretch] = 1;
		for (bool more = true; more;)
		{
			more = false;
			for (uint32_t a = 0; a < 0x4000; a++)
			{
				const uint32_t *w = pm(a);
				uint32_t t;
				if (w && has_return[a / kStretch] && target(*w, t) && !code[t / kStretch]) { code[t / kStretch] = 1; more = true; }
			}
		}
		constexpr size_t kGap = 8;
		for (size_t a = 0, last = ~size_t(0); a < code.size(); a++)
		{
			if (code[a] != 1) continue;
			if (last != ~size_t(0) && a - last - 1 < kGap) for (size_t g = last + 1; g < a; g++) code[g] = 2;
			last = a;
		}
	}
	for (bool again = true; again;)
	{
		std::vector<uint8_t> seen(0x4000, 0), covered(0x4000, 0);
		std::vector<uint32_t> work;
		auto add = [&](uint32_t a) { a &= 0x3fff; if (!seen[a]) { seen[a] = 1; work.push_back(a); } };
		seeds = ran_outside = 0;
		for (const RecompKey &k : ran)
		{
			const uint32_t *page = m_bus->ppage[k.pc >> PAGE_SHIFT];
			if (!page || (k.pc & (PAGE_WORDS - 1)) + k.count > PAGE_WORDS) continue;
			if (std::memcmp(page + (k.pc & (PAGE_WORDS - 1)), k.words, k.count * sizeof(uint32_t)) != 0) continue;   // (the boot loader's, written over since)
			if (!seen[k.pc & 0x3fff]) { seeds++; if (report && !code[(k.pc & 0x3fff) / kStretch]) ran_outside++; }
			add(k.pc);
		}
		if (report)
			for (uint32_t a = 0; a < 0x4000; a++)
			{
				const uint32_t *w = pm(a);
				if (!code[a / kStretch] || !w) continue;
				if (a < 0x20 && (a & 3) == 0) add(a);   // (the interrupt vectors)
				const uint32_t op = *w, top = (op >> 16) & 0xff;
				uint32_t t;
				if (!(top == 0x03 || top == 0x0a || top == 0x0b || (top >= 0x18 && top <= 0x1f) || (top == 0x02 && BIT(op, 15)))) continue;
				add(a + 1);
				if (target(op, t)) add(t);
			}
		const auto ends = std::count(m_jit_loopend.begin(), m_jit_loopend.end(), uint8_t(1));
		made = filled = 0;
		auto drain = [&]() {
			while (!work.empty())
			{
				const uint32_t a = work.back();
				work.pop_back();
				uint32_t bi = m_jit_index[0][a];
				if (bi != 0 && bi != kJitNone && std::memcmp(m_jit_blocks[bi].source, m_jit_blocks[bi].words, size_t(m_jit_blocks[bi].count) * sizeof(uint32_t)) != 0) bi = 0;
				if (bi == 0)
				{
					bi = jit_compile(a, false);
					if (bi != kJitNone) m_jit_index[0][a] = bi;
					made++;
				}
				if (bi == kJitNone) continue;
				const JitBlock b = m_jit_blocks[bi];
				for (uint32_t k = 0; k < uint32_t(b.count); k++) covered[(uint32_t(b.pc) + k) & 0x3fff] = 1;
				// where it goes on: a jump or a call with its address (also the one on the flag input), and the word after it
				// unless it leaves for good (the unconditional jump, return and jump through a register)
				const uint32_t op = b.words[b.count - 1], top = (op >> 16) & 0xff;
				bool falls_through = true;
				uint32_t t;
				if (target(op, t)) add(t);
				if (top >= 0x18 && top <= 0x1f) falls_through = top >= 0x1c || (op & 15) != 15;
				else if (top == 0x0a) falls_through = (op & 15) != 15;
				else if (top == 0x0b) falls_through = (op & 0x10) != 0;
				if (falls_through) add(uint32_t(b.pc) + b.count);
			}
		};
		drain();
		// ...and every word of a code stretch can be entered: a block is made where none has it (a routine reached
		// through a register that follows data, not an instruction that ends a block)
		if (report)
			for (uint32_t a = 0; a < 0x4000; a++)
			{
				if (!code[a / kStretch] || covered[a] || !pm(a)) continue;
				const size_t before = made;
				add(a);
				drain();
				filled += made - before;
			}
		again = std::count(m_jit_loopend.begin(), m_jit_loopend.end(), uint8_t(1)) != ends;
	}
	if (report)
	{
		std::fprintf(stderr, "recompiler: sound program: code found in memory at");
		for (size_t a = 0; a < code.size();)
		{
			if (!code[a]) { a++; continue; }
			size_t b = a;
			while (b < code.size() && code[b]) b++;
			std::fprintf(stderr, " %zX-%zX", a * kStretch, b * kStretch - 1);
			a = b;
		}
		std::fprintf(stderr, "; %zu blocks made at the end, %zu of them where none began; of the %zu addresses that ran and are in memory, %zu lie where no code was found\n", made, filled, seeds, ran_outside);
	}
}

bool adsp21xx_device::recomp_write(const char *path, const char *name, int parts) const
{
	std::vector<RecompKey> keys = m_recomp_kept;
	for (size_t i = 1; i < m_jit_blocks.size(); i++)
	{
		const JitBlock &b = m_jit_blocks[i];
		if (b.count == 0) continue;
		RecompKey k{};
		k.pc = b.pc; k.count = b.count; k.loopmask = b.loopmask;
		std::memcpy(k.words, b.words, sizeof(k.words));
		keys.push_back(k);
	}
	// The ends of loops are tested where any DO UNTIL of the program names one: the running game marks an end when it first
	// translates the DO UNTIL, and the marks stay when the program loads other code to the same addresses (Cruis'n
	// Exotica's sound program boots again and reloads), so a block's own marks depend on what ran before it. With all of
	// them the block has the same marks or more (recomp_find), whatever ran first; a test where no loop ends does nothing.
	std::vector<uint8_t> loop_end(0x4000, 0);
	for (const RecompKey &k : keys)
		for (uint32_t i = 0; i < k.count; i++)
		{
			const uint32_t op = k.words[i], top = (op >> 16) & 0xff;
			if (top >= 0x14 && top <= 0x17) loop_end[bits(op, 4, 14)] = 1;
		}
	for (RecompKey &k : keys)
		for (uint32_t i = 0; i < k.count; i++)
			if (loop_end[(k.pc + i) & 0x3fff]) k.loopmask |= 1u << i;
	std::sort(keys.begin(), keys.end());
	keys.erase(std::unique(keys.begin(), keys.end(), [](const RecompKey &a, const RecompKey &b) { return !(a < b) && !(b < a); }), keys.end());
	if (keys.empty() || parts < 1) return false;
	const bool is2181 = m_chip_type >= CHIP_TYPE_ADSP2181;
	const std::string id = ident(name);
	// (the copy's layout must be this program's: see tms320c3x_recomp.cpp)
	char buf[256];
	const std::string defines = rc_function_defines(sizeof(on_sport_tx), alignof(decltype(on_sport_tx)));
	static const char *const kLayoutMembers[] = {
#define RC_NAME(m) #m,
		ADSP_RC_LAYOUT(RC_NAME)
#undef RC_NAME
	};
#ifdef _WIN32
	const std::string layout = recomp_layout_text() + rc_layout_function(kLayoutMembers, sizeof(kLayoutMembers) / sizeof(kLayoutMembers[0]));
	char size_assert[96];
	std::snprintf(size_assert, sizeof(size_assert), "\tstatic_assert(sizeof(D) == %zu, \"the core's layout\");\n", sizeof(adsp21xx_device));
#else
	const std::string layout = rc_layout_function(kLayoutMembers, sizeof(kLayoutMembers) / sizeof(kLayoutMembers[0]));
	const char *const size_assert = "";
#endif
	const size_t per = (keys.size() + size_t(parts) - 1) / size_t(parts);
	for (int part = 0; part < parts; part++)
	{
		const size_t lo = std::min(keys.size(), size_t(part) * per), hi = std::min(keys.size(), lo + per);
		const unsigned tag = hash32("dcs/" + id + "/" + std::to_string(part)) & 0x7fffffffu;
		std::string o;
		char line[4096];
		std::snprintf(line, sizeof(line),
			"// The sound program of %s, recompiled from the ROMs by the headless tool (tools/recomp): part %d of %d, %zu blocks.\n"
			"// Generated while the program was built; not to be edited, not to be handed out (it is the game's code).\n"
			"//\n"
			"// The core is included here a second time under a name of this file's own (adsp_core_%08X), so that the\n"
			"// compiler builds its routines into the blocks; its layout is the core's, which the blocks are given.\n"
			"%s"
			"#include \"cpu/adsp2100/adsp_recomp_registry.h\"\n"
			"#define adsp21xx_device adsp_core_%08X\n"
			"#define ADSP_RC_COPY\n"
			"#include \"cpu/adsp2100/adsp2100.cpp\"\n"
			"#undef ADSP_RC_COPY\n"
			"#undef adsp21xx_device\n\n"
			"template <> struct adsp_recomp_part<0x%08Xu>\n{\n\tusing D = adsp_core_%08X;\n%s",
			name, part + 1, parts, hi - lo, tag, defines.c_str(), tag, tag, tag, size_assert);
		o += line;
		o += layout;
		std::vector<std::string> names;
		for (size_t i = lo; i < hi; i++)
		{
			char fname[64];
			std::snprintf(fname, sizeof(fname), "b%04X_%u_%X_%zu", keys[i].pc, keys[i].count, keys[i].loopmask, i);
			names.push_back(fname);
			emit_block(o, keys[i], fname, is2181, false);
			emit_block(o, keys[i], fname, is2181, true);
		}
		std::snprintf(line, sizeof(line), "};\n\nnamespace {\nusing P = adsp_recomp_part<0x%08Xu>;\nconst uint32_t kWords[] = {\n", tag); o += line;
		for (size_t i = lo; i < hi; i++)
		{
			o += "\t";
			for (uint32_t w = 0; w < keys[i].count; w++) { std::snprintf(line, sizeof(line), "0x%06Xu,", keys[i].words[w]); o += line; }
			o += "\n";
		}
		o += "};\nconst AdspRecompBlock kBlocks[] = {\n";
		size_t at = 0;
		for (size_t i = lo; i < hi; i++)
		{
			std::snprintf(line, sizeof(line), "\t{0x%04Xu, %u, 0x%08Xu, kWords + %zu, &P::%s, &P::%s_p},\n", keys[i].pc, keys[i].count, keys[i].loopmask, at, names[i - lo].c_str(), names[i - lo].c_str());
			o += line;
			at += keys[i].count;
		}
		std::snprintf(line, sizeof(line), "};\nAdspRecompSet kSet = {\"%s\", kBlocks, %zu, nullptr, P::layout()};\n[[maybe_unused]] const int kRegistered = (adsp_recomp_register(&kSet), 0);\n}\n", name, hi - lo);
		o += line;
		const std::string file = std::string(path) + "_" + std::to_string(part) + ".cpp";
		std::string old;
		if (FILE *f = std::fopen(file.c_str(), "rb"))
		{
			char buf[65536]; size_t got;
			while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) old.append(buf, got);
			std::fclose(f);
		}
		if (old == o) continue;
		FILE *f = std::fopen(file.c_str(), "wb");
		if (!f) return false;
		std::fwrite(o.data(), 1, o.size(), f);
		std::fclose(f);
	}
	std::fprintf(stderr, "recompiled %zu blocks of the sound program of %s into %d files %s_*.cpp\n", keys.size(), name, parts, path);
	return true;
}
