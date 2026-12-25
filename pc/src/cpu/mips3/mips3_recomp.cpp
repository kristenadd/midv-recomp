// The static recompilation of the MIPS core (mips3_recomp.h): the code finder, the C++ writer and the game program's
// side (registering a module's blocks). See tools/recomp/README.md for how the modules are made and used.
//
// What a block is, is the interpreter's rule (Mips3::interpret_block): from its address up to a branch or jump and its
// delay slot, or up to an ERET, SYSCALL or BREAK; an exception may end it anywhere. A recompiled block does exactly what
// the interpreter does there: it calls the same handlers (mips3_ops.h) by name with the instruction word and its address
// as constants, so the compiler builds them in and decodes at compile time; it keeps the program counter as the
// interpreter keeps it (devices read it), and it takes the block's cycles off the count only where it ends - at its end,
// at an exception with the cycles of the instructions run so far, at a branch-likely not taken - as constants, the
// machine's hotspots included.
//
// A block that ends with a branch or jump to an address in its own chunk goes on there itself (a goto) when the run loop
// would start that block next anyway: cycles left in the slice, no interrupt to look at, and the target's flag set - which
// the core sets once it has found that block's words in memory, and never for an address with a hook (Mips3::Block). The
// block's bookkeeping is the run loop's own (block_end, mips3_ops.h), so the result is the same; what is saved is the
// way out to the run loop and back in through the chunk's switch, for most blocks of a loop.
//
// Where the code is: the game's program is loaded by the boot ROM from the hard disk into RAM, so it is found in memory
// after the recompiler's run (the boot ROM itself, too). Seeds are the exception vectors, every block the run started and
// the targets of the branches, jumps and calls of the code found; then addresses into the code that lie in memory (jump
// tables, function pointers) and that LUI / ADDIU pairs in the code make; the gaps between pieces of code that read as
// instructions throughout are code as well. EVERY word of the code found is a block's beginning: an ERET may return to
// any instruction (an interrupt taken at a write of Cause or Status resumes at the next one), and a branch may lead into
// another branch's delay slot. A run of code is one C++ function, entered through a switch: an instruction falls through
// to the next one as in the interpreter, so each word is written once (a delay slot twice where it is a beginning: as the
// end of its branch's block, and as the beginning of its own).
//
// Not every beginning is compiled as one. The function has a way in only where a block is expected to begin: at the
// targets of the branches, jumps and calls of the code found, after every block's end, after a write of a COP0 register,
// at the addresses memory holds or the code makes, at the vectors, at the first word of a run of code, and wherever the
// recompiler's run began a block. Between two such places the code is one straight piece, which the compiler works
// through as a whole. Every other word is registered as a block without a function (Mips3::Block::fn): if the program
// does begin a block there - after an exception inside a block, say - the interpreter runs it, with the same result.
//
// For the same reason a load or store uses the short handlers (mips3_ops.h `fast`) unless the recompiler's run saw that
// instruction go to a device: they have no call in them, and an access that is not plain memory leaves the function,
// and the interpreter runs the rest of the block (Mips3::resume) - the block's cycles still taken at its end, so the
// device sees the time it would see in a block that runs through.
//
// Code that the run saw at an address and that was overwritten later (the boot ROM's loader, the program loaded over it)
// is kept as blocks of their own: Mips3::find_block uses the block whose words memory holds.
#include "mips3_recomp.h"
#include "mips3.h"
#include "mips3_ops.h"
#include "mips3_recomp_lean.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace mips {

// (the registry's block is registered as the core's)
static_assert(sizeof(Mips3RecompBlock) == sizeof(Mips3::Block) && offsetof(Mips3RecompBlock, pc) == offsetof(Mips3::Block, pc) &&
              offsetof(Mips3RecompBlock, words) == offsetof(Mips3::Block, words) && offsetof(Mips3RecompBlock, code) == offsetof(Mips3::Block, code) &&
              offsetof(Mips3RecompBlock, fn) == offsetof(Mips3::Block, fn) && offsetof(Mips3RecompBlock, chain) == offsetof(Mips3::Block, chain),
              "Mips3RecompBlock is Mips3::Block");
static_assert(sizeof(Mips3RecompChunk) == sizeof(Mips3::LeanChunk) && offsetof(Mips3RecompChunk, code) == offsetof(Mips3::LeanChunk, code) &&
              offsetof(Mips3RecompChunk, chain) == offsetof(Mips3::LeanChunk, chain) && offsetof(Mips3RecompChunk, parts) == offsetof(Mips3::LeanChunk, parts),
              "Mips3RecompChunk is Mips3::LeanChunk");

namespace {

uint32_t hash32(const std::string &s)
{
	uint32_t h = 2166136261u;
	for (unsigned char ch : s) { h ^= ch; h *= 16777619u; }
	return h;
}

const Mips3RcHost kHost = {
	[](Mips3 &c, int e, uint32_t ipc) { c.generate_exception(e, ipc); },
	[](Mips3 &c, int e, uint32_t a, uint32_t ipc) { c.generate_tlb_exception(e, a, ipc); },
	[](Mips3 &c, int e, uint32_t a, uint32_t ipc) { c.address_error(e, a, ipc); },
	[](Mips3 &c, int idx) { return c.get_cop0_reg(idx); },
	[](Mips3 &c, int idx, uint64_t v, uint32_t ipc) { return c.set_cop0_reg(idx, v, ipc); },
	[](Mips3 &c, int idx) { return c.get_cop1_creg(idx); },
	[](Mips3 &c, int idx, uint32_t v) { c.set_cop1_creg(idx, v); },
	[](Mips3 &c) { c.tlbr(); },
	[](Mips3 &c) { c.tlbwi(); },
	[](Mips3 &c) { c.tlbwr(); },
	[](Mips3 &c) { c.tlbp(); },
	[](Mips3 &c) { c.update_sr(); },
	[](Mips3 &c, uint32_t pa, uint32_t mask) { return c.read32_slow(pa, mask); },
	[](Mips3 &c, uint32_t pa, uint32_t d, uint32_t mask) { c.write32_slow(pa, d, mask); },
};

bool branchy(Flow f) { return f == Flow::branch || f == Flow::branch_likely || f == Flow::jump || f == Flow::jump_reg; }
bool ends_here(Flow f) { return f == Flow::eret || f == Flow::exception; }

// a word that is no instruction of this program: reserved encodings (MAME's handle_extra_*), invalid ones, COP2
// the loads and stores that have a short handler (mips3_ops.h `fast`)
bool has_fast(Op o)
{
	switch (o)
	{
	case Op::lb: case Op::lbu: case Op::lh: case Op::lhu: case Op::lw: case Op::lwu: case Op::ld:
	case Op::sb: case Op::sh: case Op::sw: case Op::sd:
	case Op::lwc1: case Op::ldc1: case Op::swc1: case Op::sdc1:
		return true;
	default:
		return false;
	}
}

bool bad_op(uint32_t op)
{
	const Op o = decode(op);
	return o == Op::invalid || o == Op::nop_extra || o == Op::lwc2 || o == Op::swc2;
}

constexpr uint32_t kMaxBlock = 4096;      // (a block longer than this is no code: no branch in 16 KB)
constexpr uint32_t kZeroRun = 8;          // that many zero words (NOPs) in a row are padding or data, not code: compiled code has at
                                          // most a few (the hazards after a COP0 write)
constexpr uint32_t kChunk = 256;          // the beginnings in one C++ function (the compiler's time grows faster than the function)

} // namespace

