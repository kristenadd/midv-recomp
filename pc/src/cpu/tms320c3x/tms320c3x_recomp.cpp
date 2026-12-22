// The recompiler of the TMS320C3x program: C++ made from the game's own code, compiled into the program.
//
// The headless tool runs the game from the user's ROMs (tools/recomp/recompile.cmake does this while the program is
// built); every block the translator makes on the way - the whole program found ahead (jit_precompile) and whatever the
// run reaches besides - is kept, and recomp_write() writes each as a C++ function. The build compiles those files into
// the game programs; at run time a block of the recompiled program is used wherever the translator would make a block of
// the same length from the same words (recomp_find), and the translator remains for everything else: code the game
// loads or changes later, blocks cut by a repeat block, the reset of a different ROM.
//
// A block's function does what the translator's block does, instruction for instruction (tms320c3x_jit.cpp, the loop in
// jit_compile): the cycle count and the program counter brought up to date before an instruction that can see them, the
// handler of each instruction called by its name with the opcode as a constant, the checks after an instruction that may
// end the time slice, take an interrupt or start a repeat block, the delayed branch decided before its three instructions
// and taken after them. The run loop runs a recompiled block like any other (the time slice has room for all of it, no
// hook inside it, memory still holds its words) and goes on to the next one itself.
#include "tms320c3x.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <unordered_map>