// The members the blocks use, as the checks a generated file makes when it is compiled; and a number made of them, which
// a set carries: a module made by another build of the program is not used.
std::string mips3_recomp_layout_text()
{
	char buf[256];
	std::string t;
#define RC_AT(m) std::snprintf(buf, sizeof(buf), "static_assert(offsetof(mips::Mips3, " #m ") == %zu, \"the core's layout: " #m "\");\n", offsetof(Mips3, m)); t += buf;
	RC_AT(r) RC_AT(cpr0) RC_AT(cpr1) RC_AT(ccr1) RC_AT(cf1) RC_AT(pc) RC_AT(nextpc) RC_AT(icount) RC_AT(llbit) RC_AT(lladdr)
	RC_AT(count_zero_time) RC_AT(random_zero_time) RC_AT(compare_armed) RC_AT(checkints) RC_AT(badcop_value) RC_AT(user_check)
	RC_AT(overclock_q4) RC_AT(slice_break) RC_AT(oc_rest) RC_AT(block_before) RC_AT(blocks_run) RC_AT(chain) RC_AT(resume)
	RC_AT(tlb) RC_AT(vtlb) RC_AT(rfast) RC_AT(wfast) RC_AT(vr) RC_AT(vw)
#undef RC_AT
	return t;
}

uint32_t mips3_recomp_layout()
{
	return hash32(mips3_recomp_layout_text() + std::to_string(MIPS3_RC_ABI) + "/" + std::to_string(32));
}

uint32_t mips3_recomp_hotspots(const Mips3 &cpu)
{
	std::map<uint32_t, std::pair<uint32_t, uint32_t>> h;
	for (const auto &e : cpu.hotspots()) h[e.first] = { e.second.opcode, e.second.cycles };
	std::string s;
	char buf[64];
	for (const auto &e : h) { std::snprintf(buf, sizeof(buf), "%08X:%08X:%u;", e.first, e.second.first, e.second.second); s += buf; }
	return hash32(s);
}

const Mips3RcHost *mips3_recomp_host() { return &kHost; }

size_t mips3_recomp_attach(Mips3 &cpu, const std::string &version, std::string &log)
{
	size_t blocks = 0, sets = 0;
	for (const Mips3RecompSet *s = mips3_recomp_sets(); s; s = s->next)
	{
		if (version != s->name) continue;
		if (s->layout != mips3_recomp_layout()) { log = "the module of " + version + " was made for another build of this program"; return 0; }
		if (s->hotspots != mips3_recomp_hotspots(cpu)) { log = "the module of " + version + " was made for other hotspots of the machine"; return 0; }
		*s->host = &kHost;
		cpu.register_blocks(reinterpret_cast<const Mips3::Block *>(s->blocks), s->count);
		if (s->nchunks) cpu.register_lean(reinterpret_cast<const Mips3::LeanChunk *>(s->chunks), s->nchunks, s->ram_size);
		blocks += s->count;
		sets++;
	}
	if (!sets) { log = "no recompiled module of " + version + " is loaded"; return 0; }
	char buf[160];
	std::snprintf(buf, sizeof(buf), "%zu blocks of the recompiled program of %s registered (%zu files)", blocks, version.c_str(), sets);
	log = buf;
	return blocks;
}

// ------------------------------------------------------------------ the recompiler

struct Mips3Recompiler::Impl
{
	explicit Impl(Mips3 &c) : cpu(c) {}
	Mips3 &cpu;
	// code: per word, an instruction of the program; way_in: a block is expected to begin there (find_code); lo / hi:
	// the code's hull, in words
	struct Space { uint32_t va, size; std::vector<uint8_t> code, way_in; uint32_t lo = ~0u, hi = 0; };
	std::vector<Space> spaces;
	// every block the interpreter started: its address -> the versions of its words seen there
	std::unordered_map<uint32_t, std::vector<std::vector<uint32_t>>> seen;
	uint64_t starts = 0;
	std::vector<uint32_t> scratch;
	// the instructions whose memory access went to a device in the run (Mips3::on_slow_access)
	std::unordered_set<uint32_t> slow;
	void way_in(uint32_t va, bool sure = true)
	{
		if (sure) strong.insert(va);
		const int s = space_of(va);
		if (s >= 0 && !(va & 3)) spaces[size_t(s)].way_in[(va - spaces[size_t(s)].va) >> 2] = 1;
	}

	int space_of(uint32_t va) const
	{
		for (size_t i = 0; i < spaces.size(); i++)
			if (va - spaces[i].va < spaces[i].size) return int(i);
		return -1;
	}
	std::vector<std::vector<uint32_t>> held;   // (a snapshot's memory, by space: 2 values a word, there or not and what)
	bool word(uint32_t va, uint32_t &op) const
	{
		if (held.empty()) return cpu.fetch(va, op);
		const int s = space_of(va);
		if (s < 0 || (va & 3)) return false;
		const uint32_t *p = &held[size_t(s)][2 * ((va - spaces[size_t(s)].va) >> 2)];
		op = p[1];
		return p[0] != 0;
	}
	bool snapshot(const char *path, bool save);
	std::unordered_set<uint32_t> strong;       // the ways in that are more than a number in memory that looks like an address
	bool lean = false, lean_chain = false;
	// a block's words as the interpreter takes them from memory now; false: no block there (no mapping, or no end)
	bool block_words(uint32_t pc, std::vector<uint32_t> &out) const
	{
		out.clear();
		for (uint32_t k = 0; k < kMaxBlock; k++)
		{
			uint32_t op;
			if (!word(pc + 4 * k, op)) return false;
			out.push_back(op);
			const Flow f = flow_of(op);
			if (ends_here(f)) return true;
			if (branchy(f))
			{
				if (!word(pc + 4 * k + 4, op)) return false;
				out.push_back(op);
				return true;
			}
		}
		return false;
	}
	// the word at va begins kZeroRun zero words
	bool zero_run(uint32_t va) const
	{
		for (uint32_t k = 0; k < kZeroRun; k++)
		{
			uint32_t op;
			if (!word(va + 4 * k, op) || op != 0) return false;
		}
		return true;
	}
	bool is_code(uint32_t va) const
	{
		const int s = space_of(va);
		return s >= 0 && spaces[size_t(s)].code[(va - spaces[size_t(s)].va) >> 2];
	}
	size_t follow(uint32_t seed);
	void find_code();
	struct Chunk
	{
		uint32_t base;
		std::vector<uint32_t> words;
		std::vector<uint8_t> entry;   // per word: a block begins there - 1: with a way into the function, 2: left to the interpreter
		std::vector<LeanPiece> pieces;   // (lean, with a profile: more than one; none: the words from base on)
		uint32_t addr(size_t k) const
		{
			for (const LeanPiece &p : pieces) { if (k < p.words) return p.pc + 4 * uint32_t(k); k -= p.words; }
			return base + 4 * uint32_t(k);
		}
	};
	std::vector<Chunk> chunks_of_memory();
	void group_by_calls(std::vector<Chunk> &chunks, const char *profile) const;
};

Mips3Recompiler::Mips3Recompiler(Mips3 &cpu) : m(std::make_unique<Impl>(cpu)) {}
Mips3Recompiler::~Mips3Recompiler() = default;

void Mips3Recompiler::add_space(uint32_t va, uint32_t size)
{
	Impl::Space s;
	s.va = va & ~3u;
	s.size = size & ~3u;
	s.code.assign(s.size / 4, 0);
	s.way_in.assign(s.size / 4, 0);
	m->spaces.push_back(std::move(s));
}

// What the run found - memory, the blocks seen, the instructions that went to a device - kept in a file or taken from one:
// the generator can then be tried again without the run (development; RECOMP_SNAP, main_seattle_headless.cpp).
bool Mips3Recompiler::Impl::snapshot(const char *path, bool save)
{
	FILE *f = std::fopen(path, save ? "wb" : "rb");
	if (!f) return false;
	bool ok = true;
	auto put = [&](const void *p, size_t n) { ok = ok && std::fwrite(p, 1, n, f) == n; };
	auto get = [&](void *p, size_t n) { ok = ok && std::fread(p, 1, n, f) == n; };
	auto put32 = [&](uint32_t v) { put(&v, 4); };
	auto get32 = [&]() { uint32_t v = 0; get(&v, 4); return v; };
	if (save)
	{
		for (const Space &s : spaces)
			for (uint32_t w = 0; w < s.size / 4; w++) { uint32_t op = 0; put32(word(s.va + 4 * w, op)); put32(op); }
		put32(uint32_t(slow.size()));
		for (uint32_t a : slow) put32(a);
		put32(uint32_t(seen.size()));
		for (const auto &e : seen)
		{
			put32(e.first); put32(uint32_t(e.second.size()));
			for (const auto &v : e.second) { put32(uint32_t(v.size())); put(v.data(), 4 * v.size()); }
		}
	}
	else
	{
		for (const Space &s : spaces) { held.emplace_back(s.size / 2); get(held.back().data(), 2 * size_t(s.size)); }
		for (uint32_t n = get32(); ok && n; n--) slow.insert(get32());
		for (uint32_t n = get32(); ok && n; n--)
		{
			const uint32_t pc = get32();
			auto &e = seen[pc];
			for (uint32_t k = get32(); ok && k; k--) { std::vector<uint32_t> v(get32()); get(v.data(), 4 * v.size()); e.push_back(std::move(v)); }
		}
	}
	std::fclose(f);
	return ok;
}

bool Mips3Recompiler::load(const char *path) { return m->snapshot(path, false); }

void Mips3Recompiler::collect()
{
	Impl *p = m.get();
	m->cpu.on_block_start = [p](uint32_t pc) {
		p->starts++;
		if (!p->block_words(pc, p->scratch)) return;
		std::vector<std::vector<uint32_t>> &v = p->seen[pc];
		for (const std::vector<uint32_t> &have : v)
			if (have == p->scratch) return;
		v.push_back(p->scratch);
	};
	m->cpu.on_slow_access = [p](uint32_t ipc) { p->slow.insert(ipc); };
}

// Follows the code from an address: straight on, into every branch's, jump's and call's target, past calls and
// conditional branches; it stops after an unconditional branch or jump and its delay slot, at an ERET, and at a word that
// is no instruction. Returns the words found.
size_t Mips3Recompiler::Impl::follow(uint32_t seed)
{
	size_t found = 0;
	std::vector<uint32_t> work{ seed };
	auto mark = [&](uint32_t va) -> bool {
		const int s = space_of(va);
		if (s < 0) return false;
		Space &sp = spaces[size_t(s)];
		uint8_t &c = sp.code[(va - sp.va) >> 2];
		if (c) return false;
		c = 1;
		found++;
		return true;
	};
	while (!work.empty())
	{
		uint32_t pc = work.back();
		work.pop_back();
		for (;;)
		{
			if (space_of(pc) < 0 || is_code(pc)) break;
			uint32_t op;
			if (!word(pc, op) || bad_op(op) || (op == 0 && zero_run(pc))) break;
			mark(pc);
			const Flow f = flow_of(op);
			if (f == Flow::none || f == Flow::exception) { pc += 4; continue; }   // (BREAK after a division's test: the code goes on)
			if (f == Flow::eret) break;
			uint32_t dop;
			if (word(pc + 4, dop) && !bad_op(dop)) mark(pc + 4);
			const Op o = decode(op);
			bool goes_on = true;
			switch (f)
			{
			case Flow::branch:
			case Flow::branch_likely:
				work.push_back(pc + 4 + (uint32_t(int32_t(int16_t(op))) << 2));
				if (o == Op::beq && M_RS == 0 && M_RT == 0) goes_on = false;   // (B)
				if (o == Op::bgez && M_RS == 0) goes_on = false;
				break;
			case Flow::jump:
				work.push_back(((pc + 4) & 0xf0000000) | (M_LIMM << 2));
				goes_on = o == Op::jal;
				break;
			case Flow::jump_reg: goes_on = o == Op::jalr; break;
			default: break;
			}
			if (!goes_on) break;
			pc += 8;
		}
	}
	return found;
}