namespace {
const char *const kOpNames[2048] = {
#include "c3x_opnames.inc"
};

C3xRecompSet *&set_head() { static C3xRecompSet *head = nullptr; return head; }

// the recompiled blocks by address (built on first use from all registered sets)
// (made again after a set is registered: a module loaded at run time adds its sets)
bool g_index_stale = true;
const std::unordered_multimap<uint32_t, const C3xRecompBlock *> &recomp_index()
{
	static std::unordered_multimap<uint32_t, const C3xRecompBlock *> index;
	if (g_index_stale)
	{
		g_index_stale = false;
		index.clear();
		for (const C3xRecompSet *s = set_head(); s; s = s->next)
			for (size_t i = 0; i < s->count; i++) index.emplace(s->blocks[i].pc, &s->blocks[i]);
	}
	return index;
}

// the name of a set as part of a C++ name: the characters that cannot be in one become '_'
// every address a run of a recompiled block's instructions can begin at -> the block and the instruction's place in it
bool g_parts_stale = true;
const std::unordered_multimap<uint32_t, std::pair<const C3xRecompBlock *, int>> &recomp_parts_index()
{
	static std::unordered_multimap<uint32_t, std::pair<const C3xRecompBlock *, int>> index;
	if (g_parts_stale)
	{
		g_parts_stale = false;
		index.clear();
		for (const C3xRecompSet *s = set_head(); s; s = s->next)
			for (size_t i = 0; i < s->count; i++)
			{
				const C3xRecompBlock &b = s->blocks[i];
				if (!b.part) continue;
				const int entries = b.delay >= 0 ? b.delay + 1 : int(b.count);
				for (int k = 0; k < entries; k++) index.emplace(b.pc + uint32_t(k), std::make_pair(&b, k));
			}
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
}

void c3x_recomp_register(C3xRecompSet *set) { set->next = set_head(); set_head() = set; g_index_stale = g_parts_stale = true; }
const C3xRecompSet *c3x_recomp_sets() { return set_head(); }

bool tms320c3x_device::RecompKey::operator<(const RecompKey &o) const
{
	if (pc != o.pc) return pc < o.pc;
	if (count != o.count) return count < o.count;
	return std::memcmp(words, o.words, count * sizeof(uint32_t)) < 0;
}

const C3xRecompBlock *tms320c3x_device::recomp_find(const JitBlock &blk, int n)
{
	if (!set_head()) return nullptr;
	const auto range = recomp_index().equal_range(blk.pc);
	for (auto it = range.first; it != range.second; ++it)
	{
		const C3xRecompBlock *b = it->second;
		if (b->count != uint32_t(n)) continue;
		if (!b->mask) { if (std::memcmp(b->words, blk.words, size_t(n) * sizeof(uint32_t)) == 0) return b; continue; }
		bool same = true;
		for (int i = 0; i < n && same; i++) same = ((b->words[i] ^ blk.words[i]) & b->mask[i]) == 0;
		if (same) return b;
	}
	return nullptr;
}

// A run of a recompiled block's instructions for the block formed at blk.pc (n instructions; single: the one-step
// block): the block that has this address in it, with the same words from there on - as many as both have. The run ends
// where the formed block ends (a hook, a repeat block's end, the one step) or where the recompiled block does; not
// inside a delayed branch's four instructions.
const C3xRecompBlock *tms320c3x_device::recomp_find_part(const JitBlock &blk, int n, bool single, int &from, int &to)
{
	if (!set_head() || blk.cross) return nullptr;
	const auto range = recomp_parts_index().equal_range(blk.pc);
	for (auto it = range.first; it != range.second; ++it)
	{
		const C3xRecompBlock *b = it->second.first;
		const int k = it->second.second, rest = int(b->count) - k;
		const int m = std::min(n, rest);
		const int end = k + m;
		if (b->delay >= 0 && end > b->delay && end != int(b->count)) continue;   // (it would end among the four)
		if (single && b->delay == k && m != 4) continue;                         // (the delayed branch's step is the four)
		bool same = true;
		for (int i = 0; i < m && same; i++) same = ((b->words[k + i] ^ blk.words[i]) & (b->mask ? b->mask[k + i] : ~0u)) == 0;
		if (!same) continue;
		from = k; to = end;
		return b;
	}
	return nullptr;
}

void tms320c3x_device::recomp_keep()
{
	for (size_t i = 1; i < m_jit_blocks.size(); i++)
	{
		const JitBlock &b = m_jit_blocks[i];
		if (b.count == 0) continue;
		RecompKey k{};
		k.pc = b.pc; k.count = b.count;
		std::memcpy(k.words, b.words, sizeof(k.words));
		m_recomp_kept.push_back(k);
	}
}

// One block as a C++ function: what jit_compile emits for it on its general path (the handlers called), written as C++.
// Or as a part of its routine's function (label >= 0, see recomp_write): the same statements under the label L<label>,
// and where the block goes on to another block of the routine (`local`: a block's index in the file -> its label) it
// jumps there instead of returning that block's function to the run loop.
struct RecompHere { size_t index; uint32_t count; uint32_t rep_span; std::string name; };   // a block of the same file
// (recomp_write) the repeat loops of the program: their last word -> their first. A block that ends a loop goes on to
// the loop's beginning itself when the loop goes round (the repeat mode's step below), not through the run loop.
static std::multimap<uint32_t, uint32_t> g_loop_starts;
static void emit_block(std::string &o, const tms320c3x_device::RecompKey &k, const char *fname,
                       const std::multimap<uint32_t, RecompHere> &here, const uint8_t *var, int (*cls_of)(uint32_t),
                       bool (*is_delayed)(uint32_t), bool (*is_brc)(uint32_t), bool (*is_brd)(uint32_t), bool (*by_reg)(uint32_t), bool (*counts)(uint32_t),
                       int label = -1, const std::map<size_t, int> *local = nullptr)
{
	enum { kPure, kMemory, kSpecial, kFlow };
	char line[256];
	const int n = int(k.count);
	// the delayed branch: a block ends with it and its three when the forming took them together (see jit_form)
	int delay = -1;
	bool delay_special = false;
	if (n >= 4 && is_delayed(k.words[n - 4]))
	{
		bool ok = true;
		for (int i = 1; i <= 3; i++) if (cls_of(k.words[n - 4 + i]) == kFlow) ok = false;
		if (ok)
		{
			delay = n - 4;
			for (int i = 1; i <= 3; i++) if (cls_of(k.words[n - 4 + i]) == kSpecial) delay_special = true;
		}
	}
	if (label >= 0) { std::snprintf(line, sizeof(line), "L%d:   // %s\n\t{\n", label, fname); o += line; }
	else
	{
		std::snprintf(line, sizeof(line), "static void *%s(tms320c3x_device *core)\n{\n", fname); o += line;
		o += "\tD *const c = reinterpret_cast<D *>(core);\n\tint &ic = c->m_icount; uint32_t &pc = c->m_pc; (void)ic; (void)pc;\n";
	}
	int pending = 0;
	bool pc_stored = false;
	for (int i = 0; i < n; i++)
	{
		const uint32_t op = k.words[i], next = k.pc + uint32_t(i) + 1;
		const int cls = cls_of(op);
		pending++;
		std::snprintf(line, sizeof(line), "\t// %06X: %08X %s\n", k.pc + uint32_t(i), op, kOpNames[op >> 21]); o += line;
		if (i == delay)
		{
			if (counts(op))
			{
				std::snprintf(line, sizeof(line), "\tuint32_t &ar = c->m_r[%u].i32[0]; const uint32_t left = (ar - 1) & 0xffffff; ar = (ar & 0xff000000u) | left;\n", 8 + ((op >> 22) & 7)); o += line;
			}
			if (!is_brd(op))
			{
				std::snprintf(line, sizeof(line), "\tconst bool take = ((condition_table[c->m_r[21].i32[0] & 0x7f] >> %u) & 1)%s;\n", (op >> 16) & 31, counts(op) ? " && !(left & 0x800000)" : ""); o += line;
			}
			if (by_reg(op)) { std::snprintf(line, sizeof(line), "\tconst uint32_t target = c->m_r[%u].i32[0];\n", op & 31); o += line; }
			if (delay_special) o += "\tc->m_delayed = true;\n";
			pc_stored = false;
			continue;
		}
		pc_stored = cls != kPure;
		if (cls != kPure)
		{
			std::snprintf(line, sizeof(line), "\tic -= %d; pc = 0x%06X;\n", pending, next); o += line;
			pending = 0;
		}
		if (is_brc(op))
		{
			std::snprintf(line, sizeof(line), "\tif ((condition_table[c->m_r[21].i32[0] & 0x7f] >> %u) & 1) { pc = 0x%06X; ic -= 3; }\n",
			              (op >> 16) & 31, (next + uint32_t(int32_t(int16_t(op)))) & 0xffffffffu); o += line;
		}
		else if (var && var[i]) { std::snprintf(line, sizeof(line), "\tc->%s(0x%04X0000u | (c->RMEM(0x%06X) & 0xffffu));   // (a word the settings' patches change)\n", kOpNames[op >> 21], op >> 16, k.pc + uint32_t(i)); o += line; }
		else { std::snprintf(line, sizeof(line), "\tc->%s(0x%08Xu);\n", kOpNames[op >> 21], op); o += line; }
		if (cls == kPure || i + 1 == n || (delay >= 0 && i > delay)) continue;
		if (cls == kSpecial) { std::snprintf(line, sizeof(line), c3x_keeps_repeat(op) ? "\tif (pc != 0x%06X) return nullptr;\n" : "\tif (pc != 0x%06X || (c->m_r[21].i32[0] & 0x100)) return nullptr;\n", next); o += line; }
		o += "\tif (ic <= 0) return nullptr;\n";
	}
	if (pending) { std::snprintf(line, sizeof(line), "\tic -= %d;\n", pending); o += line; }
	if (delay >= 0)
	{
		const uint32_t op = k.words[delay], after = k.pc + uint32_t(n);
		if (is_brd(op)) { std::snprintf(line, sizeof(line), "\tpc = 0x%06X;\n", op & 0xffffff); o += line; }
		else if (by_reg(op)) { std::snprintf(line, sizeof(line), "\tpc = take ? target : 0x%06Xu;\n", after); o += line; }
		else { std::snprintf(line, sizeof(line), "\tpc = take ? 0x%08Xu : 0x%06Xu;\n", after - 1 + uint32_t(int32_t(int16_t(op))), after); o += line; }
		if (delay_special) o += "\tc->m_delayed = false; if (c->m_irq_pending) { c->m_irq_pending = false; c->check_irqs(); }   // (jit_delay_end)\n";
	}
	else if (!pc_stored) { std::snprintf(line, sizeof(line), "\tpc = 0x%06X;\n", k.pc + uint32_t(n)); o += line; }
	// Going on: where the block can end up without a register deciding it (the next word, a branch's or call's target),
	// the block of this file there is run next if the run loop would run it (go(): time for all of it, no repeat block
	// that ends inside it, no hook, it is the block the translator's table holds there and memory is unchanged since it
	// was last compared).
	std::vector<uint32_t> to;
	{
		const uint32_t last = delay >= 0 ? k.words[delay] : k.words[n - 1], end = k.pc + uint32_t(n);
		const uint32_t rel = uint32_t(int32_t(int16_t(last)));
		for (uint32_t t : {end, end + rel, last & 0xffffffu, end - 1 + rel, end - 3 + rel})
			if (std::find(to.begin(), to.end(), t & 0xffffff) == to.end()) to.push_back(t & 0xffffff);
		const auto loops = g_loop_starts.equal_range((end - 1) & 0xffffff);
		for (auto it = loops.first; it != loops.second; ++it)
			if (std::find(to.begin(), to.end(), it->second) == to.end()) to.push_back(it->second);
	}
	std::string chain;
	for (uint32_t t : to)
	{
		const auto r = here.equal_range(t);
		if (r.first == r.second) continue;
		std::snprintf(line, sizeof(line), "\tcase 0x%06X:\n", t); chain += line;
		for (auto it = r.first; it != r.second; ++it)
		{
			const auto in_routine = local ? local->find(it->second.index) : std::map<size_t, int>::const_iterator();
			if (local && in_routine != local->end())
				std::snprintf(line, sizeof(line), "\t\tif (go(c, 0x%06X, %u, %u, %zu)) goto L%d;\n", t, it->second.count, it->second.rep_span, it->second.index, in_routine->second);
			else
				std::snprintf(line, sizeof(line), "\t\tif (go(c, 0x%06X, %u, %u, %zu)) return reinterpret_cast<void *>(&%s);\n", t, it->second.count, it->second.rep_span, it->second.index, it->second.name.c_str());
			chain += line;
		}
		chain += "\t\tbreak;\n";
	}
	if (!chain.empty())
	{
		// in repeat mode first the run loop's step between two instructions (and the translator's at a block's end): after
		// the repeat block's last instruction the counter is decremented and the block begins again, or the mode ends
		o += "\tif (c->m_r[21].i32[0] & 0x100)\n\t{\n\t\tif (ic <= 0) return nullptr;\n"
		     "\t\tif (pc == c->m_r[26].i32[0] + 1)\n\t\t{\n"
		     "\t\t\tif (int32_t(--c->m_r[27].i32[0]) >= 0) pc = c->m_r[25].i32[0];\n"
		     "\t\t\telse { c->m_r[21].i32[0] &= ~0x100u; if (c->m_delayed) { c->m_delayed = false; if (c->m_irq_pending) { c->m_irq_pending = false; c->check_irqs(); } } }   // (jit_repeat_end)\n"
		     "\t\t}\n\t}\n";
		o += "\tswitch (pc)\n\t{\n" + chain + "\t}\n";
	}
	o += label >= 0 ? "\treturn nullptr;\n\t}\n" : "\treturn nullptr;\n}\n";
}

// A block's second function: any run of its instructions, from one of them (`from`) up to another (`to`, not included).
// It is what the run loop asks for where no whole block fits - the single instruction at the end of a time slice, the
// rest of a block the last slice ended in, a block cut short by a repeat block's end (recomp_find_part) - so that these
// are not translated while the game runs either. Rarely run and made to be small: the handlers are called (op_call), not
// built in, and the instructions are counted as they go (`pending` is a variable). An instruction does what it does in
// emit_block; the delayed branch and its three are entered at the branch only and never cut.
static void emit_part(std::string &o, const tms320c3x_device::RecompKey &k, const char *fname, const uint8_t *var, int (*cls_of)(uint32_t),
                      bool (*is_delayed)(uint32_t), bool (*is_brc)(uint32_t), bool (*is_brd)(uint32_t), bool (*by_reg)(uint32_t), bool (*counts)(uint32_t))
{
	enum { kPure, kMemory, kSpecial, kFlow };
	char line[512];
	auto put = [&](const char *fmt, auto... a) { std::snprintf(line, sizeof(line), fmt, a...); o += line; };
	const int n = int(k.count);
	int delay = -1;
	bool delay_special = false;
	if (n >= 4 && is_delayed(k.words[n - 4]))
	{
		bool ok = true;
		for (int i = 1; i <= 3; i++) if (cls_of(k.words[n - 4 + i]) == kFlow) ok = false;
		if (ok)
		{
			delay = n - 4;
			for (int i = 1; i <= 3; i++) if (cls_of(k.words[n - 4 + i]) == kSpecial) delay_special = true;
		}
	}
	const int entries = delay >= 0 ? delay + 1 : n;   // the instructions a run can begin at
	put("static void %s_p(tms320c3x_device *core, int from, int to)\n{\n", fname);
	o += "\tD *const c = reinterpret_cast<D *>(core);\n\tint &ic = c->m_icount; uint32_t &pc = c->m_pc;\n\tint pending = 0; bool take = false; uint32_t target = 0, left = 0;\n"
	     "\t(void)to; (void)take; (void)target; (void)left;\n\tswitch (from)\n\t{\n";
	for (int i = 0; i < entries; i++) put("\tcase %d: goto L%d;\n", i, i);
	o += "\tdefault: return;\n\t}\n";
	for (int i = 0; i < n; i++)
	{
		const uint32_t op = k.words[i], next = k.pc + uint32_t(i) + 1;
		const int cls = cls_of(op);
		const bool last = i + 1 == n, slots = delay >= 0 && i > delay;
		if (i < entries) put("L%d:\n", i);
		put("\t// %06X: %08X %s\n\tpending++;\n", k.pc + uint32_t(i), op, kOpNames[op >> 21]);
		if (i == delay)
		{
			if (counts(op))
			{
				const unsigned ar = 8 + ((op >> 22) & 7);
				put("\tleft = (c->m_r[%u].i32[0] - 1) & 0xffffff; c->m_r[%u].i32[0] = (c->m_r[%u].i32[0] & 0xff000000u) | left;\n", ar, ar, ar);
			}
			if (!is_brd(op)) put("\ttake = ((condition_table[c->m_r[21].i32[0] & 0x7f] >> %u) & 1)%s;\n", (op >> 16) & 31, counts(op) ? " && !(left & 0x800000)" : "");
			if (by_reg(op)) put("\ttarget = c->m_r[%u].i32[0];\n", op & 31);
			if (delay_special) o += "\tc->m_delayed = true;\n";
			continue;
		}
		if (cls != kPure) put("\tic -= pending; pending = 0; pc = 0x%06X;\n", next);
		if (is_brc(op)) put("\tif ((condition_table[c->m_r[21].i32[0] & 0x7f] >> %u) & 1) { pc = 0x%06X; ic -= 3; }\n", (op >> 16) & 31, next + uint32_t(int32_t(int16_t(op))));
		else if (var && var[i]) put("\top_call(c, %u, 0x%04X0000u | (c->RMEM(0x%06X) & 0xffffu));\n", op >> 21, op >> 16, k.pc + uint32_t(i));
		else put("\top_call(c, %u, 0x%08Xu);\n", op >> 21, op);
		if (slots) continue;
		// the run's end after this instruction: what a block's end does
		if (cls == kPure) put("\tif (to == %d) { ic -= pending; pc = 0x%06X; return; }\n", i + 1, next);
		else if (!last) put("\tif (to == %d) return;\n", i + 1);
		if (last) { if (cls != kPure) o += "\treturn;\n"; continue; }
		if (cls == kPure) continue;
		if (cls == kSpecial) put(c3x_keeps_repeat(op) ? "\tif (pc != 0x%06X) return;\n" : "\tif (pc != 0x%06X || (c->m_r[21].i32[0] & 0x100)) return;\n", next);
		o += "\tif (ic <= 0) return;\n";
	}
	if (delay >= 0)
	{
		const uint32_t op = k.words[delay], after = k.pc + uint32_t(n);
		o += "\tic -= pending;\n";
		if (is_brd(op)) put("\tpc = 0x%06X;\n", op & 0xffffff);
		else if (by_reg(op)) put("\tpc = take ? target : 0x%06Xu;\n", after);
		else put("\tpc = take ? 0x%08Xu : 0x%06Xu;\n", after - 1 + uint32_t(int32_t(int16_t(op))), after);
		if (delay_special) o += "\tc->m_delayed = false; if (c->m_irq_pending) { c->m_irq_pending = false; c->check_irqs(); }   // (jit_delay_end)\n";
	}
	else if (cls_of(k.words[n - 1]) == kPure) o += "\t;\n";   // (the last instruction returned above: a label needs a statement after it)
	o += "}\n";
}

// The places of the members the blocks use, as the checks a generated file makes when it is compiled; and a number made
// of them and the object's size, which a set carries: a module made by another build of the program is not loaded
// (recomp_module.cpp).
std::string tms320c3x_device::recomp_layout_text()
{
	char buf[256];
	std::string layout;
#define RC_AT(m) std::snprintf(buf, sizeof(buf), "\tstatic_assert(offsetof(D, " #m ") == %zu, \"the core's layout: " #m "\");\n", offsetof(tms320c3x_device, m)); layout += buf;
	C3X_RC_LAYOUT(RC_AT)
#undef RC_AT
	return layout;
}

uint32_t tms320c3x_device::recomp_layout()
{
	uint32_t h = rc_layout::kSeed;
#define RC_AT(m) h = rc_layout::mix(h, uint32_t(offsetof(tms320c3x_device, m)));
	C3X_RC_LAYOUT(RC_AT)
#undef RC_AT
	return rc_layout::mix(h, uint32_t(sizeof(tms320c3x_device)));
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


// where a block goes on: its branch's or call's target, and the word after it unless it leaves for good
int tms320c3x_device::recomp_exits(uint32_t pc, uint32_t count, const uint32_t *words, uint32_t out[2])
{
	using D = tms320c3x_device;
	int n = 0;
	const uint32_t end = pc + count;
	bool delayed = false;
	if (count >= 4)
	{
		const auto h = s_tms320c3x_ops[words[count - 4] >> 21];
		delayed = (h == &D::brcd_imm || h == &D::brd_imm || h == &D::dbcd_imm || h == &D::brcd_reg || h == &D::dbcd_reg) &&
			jit_class(words[count - 3]) != kFlow && jit_class(words[count - 2]) != kFlow && jit_class(words[count - 1]) != kFlow;
	}
	const uint32_t op = delayed ? words[count - 4] : words[count - 1];
	bool falls_through = true;
	if (jit_class(op) == kFlow)
	{
		const auto h = s_tms320c3x_ops[op >> 21];
		const uint32_t rel = uint32_t(int32_t(int16_t(op))), cond = (op >> 16) & 31;
		if (h == &D::br_imm || h == &D::brd_imm) { out[n++] = op & 0xffffff; falls_through = false; }
		else if (h == &D::call_imm) out[n++] = op & 0xffffff;
		else if (h == &D::brc_imm || h == &D::dbc_imm || h == &D::callc_imm) { out[n++] = (end + rel) & 0xffffff; falls_through = h != &D::brc_imm || cond != 0; }
		else if (h == &D::brcd_imm || h == &D::dbcd_imm) { out[n++] = (end - 1 + rel) & 0xffffff; falls_through = h != &D::brcd_imm || cond != 0; }
		else if (h == &D::retsc_reg || h == &D::retic_reg || h == &D::brc_reg || h == &D::brcd_reg) falls_through = cond != 0;   // (the unconditional return, the jump through a register)
	}
	if (falls_through) out[n++] = end & 0xffffff;
	return n;
}

// The program RAM by stretches of 256 words: 0 data, 1 code, 2 taken as lying between code (see recomp_follow, which
// says what shows code). `have`: the blocks known there; `far`: gets the full addresses outside the program RAM that
// the code leads to.
std::vector<uint8_t> tms320c3x_device::recomp_code_map(const std::vector<RecompKey> &have, std::vector<uint32_t> *far) const
{
	using D = tms320c3x_device;
	constexpr uint32_t kStretch = 256, kGap = 4096 / kStretch;
	auto word = [&](uint32_t a) -> const uint32_t * { const uint32_t *p = a < 0x1000000u ? m_bus->rpage[a >> PAGE_SHIFT] : nullptr; return p ? p + (a & (PAGE_WORDS - 1)) : nullptr; };
	auto returns = [](uint32_t op) { return op == 0x78800000u || op == 0x78000000u || op == 0x68200001u; };
	auto full_target = [](uint32_t op, uint32_t &t) {
		const auto h = s_tms320c3x_ops[op >> 21];
		if (h != &D::call_imm && h != &D::br_imm && h != &D::brd_imm) return false;
		t = op & 0xffffff;
		return true;
	};
	std::vector<uint8_t> code(kJitSpan / kStretch, 0);
	{
		std::multimap<uint32_t, size_t> at;
		for (size_t i = 0; i < have.size(); i++) if (have[i].pc < kJitSpan) at.emplace(have[i].pc, i);
		std::vector<uint8_t> reached(have.size(), 0);
		std::vector<size_t> work;
		auto reach = [&](uint32_t a) {
			a &= 0xffffff;
			if (a >= kJitSpan) { if (far) far->push_back(a); return; }
			const auto r = at.equal_range(a);
			for (auto it = r.first; it != r.second; ++it) if (!reached[it->second]) { reached[it->second] = 1; work.push_back(it->second); }
		};
		if (const uint32_t *vectors = m_bus->rpage[0]) for (uint32_t a = 0; a < 0x40; a++) reach(vectors[a]);
		for (uint32_t h : hook_pc) if (h != ~0u) reach(h);
		for (uint32_t a : jit_leaders) reach(a);
		while (!work.empty())
		{
			const RecompKey &k = have[work.back()];
			work.pop_back();
			uint32_t out[2];
			const int exits = recomp_exits(k.pc, k.count, k.words, out);
			for (int e = 0; e < exits; e++) reach(out[e]);
		}
		for (size_t i = 0; i < have.size(); i++)
			if (reached[i] != 0)
				for (uint32_t w = 0; w < have[i].count && have[i].pc + w < kJitSpan; w++) code[(have[i].pc + w) / kStretch] = 1;
	}
	std::vector<uint8_t> has_return(code.size(), 0);
	for (uint32_t a = 0; a < kJitSpan; a++) if (const uint32_t *p = word(a)) { if (returns(*p)) code[a / kStretch] = has_return[a / kStretch] = 1; } else a |= PAGE_WORDS - 1;
	{
		std::vector<uint8_t> scanned(code.size(), 0);
		for (bool again = true; again;)
		{
			again = false;
			for (size_t st = 0; st < code.size(); st++)
			{
				if (!code[st] || scanned[st]) continue;
				scanned[st] = 1;
				for (uint32_t a = uint32_t(st) * kStretch; a < (uint32_t(st) + 1) * kStretch; a++)
				{
					const uint32_t *p = word(a);
					uint32_t t;
					if (!p || !full_target(*p, t)) continue;
					if (t >= kJitSpan) { if (far) far->push_back(t); }
					else if (!code[t / kStretch]) { code[t / kStretch] = 1; again = true; }
				}
			}
			for (size_t st = 0; st < code.size(); st++)
			{
				if (code[st] == 1) continue;
				int calls = 0;
				for (uint32_t a = uint32_t(st) * kStretch; a < (uint32_t(st) + 1) * kStretch; a++)
				{
					const uint32_t *p = word(a);
					if (p && s_tms320c3x_ops[*p >> 21] == &D::call_imm && (*p & 0xffffff) < kJitSpan && has_return[(*p & 0xffffff) / kStretch]) calls++;
				}
				if (calls >= 2) { code[st] = 1; again = true; }
			}
			for (size_t a = 0, last = ~size_t(0); a < code.size(); a++)
			{
				if (!code[a]) continue;
				if (last != ~size_t(0) && a - last - 1 < kGap) for (size_t g = last + 1; g < a; g++) { code[g] = 2; again = true; }
				last = a;
			}
		}
	}
	return code;
}

// A module against the program that is in memory now (the static program, when the game's program has been loaded):
// the code is found as the recompiler finds it, and every word of it must be one a block of the module can be entered
// at - the block's words being the ones in memory. recomp_checked: the words of code; recomp_unbacked: those without,
// 0 for the ROM the module was made from; recomp_unbacked_patched: those without that a patch of the settings wrote -
// numbers in a table inside the code (the racers' table, the draw distance's sizes), or an instruction of a setting the
// module was not made for, which then shows here before it runs.
void tms320c3x_device::recomp_verify()
{
	recomp_checked = recomp_unbacked = recomp_unbacked_patched = 0;
	std::vector<RecompKey> have;
	std::vector<uint8_t> enter(kJitSpan, 0);
	for (const C3xRecompSet *s = set_head(); s; s = s->next)
		for (size_t i = 0; i < s->count; i++)
		{
			const C3xRecompBlock &b = s->blocks[i];
			if (b.pc >= kJitSpan || b.count > 24 || b.pc + b.count > kJitSpan) continue;
			RecompKey k{};
			k.pc = b.pc; k.count = b.count;
			bool same = true;
			for (uint32_t w = 0; w < b.count && same; w++)
			{
				const uint32_t *page = m_bus->rpage[(b.pc + w) >> PAGE_SHIFT];
				if (!page) { same = false; break; }
				k.words[w] = page[(b.pc + w) & (PAGE_WORDS - 1)];
				same = ((k.words[w] ^ b.words[w]) & (b.mask ? b.mask[w] : ~0u)) == 0;
			}
			if (!same) continue;
			have.push_back(k);
			const uint32_t n = !b.part ? 1 : b.delay >= 0 ? uint32_t(b.delay) + 1 : b.count;
			for (uint32_t w = 0; w < n; w++) enter[b.pc + w] = 1;
		}
	const std::vector<uint8_t> code = recomp_code_map(have, nullptr);
	const uint32_t stretch = uint32_t(kJitSpan / code.size());
	for (uint32_t a = 0; a < kJitSpan; a++)
	{
		if (!code[a / stretch] || !m_bus->rpage[a >> PAGE_SHIFT]) continue;
		recomp_checked++;
		if (enter[a]) continue;
		// (a word a patch wrote, or one of the 23 on either side of it - a block's length: the block that would hold them is
		// not the module's block with the other number; the module has those only for the settings whose programs it was
		// given, recomp_images)
		bool patched = false;
		for (uint32_t w = a < 23 ? 0 : a - 23; recomp_pristine && !patched && w < a + 24 && w < kJitSpan && m_bus->rpage[w >> PAGE_SHIFT]; w++)
			patched = recomp_pristine[w] != m_bus->rpage[w >> PAGE_SHIFT][w & (PAGE_WORDS - 1)];
		uint32_t &n = patched ? recomp_unbacked_patched : recomp_unbacked;
		if (n < 8) (patched ? recomp_unbacked_patched_pc : recomp_unbacked_pc)[n] = a;
		n++;
	}
}

// Where the program has code, found in memory alone - not from what the recompiler's run happened to execute. The run is
// only the machine's start: the game's own loaders put the program into the RAM and its routines into the CPU's RAM.
//
// What shows code:
//   * a return (RETSU, RETIU, and the compiled C's BUD R1: one word each, 78800000h / 78000000h / 68200001h). Nearly
//     every routine has one, and in the three games' ROMs the words occur nowhere in the data (counted over the whole
//     ROMs, 0.5 and 1 million words);
//   * the target of a call or a jump with a full address (CALL, BR, BRD) that stands where code is;
//   * two calls with a full address into a stretch that has a return (Off Road Challenge has a routine of 5000 words
//     without a return, started through a pointer only: it calls the arithmetic routines 60 times);
//   * the interrupt vectors, the hooks and the machine's labels, and what follows from them by fixed addresses.
// Code is taken by stretches of 256 words: a stretch with one of these is code, and so is what lies between two such
// stretches less than 4096 words apart (a long routine without a return of its own, a routine reached through a pointer
// only). The data behind the program is one piece of 80,000 words and more, not a gap in it.
//
// Every word of a code stretch can then be entered: where no block and no run of a block's instructions (the second
// function, recomp_find_part) begins, a block is made. A jump through a register or a table lands in a block or in the
// middle of one wherever it goes in the code - that is what makes the module complete without knowing those jumps.
//
// Outside the program RAM the same, for the ROM's code that runs where it is (the start-up and test code at C10000) and
// for the routines the game copies into the CPU's own RAM:
//   * a stretch there is code when a call or a jump with a full address leads to it - from the program's code, from a
//     block the start ran, or from a stretch with a return there to another one (code that runs there names its own
//     addresses) - and with it the stretches with a return less than 1024 words away, and in the ROM 1024 words after
//     them (routines without a return of their own);
//   * the copies of the program in the ROM (C00000 up) and in the second RAM (400000 up) have returns too and never
//     run: their calls name addresses of the program RAM, nothing leads there.
// In both, the word after every instruction that ends a block and its target begin a block, the rest is filled as in
// the program RAM.
//
// What the run executed is compared with what was found (the last lines of the report): with a long run of the game
// (RECOMP_RUN, tools/recomp/README.md) that is the test that the search finds what runs.
void tms320c3x_device::recomp_follow()
{
	if (!m_jit_mem) return;
	using D = tms320c3x_device;
	constexpr uint32_t kStretch = 256, kNear = 1024;
	auto word = [&](uint32_t a) -> const uint32_t * { const uint32_t *p = a < 0x1000000u ? m_bus->rpage[a >> PAGE_SHIFT] : nullptr; return p ? p + (a & (PAGE_WORDS - 1)) : nullptr; };
	auto returns = [](uint32_t op) { return op == 0x78800000u || op == 0x78000000u || op == 0x68200001u; };
	auto fixed = [&](uint32_t a) { return a >= kJitSpan && a < 0x1000000u && m_bus->rpage[a >> PAGE_SHIFT] && !m_bus->wpage[a >> PAGE_SHIFT]; };
	auto full_target = [](uint32_t op, uint32_t &t) {
		const auto h = s_tms320c3x_ops[op >> 21];
		if (h != &D::call_imm && h != &D::br_imm && h != &D::brd_imm) return false;
		t = op & 0xffffff;
		return true;
	};
	// the addresses a block can be entered at: all of it, or up to its delayed branch (the three after it go with it);
	// its first only when it reaches into the next page (such a block has no second function, see recomp_write)
	auto entries = [](uint32_t pc, uint32_t count, const uint32_t *words) {
		if ((pc >> PAGE_SHIFT) != ((pc + count - 1) >> PAGE_SHIFT)) return uint32_t(1);
		if (count >= 4)
		{
			const auto h = s_tms320c3x_ops[words[count - 4] >> 21];
			if ((h == &D::brcd_imm || h == &D::brd_imm || h == &D::dbcd_imm || h == &D::brcd_reg || h == &D::dbcd_reg) &&
			    jit_class(words[count - 3]) != kFlow && jit_class(words[count - 2]) != kFlow && jit_class(words[count - 1]) != kFlow) return count - 3;
		}
		return count;
	};
	recomp_keep();
	const std::vector<RecompKey> have(m_recomp_kept.begin(), m_recomp_kept.end());

	// 1. the program RAM
	std::vector<uint32_t> far;   // full addresses outside the program RAM that code leads to
	const std::vector<uint8_t> code = recomp_code_map(have, &far);
	size_t filled = 0, no_block = 0;
	{
		std::vector<uint8_t> enter(kJitSpan, 0);
		auto cover = [&](uint32_t pc, uint32_t count, const uint32_t *words) { for (uint32_t k = 0, n = entries(pc, count, words); k < n && pc + k < kJitSpan; k++) enter[pc + k] = 1; };
		for (const RecompKey &k : have) if (k.pc < kJitSpan) cover(k.pc, k.count, k.words);
		for (uint32_t a = 0; a < kJitSpan; a++)
		{
			if (!code[a / kStretch] || enter[a] || !word(a)) continue;
			const uint32_t bi = jit_compile(a);
			if (bi == kJitNone) { no_block++; continue; }
			const JitBlock b = m_jit_blocks[bi];
			cover(b.pc, b.count, b.words);
			filled++;
		}
	}

	// 2. outside it
	std::set<uint32_t> near;   // the stretches there that hold code (their first address)
	{
		std::set<uint32_t> with_return;   // the stretches there with a return
		auto outside = [&](uint32_t a) { return a >= kJitSpan && a < 0x1000000u && m_bus->rpage[a >> PAGE_SHIFT]; };
		for (uint32_t page = kJitSpan >> PAGE_SHIFT; page < (0x1000000u >> PAGE_SHIFT); page++)
			if (const uint32_t *p = m_bus->rpage[page])
				for (uint32_t i = 0; i < PAGE_WORDS; i++) if (returns(p[i])) with_return.insert(((page << PAGE_SHIFT) + i) & ~(kStretch - 1));
		std::vector<uint32_t> seeds = far;
		for (const RecompKey &k : have) if (k.pc >= kJitSpan) seeds.push_back(k.pc);
		for (uint32_t base : with_return)   // (code there that names an address there: it runs where it is)
			for (uint32_t a = base; a < base + kStretch; a++)
			{
				const uint32_t *p = word(a);
				uint32_t t;
				if (p && full_target(*p, t) && outside(t) && with_return.count(t & ~(kStretch - 1))) seeds.push_back(t);
			}
		for (uint32_t s : seeds)
		{
			const uint32_t base = s & ~(kStretch - 1);
			if (!outside(s) || near.count(base)) continue;
			uint32_t lo = base, hi = base;
			for (bool more = true; more;)
			{
				more = false;
				for (uint32_t d = kStretch; d <= kNear; d += kStretch) if (lo >= d && with_return.count(lo - d)) { lo -= d; more = true; break; }
				for (uint32_t d = kStretch; d <= kNear; d += kStretch) if (with_return.count(hi + d)) { hi += d; more = true; break; }
			}
			for (uint32_t b = lo; b <= hi + (fixed(s) ? kNear : 0); b += kStretch) if (outside(b)) near.insert(b);
		}
	}
	std::set<uint32_t> seen;
	std::unordered_set<uint32_t> enter;
	std::vector<uint32_t> work;
	auto add = [&](uint32_t a) {
		a &= 0xffffff;
		if (a < kJitSpan || a >= 0x1000000u || !m_bus->rpage[a >> PAGE_SHIFT] || (fixed(a) && !near.count(a & ~(kStretch - 1)))) return;
		if (seen.insert(a).second) work.push_back(a);
	};
	auto follow = [&](uint32_t pc, uint32_t count, const uint32_t *words) {
		uint32_t out[2];
		const int exits = recomp_exits(pc, count, words, out);
		for (int e = 0; e < exits; e++) add(out[e]);
		for (uint32_t k = 0, n = entries(pc, count, words); k < n; k++) enter.insert(pc + k);
	};
	size_t ran_outside = 0;
	for (const RecompKey &k : have) if (k.pc >= kJitSpan) { seen.insert(k.pc); if (!near.count(k.pc & ~(kStretch - 1))) ran_outside++; }
	for (const RecompKey &k : have) if (k.pc >= kJitSpan) follow(k.pc, k.count, k.words);
	for (uint32_t a : far) add(a);
	for (uint32_t base : near)
		for (uint32_t a = base; a < base + kStretch; a++)
		{
			const uint32_t *p = word(a);
			if (!p) continue;
			const uint32_t op = *p;
			if (a == base) add(a);
			if (jit_class(op) != kFlow) continue;
			const auto h = s_tms320c3x_ops[op >> 21];
			const uint32_t rel = uint32_t(int32_t(int16_t(op)));
			add(a + 1); add(a + 4);
			if (h == &D::brc_imm || h == &D::dbc_imm || h == &D::callc_imm) add(a + 1 + rel);
			else if (h == &D::brcd_imm || h == &D::dbcd_imm) add(a + 3 + rel);
			else if (h == &D::br_imm || h == &D::brd_imm || h == &D::call_imm) add(op & 0xffffff);
		}
	size_t made = 0, filled_far = 0;
	constexpr size_t kMost = 60000;
	auto drain = [&]() {
		while (!work.empty() && made < kMost)
		{
			const uint32_t a = work.back();
			work.pop_back();
			const uint32_t bi = jit_compile(a);
			if (bi == kJitNone) continue;
			const JitBlock b = m_jit_blocks[bi];
			follow(b.pc, b.count, b.words);
			made++;
		}
	};
	drain();
	for (uint32_t base : near)
		for (uint32_t a = base; a < base + kStretch; a++)
		{
			if (enter.count(a) || !word(a)) continue;
			const size_t before = made;
			add(a);
			drain();
			filled_far += made - before;
		}
	if (made >= kMost) std::fprintf(stderr, "recompiler: more than %zu blocks outside the program RAM - the search was stopped\n", kMost);

	// 2b. the repeat loops' bodies as the run loop asks for them in repeat mode. A block is cut at the end of an active
	//    repeat block (jit_form), so inside a loop the run loop wants blocks that the search above, made without a repeat
	//    block in mind, does not have: a block from each address of the body up to its end. Without them every pass
	//    of a loop ran as a run of a longer block's instructions (its second function: a call per instruction) - 59 of
	//    61 million such runs in a race of Cruis'n USA, a seventh of the main CPU's time on the cabinet's Cortex-A53.
	//    The loops are found in the code: RPTB (from the next word up to its address), RPTS (the next word alone).
	size_t made_repeat = 0, loops = 0;
	{
		using D = tms320c3x_device;
		std::set<std::pair<uint32_t, uint32_t>> bodies;   // (first, last)
		const size_t known = m_jit_blocks.size();
		for (size_t i = 1; i < known; i++)
		{
			const JitBlock b = m_jit_blocks[i];
			for (uint32_t w = 0; w < b.count; w++)
			{
				const uint32_t op = b.words[w], at = (b.pc + w) & 0xffffff;
				const auto h = s_tms320c3x_ops[op >> 21];
				if (h == &D::rptb_imm) bodies.insert({(at + 1) & 0xffffff, op & 0xffffff});
				else if (h == &D::rpts_reg || h == &D::rpts_dir || h == &D::rpts_ind || h == &D::rpts_imm) bodies.insert({(at + 1) & 0xffffff, (at + 1) & 0xffffff});
			}
		}
		for (const RecompKey &k : have)
			for (uint32_t w = 0; w < k.count; w++)
			{
				const uint32_t op = k.words[w], at = (k.pc + w) & 0xffffff;
				const auto h = s_tms320c3x_ops[op >> 21];
				if (h == &D::rptb_imm) bodies.insert({(at + 1) & 0xffffff, op & 0xffffff});
				else if (h == &D::rpts_reg || h == &D::rpts_dir || h == &D::rpts_ind || h == &D::rpts_imm) bodies.insert({(at + 1) & 0xffffff, (at + 1) & 0xffffff});
			}
		const uint32_t st = m_r[kRegST].i32[0], re = m_r[kRegRE].i32[0];
		for (const auto &[first, last] : bodies)
		{
			if (last < first || last - first > 1024 || !word(first) || !word(last)) continue;   // (a word that is data)
			loops++;
			m_r[kRegST].i32[0] = st | 0x100;   // (RM: the repeat block active, ending at `last`)
			m_r[kRegRE].i32[0] = last;
			for (uint32_t a = first; a <= last; a++)
				if (word(a) && jit_compile(a) != kJitNone) made_repeat++;
		}
		m_r[kRegST].i32[0] = st;
		m_r[kRegRE].i32[0] = re;
	}
	std::fprintf(stderr, "recompiler: %zu repeat loops, %zu blocks made for their bodies as repeat mode cuts them\n", loops, made_repeat);

	// 3. the report, and what the run executed against what was found
	if (m_recomp_code.size() != code.size()) m_recomp_code.assign(code.begin(), code.end());
	else for (size_t i = 0; i < code.size(); i++) if (!m_recomp_code[i]) m_recomp_code[i] = code[i];   // (with the earlier pass: see run())
	std::fprintf(stderr, "recompiler: code found in memory at");
	for (size_t a = 0; a < code.size();)
	{
		if (!code[a]) { a++; continue; }
		size_t b = a, gaps = 0;
		while (b < code.size() && code[b]) gaps += code[b++] == 2;
		std::fprintf(stderr, " %zX-%zX (%zu of %zu stretches taken as lying between code)", a * kStretch, b * kStretch - 1, gaps, b - a);
		a = b;
	}
	std::fprintf(stderr, "; %zu blocks made where none began, %zu words there are no instruction\n", filled, no_block);
	std::fprintf(stderr, "recompiler: outside the program RAM %zu blocks in %zu stretches", made, near.size());
	for (auto it = near.begin(); it != near.end();)
	{
		uint32_t a = *it, b = a;
		while (++it != near.end() && *it == b + kStretch) b = *it;
		std::fprintf(stderr, " %X-%X", a, b + kStretch - 1);
	}
	std::fprintf(stderr, "; %zu of the blocks made where none began\n", filled_far);
	size_t ran_words = 0, ran_missed = 0;
	for (uint32_t a = 0; a < kJitSpan && a < m_recomp_ran.size(); a++) if (m_recomp_ran[a]) { ran_words++; if (!code[a / kStretch]) { if (ran_missed++ < 8) std::fprintf(stderr, "recompiler: ran at %X, where no code was found\n", a); } }
	std::fprintf(stderr, "recompiler: of the %zu words of the program RAM the run executed, %zu lie where no code was found; of the blocks it ran outside the program RAM, %zu\n", ran_words, ran_missed, ran_outside);
}

bool tms320c3x_device::recomp_write(const char *path, const char *name, int parts) const
{
	using D = tms320c3x_device;
	// every block kept, and those made since the last flush; one of each (address, length, words)
	std::vector<RecompKey> keys = m_recomp_kept;
	for (size_t i = 1; i < m_jit_blocks.size(); i++)
	{
		const JitBlock &b = m_jit_blocks[i];
		if (b.count == 0) continue;
		RecompKey k{};
		k.pc = b.pc; k.count = b.count;
		std::memcpy(k.words, b.words, sizeof(k.words));
		keys.push_back(k);
	}
	// The blocks as other settings patch them (recomp_images, [0] the program of this run). A patch that changes only the
	// low 16 bits of a word needs nothing: a block reads them from memory. Where one replaces an instruction, the blocks
	// are made for that program too, in two ways:
	//   * the whole patched program is put through the translator's own search and forming (jit_precompile on a core of
	//     its own, with this run's hooks and labels), which finds every block a branch, a call or a label leads to - also
	//     where the patch moves a block's end or adds code;
	//   * a block the run reached another way (a jump through a table, the rest of a block) is made again with the
	//     patched words, when it stays the same block: the branches where they were.
	if (recomp_images && recomp_images->size() > 1)
	{
		const std::vector<uint32_t> &base = (*recomp_images)[0];
		const size_t have = keys.size();
		{
			std::set<RecompKey> seen(keys.begin(), keys.end());
			auto bus = std::make_unique<bus_t>();
			auto probe = std::make_unique<tms320c3x_device>(bus.get());
			std::copy(std::begin(hook_pc), std::end(hook_pc), std::begin(probe->hook_pc));
			probe->refresh_hooks();
			probe->jit_leaders = jit_leaders;
			probe->jit_enabled = true;
			probe->recomp_enabled = false;
			for (size_t v = 1; v < recomp_images->size(); v++)
			{
				std::vector<uint32_t> &img = (*recomp_images)[v];
				for (size_t page = 0; page * PAGE_WORDS < img.size(); page++) bus->rpage[page] = bus->wpage[page] = img.data() + page * PAGE_WORDS;
				if (probe->m_jit_mem) probe->jit_flush();
				probe->jit_precompile();
				// A word a setting writes whole (a distance in a table inside the code, 11 December 2026): no branch leads
				// to it or to the words in front of it, and the block that held them in this run's program is not the same
				// block with the other number. So a block is made at the word and at each of the 23 before it: every word
				// there can be entered with this setting too (recomp_verify counts them).
				for (size_t a = 0; a < img.size() && a < base.size() && a < kJitSpan; a++)
				{
					if (!((img[a] ^ base[a]) >> 16) || (!m_recomp_code.empty() && !m_recomp_code[a * m_recomp_code.size() / kJitSpan])) continue;
					for (size_t s = a < 23 ? 0 : a - 23; s <= a; s++) probe->jit_compile(uint32_t(s));
				}
				for (size_t i = 1; i < probe->m_jit_blocks.size(); i++)
				{
					const JitBlock &b = probe->m_jit_blocks[i];
					if (b.count == 0) continue;
					RecompKey k{};
					k.pc = b.pc; k.count = b.count;
					std::memcpy(k.words, b.words, sizeof(k.words));
					if (seen.insert(k).second) keys.push_back(k);   // (most blocks are the same in every one of them)
				}
			}
		}
		for (size_t i = 0; i < have; i++)
		{
			const RecompKey key = keys[i];
			if (size_t(key.pc) + key.count > base.size() || std::memcmp(key.words, &base[key.pc], key.count * sizeof(uint32_t)) != 0) continue;
			for (size_t v = 1; v < recomp_images->size(); v++)
			{
				const std::vector<uint32_t> &img = (*recomp_images)[v];
				RecompKey var = key;
				bool differs = false, same_block = true;
				for (uint32_t w = 0; w < key.count; w++)
				{
					var.words[w] = img[key.pc + w];
					if ((var.words[w] ^ key.words[w]) >> 16) differs = true;
					const bool flow = jit_class(key.words[w]) == kFlow;
					if (flow != (jit_class(var.words[w]) == kFlow)) same_block = false;
					if (flow && s_tms320c3x_ops[var.words[w] >> 21] != s_tms320c3x_ops[key.words[w] >> 21]) same_block = false;
				}
				if (differs && same_block) keys.push_back(var);
			}
		}
	}
	std::sort(keys.begin(), keys.end());
	keys.erase(std::unique(keys.begin(), keys.end(), [](const RecompKey &a, const RecompKey &b) { return !(a < b) && !(b < a); }), keys.end());
	if (keys.empty() || parts < 1) return false;

	// Data taken for code. The search ahead (jit_precompile) looks at every word of the program RAM: a word that reads as
	// a branch gives blocks, also in the tables and texts that fill three quarters of it. They never run, and they were
	// three quarters of a module. Only the blocks of the stretches recomp_follow() found to be code are written.
	// A block left out that runs after all is noted when it is reached (the game programs: recomp.log).
	if (!m_recomp_code.empty())
	{
		const size_t stretch = kJitSpan / m_recomp_code.size(), before = keys.size();
		keys.erase(std::remove_if(keys.begin(), keys.end(), [&](const RecompKey &k) {
			if (k.pc >= kJitSpan) return false;
			for (uint32_t w = 0; w < k.count && k.pc + w < kJitSpan; w++) if (m_recomp_code[(k.pc + w) / stretch]) return false;
			return true;
		}), keys.end());
		std::fprintf(stderr, "recompiler: %zu of %zu blocks lie where the program has code; the others (data the search took for code) are left out\n", keys.size(), before);
		if (keys.empty()) return false;
	}

	static auto cls_of = [](uint32_t op) { return D::jit_class(op); };
	static auto is_delayed = [](uint32_t op) {
		const auto h = s_tms320c3x_ops[op >> 21];
		return h == &D::brcd_imm || h == &D::brd_imm || h == &D::dbcd_imm || h == &D::brcd_reg || h == &D::dbcd_reg;
	};
	static auto is_brc = [](uint32_t op) { return s_tms320c3x_ops[op >> 21] == &D::brc_imm; };
	static auto is_brd = [](uint32_t op) { return s_tms320c3x_ops[op >> 21] == &D::brd_imm; };
	static auto by_reg = [](uint32_t op) { const auto h = s_tms320c3x_ops[op >> 21]; return h == &D::brcd_reg || h == &D::dbcd_reg; };
	static auto counts = [](uint32_t op) { const auto h = s_tms320c3x_ops[op >> 21]; return h == &D::dbcd_imm || h == &D::dbcd_reg; };

	const std::string id = ident(name);
	// The copy of the core must lay the object out as this program does (emu_compat.h, CRUISN_RC_COPY): the size of a
	// std::function here, and the places of the members the blocks use, checked when the file is compiled.
	char buf[256];
	// the repeat loops (see g_loop_starts)
	g_loop_starts.clear();
	for (const RecompKey &k : keys)
		for (uint32_t w = 0; w < k.count; w++)
		{
			const uint32_t op = k.words[w], at = (k.pc + w) & 0xffffff;
			const auto h = s_tms320c3x_ops[op >> 21];
			if (h == &D::rptb_imm) g_loop_starts.emplace(op & 0xffffff, (at + 1) & 0xffffff);
			else if (h == &D::rpts_reg || h == &D::rpts_dir || h == &D::rpts_ind || h == &D::rpts_imm) g_loop_starts.emplace((at + 1) & 0xffffff, (at + 1) & 0xffffff);
		}
	for (auto it = g_loop_starts.begin(); it != g_loop_starts.end();)
	{
		// (one entry per pair)
		auto next = std::next(it);
		while (next != g_loop_starts.end() && next->first == it->first && next->second == it->second) next = g_loop_starts.erase(next);
		it = next;
	}
	const std::string defines = rc_function_defines(sizeof(on_xf0), alignof(decltype(on_xf0)));
	static const char *const kLayoutMembers[] = {
#define RC_NAME(m) #m,
		C3X_RC_LAYOUT(RC_NAME)
#undef RC_NAME
	};
#ifdef _WIN32
	const std::string layout = recomp_layout_text() + rc_layout_function(kLayoutMembers, sizeof(kLayoutMembers) / sizeof(kLayoutMembers[0]));
	char size_assert[96];
	std::snprintf(size_assert, sizeof(size_assert), "\tstatic_assert(sizeof(D) == %zu, \"the core's layout\");\n", sizeof(tms320c3x_device));
#else
	const std::string layout = rc_layout_function(kLayoutMembers, sizeof(kLayoutMembers) / sizeof(kLayoutMembers[0]));
	const char *const size_assert = "";
#endif
	// The files hold about the same number of instructions each (not of blocks: the blocks of the upper addresses are
	// long), so that compiling them side by side takes as long as one of them.
	std::vector<size_t> bound(size_t(parts) + 1, keys.size());
	{
		uint64_t total = 0, sum = 0;
		for (const RecompKey &k : keys) total += k.count;
		bound[0] = 0;
		size_t next = 1;
		for (size_t i = 0; i < keys.size(); i++)
		{
			sum += keys[i].count;
			while (next < size_t(parts) && sum * uint64_t(parts) >= total * uint64_t(next)) bound[next++] = i + 1;
		}
	}
	// where the game's routines begin: the addresses its CALLs name
	std::vector<uint32_t> routine_entries;
	for (const RecompKey &k : keys)
		for (uint32_t w = 0; w < k.count; w++)
		{
			const auto h = s_tms320c3x_ops[k.words[w] >> 21];
			if (h == &D::call_imm) routine_entries.push_back(k.words[w] & 0xffffff);
			else if (h == &D::callc_imm) routine_entries.push_back((k.pc + w + 1 + uint32_t(int32_t(int16_t(k.words[w])))) & 0xffffff);
		}
	std::sort(routine_entries.begin(), routine_entries.end());
	routine_entries.erase(std::unique(routine_entries.begin(), routine_entries.end()), routine_entries.end());
	size_t routines_written = 0;
	for (int part = 0; part < parts; part++)
	{
		const size_t lo = bound[size_t(part)], hi = bound[size_t(part) + 1];
		const unsigned tag = hash32(id + "/" + std::to_string(part)) & 0x7fffffffu;
		std::string o;
		o.reserve((hi - lo) * 2048);
		char line[4096];
		std::snprintf(line, sizeof(line),
			"// The program of %s, recompiled from the ROMs by the headless tool (tools/recomp): part %d of %d, %zu blocks.\n"
			"// Generated while the program was built; not to be edited, not to be handed out (it is the game's code).\n"
			"//\n"
			"// The core is included here a second time under a name of this file's own (c3x_core_%08X): a copy of the\n"
			"// interpreter whose handlers the compiler puts into the blocks, with the opcode a constant. Its layout is the core's,\n"
			"// which the blocks are given.\n"
			"%s"
			"#include \"cpu/tms320c3x/c3x_recomp_registry.h\"\n"
			"#define tms320c3x_device c3x_core_%08X\n"
			"#define C3X_RC_COPY\n"
			"#include \"cpu/tms320c3x/tms320c3x.cpp\"\n"
			"#undef C3X_RC_COPY\n"
			"#undef tms320c3x_device\n\n"
			"static uint32_t kState%08X[2 * %zu];   // each block's index and page count (C3xRecompBlock::state)\n\n"
			"template <> struct c3x_recomp_part<0x%08Xu>\n{\n\tusing D = c3x_core_%08X;\n%s",
			name, part + 1, parts, hi - lo, tag, defines.c_str(), tag, tag, hi - lo, tag, tag, size_assert);
		o += line;
		o += layout;
		// the functions' names (two blocks of the same address and length with different words: the second one gets the
		// index too); the blocks that can be gone on to: those that lie in one page (the others are compared word by word
		// at every entry, which the run loop does)
		std::vector<std::string> names;
		std::multimap<uint32_t, RecompHere> here;
		for (size_t i = lo; i < hi; i++)
		{
			char fname[64];
			std::snprintf(fname, sizeof(fname), "b%06X_%u", keys[i].pc, keys[i].count);
			if (i > lo && keys[i - 1].pc == keys[i].pc && keys[i - 1].count == keys[i].count) std::snprintf(fname, sizeof(fname), "b%06X_%u_%zu", keys[i].pc, keys[i].count, i);
			names.push_back(fname);
			// (rep_span as jit_form has it: the delayed branch's place, or the last instruction's)
			uint32_t rep_span = keys[i].count - 1;
			{
				const uint32_t n = keys[i].count;
				if (n >= 4 && is_delayed(keys[i].words[n - 4]) && cls_of(keys[i].words[n - 3]) != kFlow && cls_of(keys[i].words[n - 2]) != kFlow && cls_of(keys[i].words[n - 1]) != kFlow) rep_span = n - 4;
			}
			if (keys[i].pc < kJitSpan && (keys[i].pc >> PAGE_SHIFT) == ((keys[i].pc + keys[i].count - 1) >> PAGE_SHIFT)) here.emplace(keys[i].pc, RecompHere{i - lo, keys[i].count, rep_span, fname});
		}
		std::snprintf(line, sizeof(line),
			"\t// may the next step be the block at `at` (n instructions, this file's block li)? What the translator's linked entry\n"
			"\t// tests (jit_compile): time for all of it, no repeat block that ends inside it, no hook, it is the block the table\n"
			"\t// holds there and memory is unchanged since it was last compared\n"
			"\tstatic CRUISN_FORCEINLINE bool go(D *c, uint32_t at, int n, uint32_t rep_span, size_t li)\n\t{\n"
			"\t\tif (c->m_icount < n || c->m_is_lopower || c->hook_filter[at & D::kHookMask]) return false;\n"
			"\t\tif ((c->m_r[21].i32[0] & 0x100) && uint32_t(c->m_r[26].i32[0] - at) < rep_span) return false;\n"
			"\t\tconst uint32_t *t = c->m_jit_ipage[0][at >> D::PAGE_SHIFT];\n"
			"\t\tconst uint32_t *st = kState%08X + 2 * li;\n"
			"\t\treturn t && st[0] && t[at & (D::PAGE_WORDS - 1)] == st[0] && st[1] && st[1] == c->m_jit_pagegen[at >> D::PAGE_SHIFT];\n\t}\n",
			tag);
		o += line;
		std::vector<std::vector<uint8_t>> var(hi - lo);
		for (size_t i = lo; i < hi; i++)
		{
			bool any = false;
			std::vector<uint8_t> v(keys[i].count, 0);
			for (uint32_t w = 0; w < keys[i].count; w++)
			{
				const uint32_t a = keys[i].pc + w;
				// (a word the patches change in its low 16 bits only: another word they put there has the same upper half)
				const uint32_t x = keys[i].words[w];
				bool low_only = false;
				for (auto it = std::lower_bound(recomp_variable.begin(), recomp_variable.end(), std::make_pair(a, 0u)); it != recomp_variable.end() && it->first == a; ++it)
					if (it->second != x && (it->second >> 16) == (x >> 16)) low_only = true;
				if (low_only && cls_of(x) != kFlow) { v[w] = 1; any = true; }
			}
			if (any) var[i - lo] = std::move(v);
		}
		o += "\t// a handler called, not built in (the blocks' second functions)\n"
		     "\tstatic CRUISN_NOINLINE void op_call(D *c, unsigned which, uint32_t op) { (c->*D::s_tms320c3x_ops[which])(op); }\n";
		// The routines. The blocks of one routine of the game - from an address a CALL names up to the next such address -
		// are written as one C++ function: each block under a label, entered through a switch (a block's own function is a
		// call of its routine's with the block's number, for the run loop and for blocks of other routines), and a block
		// that goes on to another block of its routine jumps to its label. What is tested before a block runs is the same
		// as between two functions (go). A routine's function holds kRoutineMax blocks at most (the compiler's time grows
		// faster than the function); a block that can not be gone on to (it crosses a page, or lies outside the program
		// RAM) stays a function of its own.
		constexpr size_t kRoutineMax = 48;
		std::vector<int> label_of(hi - lo, -1);         // a block's label in its routine's function (-1: a function of its own)
		std::vector<size_t> routine_of(hi - lo, 0);     // ...and the routine's first block
		std::vector<std::map<size_t, int>> locals;      // per routine: block (index in the file) -> label
		std::vector<size_t> local_of(hi - lo, 0);
		{
			std::vector<size_t> group;
			auto close = [&]() {
				if (group.size() > 1)
				{
					std::map<size_t, int> m;
					for (size_t j = 0; j < group.size(); j++) { m.emplace(group[j], int(j)); label_of[group[j]] = int(j); routine_of[group[j]] = group[0]; local_of[group[j]] = locals.size(); }
					locals.push_back(std::move(m));
				}
				group.clear();
			};
			for (size_t i = lo; i < hi; i++)
			{
				const bool linkable = keys[i].pc < kJitSpan && (keys[i].pc >> PAGE_SHIFT) == ((keys[i].pc + keys[i].count - 1) >> PAGE_SHIFT);
				if (!linkable) continue;
				const bool same_address = !group.empty() && keys[group.back() + lo].pc == keys[i].pc;
				if (!same_address && (group.size() >= kRoutineMax || std::binary_search(routine_entries.begin(), routine_entries.end(), keys[i].pc))) close();
				group.push_back(i - lo);
			}
			close();
		}
		routines_written += locals.size();
		for (size_t i = lo; i < hi; i++)
			if (label_of[i - lo] == 0)
			{
				const std::map<size_t, int> &local = locals[local_of[i - lo]];
				std::snprintf(line, sizeof(line), "static void *r_%s(tms320c3x_device *core, unsigned entry)\n{\n"
				              "\tD *const c = reinterpret_cast<D *>(core);\n\tint &ic = c->m_icount; uint32_t &pc = c->m_pc; (void)ic; (void)pc;\n\tswitch (entry)\n\t{\n", names[i - lo].c_str());
				o += line;
				for (const auto &m : local) { std::snprintf(line, sizeof(line), "\tcase %d: goto L%d;\n", m.second, m.second); o += line; }
				o += "\tdefault: return nullptr;\n\t}\n";
				for (const auto &m : local)
				{
					const size_t b = m.first;
					emit_block(o, keys[b + lo], names[b].c_str(), here, var[b].empty() ? nullptr : var[b].data(), cls_of, is_delayed, is_brc, is_brd, by_reg, counts, m.second, &local);
				}
				o += "}\n";
				for (const auto &m : local)
				{
					std::snprintf(line, sizeof(line), "static void *%s(tms320c3x_device *core) { return r_%s(core, %d); }\n", names[m.first].c_str(), names[i - lo].c_str(), m.second);
					o += line;
				}
			}
		// (a second function for the blocks that lie in one page)
		std::vector<uint8_t> has_part(hi - lo, 0);
		std::vector<int> delay_of(hi - lo, -1);
		for (size_t i = lo; i < hi; i++)
		{
			const uint8_t *v = var[i - lo].empty() ? nullptr : var[i - lo].data();
			if (label_of[i - lo] < 0) emit_block(o, keys[i], names[i - lo].c_str(), here, v, cls_of, is_delayed, is_brc, is_brd, by_reg, counts);
			const uint32_t n = keys[i].count;
			if (n >= 4 && is_delayed(keys[i].words[n - 4]) && cls_of(keys[i].words[n - 3]) != kFlow && cls_of(keys[i].words[n - 2]) != kFlow && cls_of(keys[i].words[n - 1]) != kFlow) delay_of[i - lo] = int(n) - 4;
			if ((keys[i].pc >> PAGE_SHIFT) != ((keys[i].pc + n - 1) >> PAGE_SHIFT)) continue;
			has_part[i - lo] = 1;
			emit_part(o, keys[i], names[i - lo].c_str(), v, cls_of, is_delayed, is_brc, is_brd, by_reg, counts);
		}
		o += "};\n\nnamespace {\nusing P = c3x_recomp_part<";
		std::snprintf(line, sizeof(line), "0x%08Xu>;\nconst uint32_t kWords[] = {\n", tag); o += line;
		for (size_t i = lo; i < hi; i++)
		{
			o += "\t";
			for (uint32_t w = 0; w < keys[i].count; w++) { std::snprintf(line, sizeof(line), "0x%08Xu,", keys[i].words[w]); o += line; }
			o += "\n";
		}
		o += "};\nconst uint32_t kMasks[] = {\n";
		std::vector<size_t> mask_at(hi - lo, ~size_t(0));
		size_t masks = 0;
		for (size_t i = lo; i < hi; i++)
		{
			if (var[i - lo].empty()) continue;
			mask_at[i - lo] = masks;
			o += "\t";
			for (uint32_t w = 0; w < keys[i].count; w++) { o += var[i - lo][w] ? "0xFFFF0000u," : "0xFFFFFFFFu,"; masks++; }
			o += "\n";
		}
		if (!masks) o += "\t0\n";
		o += "};\nconst C3xRecompBlock kBlocks[] = {\n";
		size_t at = 0;
		for (size_t i = lo; i < hi; i++)
		{
			char mask[48] = "nullptr";
			if (mask_at[i - lo] != ~size_t(0)) std::snprintf(mask, sizeof(mask), "kMasks + %zu", mask_at[i - lo]);
			char part[80] = "nullptr";
			if (has_part[i - lo]) std::snprintf(part, sizeof(part), "&P::%s_p", names[i - lo].c_str());
			std::snprintf(line, sizeof(line), "\t{0x%06Xu, %u, kWords + %zu, &P::%s, kState%08X + %zu, %s, %s, %d},\n", keys[i].pc, keys[i].count, at, names[i - lo].c_str(), tag, 2 * (i - lo), mask, part, delay_of[i - lo]); o += line;
			at += keys[i].count;
		}
		std::snprintf(line, sizeof(line), "};\nC3xRecompSet kSet = {\"%s\", kBlocks, %zu, nullptr, P::layout()};\n[[maybe_unused]] const int kRegistered = (c3x_recomp_register(&kSet), 0);\n}\n", name, hi - lo);
		o += line;
		// the file is only written when it changes (the build compiles again what is new)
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
	std::fprintf(stderr, "recompiled %zu blocks of %s into %d files %s_*.cpp, %zu routines with more than one block (%zu addresses are called)\n", keys.size(), name, parts, path, routines_written, routine_entries.size());
	return true;
}