void Mips3Recompiler::Impl::find_code()
{
	for (Space &s : spaces) { std::fill(s.code.begin(), s.code.end(), 0); std::fill(s.way_in.begin(), s.way_in.end(), 0); }
	// 1. the exception vectors, and every block the run started whose words memory still holds (with BEV the vectors are
	//    in the boot ROM; the RAM's are the game's)
	size_t strong = 0;
	for (uint32_t v : { 0xbfc00000u, 0xbfc00200u, 0xbfc00380u, 0x80000000u, 0x80000180u }) strong += follow(v);
	size_t ran_here = 0;
	for (const auto &e : seen)
	{
		if (!block_words(e.first, scratch)) continue;
		for (const std::vector<uint32_t> &v : e.second)
			if (v == scratch) { strong += follow(e.first); ran_here++; break; }
	}
	auto hulls = [&]() {
		for (Space &s : spaces)
		{
			s.lo = ~0u; s.hi = 0;
			for (uint32_t w = 0; w < s.code.size(); w++)
				if (s.code[w]) { s.lo = std::min(s.lo, w); s.hi = std::max(s.hi, w + 1); }
		}
	};
	hulls();
	// 2. addresses into the code's hull that memory holds (jump tables, function pointers) or that the code makes
	//    (LUI and ADDIU / ORI of the same register); the targets must read as code from there on
	auto in_hull = [&](uint32_t va) {
		if (va & 3) return false;
		const int s = space_of(va);
		if (s < 0) return false;
		const uint32_t w = (va - spaces[size_t(s)].va) >> 2;
		return w >= spaces[size_t(s)].lo && w < spaces[size_t(s)].hi;
	};
	size_t pointed = 0, made = 0, filled = 0;
	for (int round = 0; round < 4; round++)
	{
		size_t got = 0;
		for (const Space &s : spaces)
			for (uint32_t w = 0; w < s.size / 4; w++)
			{
				uint32_t v;
				if (!word(s.va + 4 * w, v) || !in_hull(v) || is_code(v)) continue;
				const size_t n = follow(v);
				pointed += n; got += n;
			}
		for (const Space &s : spaces)
			for (uint32_t w = s.lo; w < s.hi; w++)
			{
				uint32_t op;
				if (!s.code[w] || !word(s.va + 4 * w, op) || decode(op) != Op::lui) continue;
				const uint32_t reg = M_RT, hi = M_UIMM << 16;
				for (uint32_t k = 1; k <= 16 && w + k < s.hi; k++)
				{
					uint32_t o2;
					if (!word(s.va + 4 * (w + k), o2)) break;
					const Op d = decode(o2);
					if ((d == Op::addiu || d == Op::ori) && ((o2 >> 21) & 31) == reg)
					{
						const uint32_t v = d == Op::addiu ? hi + uint32_t(int32_t(int16_t(o2))) : hi | (o2 & 0xffff);
						if (in_hull(v) && !is_code(v)) { const size_t n = follow(v); made += n; got += n; }
					}
					if (((o2 >> 16) & 31) == reg && d != Op::sw && d != Op::sh && d != Op::sb && d != Op::sd) break;   // (the register written again)
				}
			}
		// 3. the gaps between pieces of code that read as instructions throughout (routines no address was found for,
		//    and the padding between them)
		for (Space &s : spaces)
		{
			uint32_t w = s.lo;
			while (w < s.hi)
			{
				if (s.code[w]) { w++; continue; }
				uint32_t e = w, zeros = 0;
				bool ok = true;
				while (e < s.hi && !s.code[e])
				{
					uint32_t op;
					if (!word(s.va + 4 * e, op) || bad_op(op)) ok = false;
					zeros = op == 0 ? zeros + 1 : 0;
					if (zeros >= kZeroRun) ok = false;
					e++;
				}
				if (ok && e < s.hi)
					for (uint32_t k = w; k < e; k++) { s.code[k] = 1; filled++; got++; }
				w = e;
			}
		}
		if (!got) break;
	}
	// 4. where a block is expected to begin (see the top of this file)
	for (uint32_t v : { 0xbfc00000u, 0xbfc00200u, 0xbfc00380u, 0x80000000u, 0x80000180u }) way_in(v);
	for (const auto &e : seen) way_in(e.first);
	for (const Space &s : spaces)
		for (uint32_t w = 0; w < s.size / 4; w++)
		{
			uint32_t op;
			if (!word(s.va + 4 * w, op)) continue;
			if (in_hull(op)) way_in(op, false);   // (an address in memory)
			if (!s.code[w]) continue;
			const uint32_t pc = s.va + 4 * w;
			if (w == 0 || !s.code[w - 1]) way_in(pc);
			const Flow f = flow_of(op);
			const Op o = decode(op);
			if (ends_here(f) || o == Op::mtc0 || o == Op::dmtc0) way_in(pc + 4);
			if (branchy(f)) way_in(pc + 8);
			if (f == Flow::branch || f == Flow::branch_likely) way_in(pc + 4 + (uint32_t(int32_t(int16_t(op))) << 2));
			if (f == Flow::jump) way_in(((pc + 4) & 0xf0000000) | (M_LIMM << 2));
			if (o == Op::lui)
			{
				// (an address the code makes, as in step 2)
				const uint32_t reg = M_RT, hi = M_UIMM << 16;
				for (uint32_t k = 1; k <= 16 && w + k < s.hi; k++)
				{
					uint32_t o2;
					if (!word(s.va + 4 * (w + k), o2)) break;
					const Op d = decode(o2);
					if ((d == Op::addiu || d == Op::ori) && ((o2 >> 21) & 31) == reg)
						way_in(d == Op::addiu ? hi + uint32_t(int32_t(int16_t(o2))) : hi | (o2 & 0xffff), false);
					if (((o2 >> 16) & 31) == reg && d != Op::sw && d != Op::sh && d != Op::sb && d != Op::sd) break;
				}
			}
		}
	size_t total = 0, ways = 0;
	for (const Space &s : spaces) for (uint8_t c : s.code) total += c;
	for (const Space &s : spaces) for (size_t w = 0; w < s.code.size(); w++) ways += s.code[w] && s.way_in[w];
	std::fprintf(stderr, "recompiler: %zu of the code's words are ways into it; %zu instructions went to a device in the run\n", ways, slow.size());
	std::fprintf(stderr, "recompiler: %llu blocks started in the run at %zu addresses (%zu of them hold the same words now); code found: "
	                     "%zu words (%zu from the vectors and what ran, %zu from addresses in memory, %zu made by the code, %zu in gaps)\n",
	             (unsigned long long)starts, seen.size(), ran_here, total, strong, pointed, made, filled);
	for (const Space &s : spaces)
		if (s.lo < s.hi)
		{
			size_t n = 0;
			for (uint8_t c : s.code) n += c;
			std::fprintf(stderr, "recompiler: code at %08X-%08X: %zu words\n", s.va + 4 * s.lo, s.va + 4 * s.hi - 1, n);
		}
}

// The code in memory as the runs of code words, cut into chunks of kChunk beginnings. A chunk holds the words up to the
// end of the block that its last beginning starts (beyond the run of code, or into the next chunk: those words are written
// in both).
std::vector<Mips3Recompiler::Impl::Chunk> Mips3Recompiler::Impl::chunks_of_memory()
{
	std::vector<Chunk> out;
	for (const Space &s : spaces)
	{
		uint32_t w = 0;
		const uint32_t nw = uint32_t(s.code.size());
		while (w < nw)
		{
			if (!s.code[w]) { w++; continue; }
			uint32_t e = w;
			while (e < nw && s.code[e]) e++;
			// the run [w, e): its words, and as many after it as its last block needs
			std::vector<uint32_t> words;
			for (uint32_t k = w; k < e; k++) { uint32_t op = 0; word(s.va + 4 * k, op); words.push_back(op); }
			const size_t run = words.size();
			{
				// (the last code word's block, followed to its end)
				auto have = [&](size_t q) {
					while (words.size() <= q)
					{
						uint32_t op;
						if (words.size() >= run + kMaxBlock || !word(s.va + 4 * (w + uint32_t(words.size())), op)) return false;
						words.push_back(op);
					}
					return true;
				};
				bool done = false;
				for (size_t q = run - 1; have(q); q++)
				{
					const Flow f = flow_of(words[q]);
					if (ends_here(f)) { done = true; break; }
					if (branchy(f)) { done = have(q + 1); break; }
				}
				if (!done) std::fprintf(stderr, "recompiler: the code at %08X-%08X has no end: its last blocks are left out\n", s.va + 4 * w, s.va + 4 * e - 1);
			}
			// where each beginning's block ends (-1: it does not end in the words there are)
			std::vector<int> end(words.size(), -1);
			for (size_t k = words.size(); k-- > 0;)
			{
				const Flow f = flow_of(words[k]);
				if (ends_here(f)) end[k] = int(k);
				else if (branchy(f)) end[k] = k + 1 < words.size() ? int(k + 1) : -1;
				else end[k] = k + 1 < words.size() ? end[k + 1] : -1;
			}
			// the chunks: kChunk beginnings each, cut where a branch's delay slot ends a block
			size_t from = 0;
			while (from < run)
			{
				size_t to = std::min(run, from + kChunk);
				if (lean_chain) to = lean_cut(words, run, from);
				else if (to < run)
					for (size_t t = to; t > from + kChunk / 2; t--)
						if (t >= 2 && branchy(flow_of(words[t - 2]))) { to = t; break; }
				Chunk c;
				c.base = s.va + 4 * (w + uint32_t(from));
				int last = -1;
				for (size_t k = from; k < to; k++) last = std::max(last, end[k]);
				const size_t len = last < 0 ? to - from : std::max(to, size_t(last) + 1) - from;
				c.words.assign(words.begin() + from, words.begin() + from + len);
				c.entry.assign(len, 0);
				for (size_t k = from; k < to; k++) if (end[k] >= 0) c.entry[k - from] = s.way_in[w + k] ? 1 : 2;
				out.push_back(std::move(c));
				from = to;
			}
			w = e;
		}
	}
	return out;
}

// The lean chunks again, by who calls whom: a profile (lines of "called address, return address, calls", hexadecimal and
// decimal, from a run) says which routines go together. The routines it names leave their chunks and are put together,
// the busiest pairs first, up to kMost words; a small routine called from several such functions is copied into each
// (its own function stays the one the run loop knows).
void Mips3Recompiler::Impl::group_by_calls(std::vector<Chunk> &chunks, const char *profile) const
{
	const size_t kMost = std::getenv("RECOMP_GROUP") ? size_t(std::atoi(std::getenv("RECOMP_GROUP"))) : 1200;
	constexpr size_t kCopy = 250, kCopies = 1400;
	struct Edge { uint32_t to, from; uint64_t n; };
	std::vector<Edge> edges;
	uint64_t all = 0;
	if (FILE *f = std::fopen(profile, "r"))
	{
		unsigned to, ra; unsigned long long n;
		while (std::fscanf(f, "%x %x %llu", &to, &ra, &n) == 3) { edges.push_back({ to, ra, n }); all += n; }
		std::fclose(f);
	}
	else { std::fprintf(stderr, "recompiler: no profile %s\n", profile); return; }
	// where routines begin: what the code or the profile calls
	std::unordered_set<uint32_t> called;
	std::unordered_map<uint32_t, std::pair<size_t, size_t>> where;   // a word -> its chunk and place (not the words after the chunk's own beginnings)
	auto call_at = [&](uint32_t pc) {
		auto it = where.find(pc);
		if (it == where.end()) return false;
		const Op o = decode(chunks[it->second.first].words[it->second.second]);
		return o == Op::jal || o == Op::jalr;
	};
	for (size_t i = 0; i < chunks.size(); i++)
		for (size_t k = 0; k < chunks[i].words.size(); k++)
		{
			const uint32_t pc = chunks[i].base + 4 * uint32_t(k), op = chunks[i].words[k];
			if (chunks[i].entry[k]) where[pc] = { i, k };
			if (decode(op) == Op::jal) called.insert(((pc + 4) & 0xf0000000u) | (M_LIMM << 2));
		}
	std::vector<Edge> calls;
	for (const Edge &e : edges) if (where.count(e.to) && call_at(e.from - 8) && (called.count(e.to) || decode(chunks[where[e.from - 8].first].words[where[e.from - 8].second]) == Op::jalr)) { called.insert(e.to); calls.push_back(e); }
	std::sort(calls.begin(), calls.end(), [](const Edge &a, const Edge &b) { return a.n != b.n ? a.n > b.n : a.to != b.to ? a.to < b.to : a.from < b.from; });
	// the chunks' routines
	struct Routine { size_t chunk, from, to; int group = -1; };
	std::vector<Routine> routine;
	std::unordered_map<uint32_t, int> of;   // a word -> its routine
	for (size_t i = 0; i < chunks.size(); i++)
	{
		const std::vector<uint32_t> &w = chunks[i].words;
		const size_t len = w.size();
		std::vector<int> cross(len + 2, 0);
		for (size_t k = 0; k < len; k++)
		{
			const uint32_t op = w[k];
			const Flow f = flow_of(op);
			int64_t to;
			if (f == Flow::branch || f == Flow::branch_likely) to = int64_t(k) + 1 + M_SIMM;
			else if (decode(op) == Op::j) to = (int64_t((chunks[i].base & 0xf0000000u) | (M_LIMM << 2)) - int64_t(chunks[i].base)) / 4;
			else continue;
			if (to < 0 || to >= int64_t(len)) continue;
			const int64_t a = std::min<int64_t>(int64_t(k), to), b = std::max<int64_t>(int64_t(k) + 1, to);
			cross[size_t(a + 1)]++; cross[size_t(b) + 1]--;
		}
		size_t from = 0; int n = 0;
		auto add = [&](size_t to) { routine.push_back({ i, from, to }); for (size_t k = from; k < to; k++) if (chunks[i].entry[k]) of[chunks[i].base + 4 * uint32_t(k)] = int(routine.size() - 1); from = to; };
		for (size_t t = 0; t < len; t++)
		{
			n += cross[t];
			if (!t || n || !chunks[i].entry[t] || !called.count(chunks[i].base + 4 * uint32_t(t))) continue;
			size_t b = t;   // (the filling between routines goes to the one before)
			while (b > from + 2 && w[b - 1] == 0 && !branchy(flow_of(w[b - 2]))) b--;
			if (b < from + 2) continue;
			const Op o = decode(w[b - 2]);
			if (o == Op::jr || o == Op::j) add(t);
		}
		add(len);
	}
	auto size_of = [&](int r) { return routine[size_t(r)].to - routine[size_t(r)].from; };
	struct Group { std::vector<int> own, copies; size_t words = 0, copied = 0; };
	std::vector<Group> group;
	auto group_of = [&](int r) {
		if (routine[size_t(r)].group < 0) { routine[size_t(r)].group = int(group.size()); group.push_back({ { r }, {}, size_of(r), 0 }); }
		return routine[size_t(r)].group;
	};
	uint64_t inside = 0;
	for (const Edge &e : calls)
	{
		if (e.n * 5000 < all) break;
		const auto a = of.find(e.from - 8), b = of.find(e.to);
		if (a == of.end() || b == of.end()) continue;
		const int ga = group_of(a->second), gb = group_of(b->second);
		if (ga == gb) { inside += e.n; continue; }
		Group &A = group[size_t(ga)], &B = group[size_t(gb)];
		if (std::find(A.copies.begin(), A.copies.end(), b->second) != A.copies.end()) { inside += e.n; continue; }
		if (A.words + B.words + A.copied + B.copied <= kMost)
		{
			for (int r : B.own) { routine[size_t(r)].group = ga; A.own.push_back(r); }
			for (int r : B.copies) if (std::find(A.copies.begin(), A.copies.end(), r) == A.copies.end()) A.copies.push_back(r);
			A.words += B.words;
			A.copies.erase(std::remove_if(A.copies.begin(), A.copies.end(), [&](int r) { return routine[size_t(r)].group == ga; }), A.copies.end());
			A.copied = 0; for (int r : A.copies) A.copied += size_of(r);
			B = Group();
			inside += e.n;
		}
		else if (size_of(b->second) <= kCopy && A.copied + size_of(b->second) <= kCopies) { A.copies.push_back(b->second); A.copied += size_of(b->second); inside += e.n; }
	}
	// the chunks: the groups, then what is left of the old ones
	std::vector<Chunk> out;
	auto put = [&](Chunk &c, int r, bool copy) {
		const Routine &q = routine[size_t(r)];
		const Chunk &o = chunks[q.chunk];
		const uint32_t pc = o.base + 4 * uint32_t(q.from);
		if (c.words.empty()) c.base = pc;
		c.pieces.push_back({ pc, uint32_t(q.to - q.from) });
		for (size_t k = q.from; k < q.to; k++) { c.words.push_back(o.words[k]); c.entry.push_back(!copy ? o.entry[k] : o.entry[k] == 1 ? 3 : 0); }
	};
	size_t groups = 0;
	for (Group &g : group)
	{
		if (g.own.size() + g.copies.size() < 2) { for (int r : g.own) routine[size_t(r)].group = -1; continue; }
		std::sort(g.own.begin(), g.own.end());
		Chunk c;
		for (int r : g.own) put(c, r, false);
		for (int r : g.copies) put(c, r, true);
		out.push_back(std::move(c));
		groups++;
	}
	for (size_t r = 0; r < routine.size();)
	{
		size_t e = r;
		Chunk c;
		for (; e < routine.size() && routine[e].chunk == routine[r].chunk; e++) if (routine[e].group < 0) put(c, int(e), false);
		if (!c.words.empty())
		{
			// (neighbours are one piece again)
			std::vector<LeanPiece> p;
			for (const LeanPiece &q : c.pieces) if (!p.empty() && p.back().pc + 4 * p.back().words == q.pc) p.back().words += q.words; else p.push_back(q);
			c.pieces = p;
			out.push_back(std::move(c));
		}
		r = e;
	}
	std::fprintf(stderr, "recompiler: profile: %zu functions of routines that call each other; they hold %.1f %% of the profile's %llu calls from outside\n", groups, 100.0 * double(inside) / double(std::max<uint64_t>(all, 1)), (unsigned long long)all);
	chunks = std::move(out);
}

namespace {

// One chunk as a C++ function: a switch to the beginning the run loop asked for (c.pc), the beginning's cycles in `n`;
// then the instructions in order, a label at each way in. Writes the block table's lines into `table`. slow: the
// instructions that keep the full handlers.
void emit_chunk(std::string &o, std::string &table, size_t words_at, const Mips3 &cpu,
                uint32_t base, const std::vector<uint32_t> &w, const std::vector<uint8_t> &entry, const char *fname,
                const std::unordered_set<uint32_t> &slow)
{
	const size_t len = w.size();
	auto hot = [&](size_t k) -> int {
		auto h = cpu.hotspots().find(base + 4 * uint32_t(k));
		return (h != cpu.hotspots().end() && h->second.opcode == w[k]) ? int(h->second.cycles) : 0;
	};
	std::vector<int> cyc(len), rem(len, 0), end(len, -1);
	for (size_t k = 0; k < len; k++) cyc[k] = 1 + hot(k);
	// rem: the cycles of the instructions after this one in its block (entered here or before it)
	for (size_t k = len; k-- > 0;)
	{
		const Flow f = flow_of(w[k]);
		if (ends_here(f)) { end[k] = int(k); rem[k] = 0; }
		else if (branchy(f)) { if (k + 1 < len) { end[k] = int(k + 1); rem[k] = cyc[k + 1]; } }
		else if (k + 1 < len && end[k + 1] >= 0) { end[k] = end[k + 1]; rem[k] = cyc[k + 1] + rem[k + 1]; }
	}
	char line[512];
	std::snprintf(line, sizeof(line), "static void %s(Mips3 &c)\n{\n\tint n;\n\tswitch ((c.pc - 0x%08Xu) >> 2)\n\t{\n", fname, base);
	o += line;
	for (size_t k = 0; k < len; k++)
		if (entry[k] == 1 && end[k] >= 0)
		{
			std::snprintf(line, sizeof(line), "\tcase %zu: n = %d; goto L%zu;\n", k, cyc[k] + rem[k], k);
			o += line;
		}
	o += "\tdefault: return;\n\t}\n";
	// an instruction: pc at the next one, its handler, and the ways out - `taken` the cycles to take when it took an
	// exception; a load or store with the short handler leaves at R_SLOW with pc at itself, for the run loop to go on:
	// how (1, 2 in a delay slot) and the block's cycles so far (`before`: the cycles from this instruction on) in
	// Mips3::resume, taken from icount at the block's end as all of a block's cycles are
	auto run_op = [&](uint32_t a, uint32_t op, const std::string &taken, int before, int how) {
		const Op d = decode(op);
		char b[512];
		if (has_fast(d) && !slow.count(a))
			std::snprintf(b, sizeof(b), "\tc.pc = 0x%08Xu; if (const int r = fast::%s(c, 0x%08Xu, 0x%08Xu)) { if (r == R_SLOW) { c.pc = 0x%08Xu; c.resume = %du | uint32_t(n - %d) << 2; return; } %s }\n",
			              a + 4, handler_name(d), op, a, a, how, before, taken.c_str());
		else
			std::snprintf(b, sizeof(b), "\tc.pc = 0x%08Xu; if (%s(c, 0x%08Xu, 0x%08Xu) == R_EXC) { %s }\n", a + 4, handler_name(d), op, a, taken.c_str());
		return std::string(b);
	};
	auto exit_with = [](int r) {
		char b[64];
		if (r) std::snprintf(b, sizeof(b), "c.icount -= n - %d; return;", r);
		else std::snprintf(b, sizeof(b), "c.icount -= n; return;");
		return std::string(b);
	};
	// a block's end with the addresses it can go on at (0, 1 or 2 of this chunk's beginnings): the next block begun here
	auto chain_to = [&](std::initializer_list<uint32_t> targets) {
		std::string go;
		for (uint32_t t : targets)
		{
			if (t < base || ((t - base) & 3)) continue;
			const size_t i = (t - base) >> 2;
			if (i >= len || entry[i] != 1 || end[i] < 0) continue;
			char b[192];
			std::snprintf(b, sizeof(b), "\t\tif (c.pc == 0x%08Xu && kChain[%zu]) { c.slice_break = 0; c.blocks_run++; n = %d; goto L%zu; }\n",
			              t, words_at + i, cyc[i] + rem[i], i);
			go += b;
		}
		if (go.empty()) return std::string("\tc.icount -= n; return;\n");
		return "\tc.icount -= n;\n\tif (block_chain(c))\n\t{\n" + go + "\t}\n\treturn;\n";
	};
	bool reachable = false;
	for (size_t k = 0; k < len; k++)
	{
		const uint32_t a = base + 4 * uint32_t(k);
		if (entry[k] == 1 && end[k] >= 0)
		{
			std::snprintf(line, sizeof(line), "L%zu:\n", k);
			o += line;
			reachable = true;
		}
		if (!reachable || end[k] < 0) { reachable = false; continue; }
		const uint32_t op = w[k];
		const Flow f = flow_of(op);
		const char *h = handler_name(decode(op));
		std::snprintf(line, sizeof(line), "\t// %08X: %08X  %s\n", a, op, disasm(a, op).c_str());
		o += line;
		if (ends_here(f))
		{
			std::snprintf(line, sizeof(line), "\tc.pc = 0x%08Xu; %s(c, 0x%08Xu, 0x%08Xu); %s\n", a + 4, h, op, a, exit_with(0).c_str());
			o += line;
			reachable = false;
			continue;
		}
		if (!branchy(f))
		{
			o += run_op(a, op, exit_with(rem[k]), cyc[k] + rem[k], 1);
			continue;
		}
		// a branch or jump, and its delay slot: the block's end
		const uint32_t dop = w[k + 1];
		// where the block can go on: a branch's target and the instruction after its delay slot, a jump's target
		const uint32_t fall = a + 8, target = f == Flow::jump ? (((a + 4) & 0xf0000000u) | (M_LIMM << 2)) : a + 4 + (uint32_t(int32_t(int16_t(op))) << 2);
		if (f == Flow::branch_likely)
		{
			// (not taken: the delay slot is left out, the block ends here with the cycles so far)
			std::snprintf(line, sizeof(line), "\tc.pc = 0x%08Xu;\n\t{\n\t\tconst int r = %s(c, 0x%08Xu, 0x%08Xu);\n\t\tif (r == R_EXC) { %s }\n"
			                                  "\t\tif (r == R_NULLIFY)\n\t\t{\n\t\t\tc.pc = 0x%08Xu; n -= %d;\n",
			              a + 4, h, op, a, exit_with(rem[k]).c_str(), a + 8, rem[k]);
			o += line;
			o += chain_to({ fall });
			std::snprintf(line, sizeof(line), "\t\t}\n\t}\n");
		}
		else
			std::snprintf(line, sizeof(line), "\tc.pc = 0x%08Xu; if (%s(c, 0x%08Xu, 0x%08Xu) == R_EXC) { %s }\n", a + 4, h, op, a, exit_with(rem[k]).c_str());
		o += line;
		std::snprintf(line, sizeof(line), "\t// %08X: %08X  %s  (delay slot)\n", a + 4, dop, disasm(a + 4, dop).c_str());
		o += line;
		o += run_op(a + 4, dop, exit_with(0), cyc[k + 1], 2);
		o += "\tif (c.nextpc != ~0u) { c.pc = c.nextpc; c.nextpc = ~0u; }\n";
		if (f == Flow::jump) o += chain_to({ target });
		else if (f == Flow::jump_reg) o += chain_to({});
		else o += chain_to({ target, fall });
		reachable = false;
	}
	o += "}\n";
	for (size_t k = 0; k < len; k++)
		if (entry[k] && end[k] >= 0)
		{
			if (entry[k] == 1)
				std::snprintf(line, sizeof(line), "\t{0x%08Xu, %d, kWords + %zu, &%s, kChain + %zu},\n", base + 4 * uint32_t(k), end[k] - int(k) + 1, words_at + k, fname, words_at + k);
			else
				std::snprintf(line, sizeof(line), "\t{0x%08Xu, %d, kWords + %zu, nullptr, nullptr},\n", base + 4 * uint32_t(k), end[k] - int(k) + 1, words_at + k);
			table += line;
		}
}

} // namespace

bool Mips3Recompiler::write(const char *path, const char *name, int parts)
{
	Impl &I = *m;
	if (const char *snap = std::getenv("RECOMP_SNAP"); snap && I.held.empty() && !I.snapshot(snap, true)) std::fprintf(stderr, "recompiler: no snapshot written to %s\n", snap);
	I.lean = std::getenv("RECOMP_LEAN") && std::atoi(std::getenv("RECOMP_LEAN")) > 0;
	I.lean_chain = I.lean && (std::atoi(std::getenv("RECOMP_LEAN")) & LEAN_CHAIN);
	I.find_code();
	std::vector<Impl::Chunk> chunks = I.chunks_of_memory();
	if (const char *profile = std::getenv("RECOMP_PROFILE"); profile && I.lean_chain) I.group_by_calls(chunks, profile);
	// the blocks the run saw whose words memory no longer holds there: blocks of their own
	std::unordered_map<uint32_t, size_t> chunk_entry;   // a beginning in memory -> its chunk
	for (size_t i = 0; i < chunks.size(); i++)
		for (size_t k = 0; k < chunks[i].words.size(); k++)
			if (chunks[i].entry[k] == 1 || chunks[i].entry[k] == 2) chunk_entry[chunks[i].addr(k)] = i;
	const size_t in_memory = chunks.size();
	size_t older = 0, ran_missing = 0;
	{
		std::vector<std::pair<uint32_t, const std::vector<uint32_t> *>> extra;
		for (const auto &e : I.seen)
		{
			const bool here = chunk_entry.count(e.first) && I.block_words(e.first, I.scratch);
			if (!here && I.is_code(e.first)) ran_missing++;   // (should not be: every word of the code is a beginning)
			for (const std::vector<uint32_t> &v : e.second)
			{
				if (here && v == I.scratch) continue;
				extra.emplace_back(e.first, &v);
			}
		}
		std::sort(extra.begin(), extra.end(), [](const auto &a, const auto &b) { return a.first != b.first ? a.first < b.first : *a.second < *b.second; });
		for (const auto &e : extra)
		{
			Impl::Chunk c;
			c.base = e.first;
			c.words = *e.second;
			c.entry.assign(c.words.size(), 0);
			c.entry[0] = 1;
			chunks.push_back(std::move(c));
			older++;
		}
	}
	if (chunks.empty() || parts < 1) return false;
	parts = int(std::min(size_t(parts), chunks.size()));

	// the files: about the same number of words each
	size_t total = 0, beginnings = 0;
	for (const Impl::Chunk &c : chunks) { total += c.words.size(); for (uint8_t e : c.entry) beginnings += e; }
	std::vector<size_t> bound(size_t(parts) + 1, chunks.size());
	{
		size_t sum = 0, next = 1;
		bound[0] = 0;
		for (size_t i = 0; i < chunks.size(); i++)
		{
			sum += chunks[i].words.size();
			while (next < size_t(parts) && sum * size_t(parts) >= total * next) bound[next++] = i + 1;
		}
	}
	const std::string layout = mips3_recomp_layout_text() + (I.lean ? lean_layout_text() : "");
	LeanJob job;
	if (I.lean)
	{
		job.features = uint32_t(std::atoi(std::getenv("RECOMP_LEAN")));
		job.slow = &I.slow; job.strong = &I.strong; job.hooks = I.cpu.hook_addresses(); job.idle_hooks = I.cpu.idle_hooks();
		std::sort(job.idle_hooks.begin(), job.idle_hooks.end());
		std::sort(job.hooks.begin(), job.hooks.end());
		job.ram_size = I.spaces[0].size;
		// (above the last page with code no store can go into a protected page)
		for (size_t i = 0; i < in_memory; i++)
		{
			const Impl::Chunk &c = chunks[i];
			for (const LeanPiece &p : c.pieces.empty() ? std::vector<LeanPiece>{ { c.base, uint32_t(c.words.size()) } } : c.pieces)
			{
				const uint32_t end = (p.pc & 0x1fffffffu) + 4 * p.words;
				if (end <= job.ram_size) job.code_top = std::max(job.code_top, (end + 0xfffu) & ~0xfffu);
			}
		}
		std::fprintf(stderr, "recompiler: lean, features %u; no code in the RAM from %08X on\n", job.features, 0x80000000u + job.code_top);
	}
	const uint32_t hot = mips3_recomp_hotspots(I.cpu);
	for (int part = 0; part < parts; part++)
	{
		const size_t lo = bound[size_t(part)], hi = bound[size_t(part) + 1];
		std::string o, table, words, lean_table;
		char line[1024];
		std::snprintf(line, sizeof(line),
			"// The program of %s, recompiled from the game's program in memory by the headless tool (tools/recomp): part %d of %d,\n"
			"// %zu runs of code. Generated while the program was built; not to be edited, not to be handed out (it is the game's code).\n"
			"//\n"
			"// The handlers of the MIPS core are built into the blocks with the instruction words as constants. The blocks work on\n"
			"// the program's Mips3 object: the places of its members are checked below.\n"
			"#include <cstddef>\n"
			"#include \"cpu/mips3/%s.h\"\n"
			"#include \"cpu/mips3/mips3_recomp_registry.h\"\n",
			name, part + 1, parts, hi - lo, I.lean ? "mips3_lean" : "mips3_ops");
		o += line;
		if (part == 0) o += "#include \"cpu/mips3/mips3_rc_bridge.h\"   // (the core's calls back into the program: once in a module)\n";
		o += "\nusing namespace mips;\nextern const Mips3RcHost *mips3_rc_host;\n" + layout + "\nnamespace {\n\n";
		{
			// (the blocks' chain flags, one per word as kWords)
			size_t part_words = 0;
			for (size_t i = lo; i < hi; i++) part_words += chunks[i].words.size();
			std::snprintf(line, sizeof(line), "uint8_t kChain[%zu];\n\n", part_words);
			o += line;
		}
		size_t at = 0;
		for (size_t i = lo; i < hi; i++)
		{
			const Impl::Chunk &c = chunks[i];
			char fname[48];
			std::snprintf(fname, sizeof(fname), "c%08X_%zu", c.base, i);
			if (I.lean) lean_emit(job, o, table, lean_table, at, i - lo, I.cpu.hotspots(), c.pieces.empty() ? std::vector<LeanPiece>{ { c.base, uint32_t(c.words.size()) } } : c.pieces, c.words, c.entry, fname, i < in_memory && (c.base & 0x1fffffffu) < job.ram_size);
			else emit_chunk(o, table, at, I.cpu, c.base, c.words, c.entry, fname, I.slow);
			words += "\t";
			for (uint32_t x : c.words) { std::snprintf(line, sizeof(line), "0x%08Xu,", x); words += line; }
			words += "\n";
			at += c.words.size();
		}
		o += "\nconst uint32_t kWords[] = {\n" + words + "};\nconst Mips3RecompBlock kBlocks[] = {\n" + table;
		o += "};\n";
		if (I.lean) o += "const Mips3RecompChunk kChunks[] = {\n" + lean_table + "};\n";
		char lean_set[128] = "nullptr, 0, 0";
		if (I.lean) std::snprintf(lean_set, sizeof(lean_set), "kChunks, sizeof(kChunks) / sizeof(kChunks[0]), 0x%Xu", job.ram_size);
		std::snprintf(line, sizeof(line), "Mips3RecompSet kSet = {\"%s\", kBlocks, sizeof(kBlocks) / sizeof(kBlocks[0]), nullptr, 0x%08Xu, 0x%08Xu, &mips3_rc_host, %s};\n"
		                                  "[[maybe_unused]] const int kRegistered = (mips3_recomp_register(&kSet), 0);\n}\n", name, mips3_recomp_layout(), hot, lean_set);
		o += line;
		// (the file is only written when it changes: the build compiles again what is new)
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
	std::fprintf(stderr, "recompiled %s: %zu words in %zu functions, %zu block beginnings (%zu of them code the run saw and memory no longer holds) "
	                     "into %d files %s_*.cpp\n", name, total, chunks.size(), beginnings, older, parts, path);
	if (ran_missing) std::fprintf(stderr, "recompiler: %zu addresses of code that ran are no beginning of a block in memory\n", ran_missing);
	return true;
}

} // namespace mips
