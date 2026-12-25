// The recompiled program of the MIPS core (mips3.h; tools/recomp, mips3_recomp.cpp): C++ made from the game's program in
// memory when the package is built, compiled into a module (a DLL) and registered when the game starts. A block is used
// where the interpreter would run a block from the same address with the same words (Mips3::find_block).
//
// A module is compiled by another compiler (Zig, the MinGW ABI) than the program (MSVC). Its blocks build the handlers of
// mips3_ops.h in and work on the program's own Mips3 object, whose plain members both lay out the same way (the generated
// files check their places when they are compiled). What the handlers call outside themselves - exceptions, COP0, the TLB,
// the memory that is not plain RAM - goes back into the program through the table below, which the program hands over
// when it registers the module's blocks (mips3_recomp_attach).
#pragma once

#include <cstddef>
#include <cstdint>

namespace mips { class Mips3; }

// the interface between the program and a module's MIPS blocks; changed when either side changes
#define MIPS3_RC_ABI 4u

// The Mips3 member functions the handlers call that are not inline: the program's, called for a block of a module.
struct Mips3RcHost
{
	void (*generate_exception)(mips::Mips3 &, int exception, uint32_t ipc);
	void (*generate_tlb_exception)(mips::Mips3 &, int exception, uint32_t address, uint32_t ipc);
	void (*address_error)(mips::Mips3 &, int exception, uint32_t address, uint32_t ipc);
	uint64_t (*get_cop0_reg)(mips::Mips3 &, int idx);
	bool (*set_cop0_reg)(mips::Mips3 &, int idx, uint64_t val, uint32_t ipc);
	uint32_t (*get_cop1_creg)(mips::Mips3 &, int idx);
	void (*set_cop1_creg)(mips::Mips3 &, int idx, uint32_t val);
	void (*tlbr)(mips::Mips3 &);
	void (*tlbwi)(mips::Mips3 &);
	void (*tlbwr)(mips::Mips3 &);
	void (*tlbp)(mips::Mips3 &);
	void (*update_sr)(mips::Mips3 &);
	uint32_t (*read32_slow)(mips::Mips3 &, uint32_t pa, uint32_t mask);
	void (*write32_slow)(mips::Mips3 &, uint32_t pa, uint32_t data, uint32_t mask);
};

// A block: its first instruction's (virtual) address, its words up to the end of the block (its branch's delay slot, or
// an ERET / SYSCALL / BREAK), the function that runs it (none: a beginning inside a block, left to the interpreter) and
// its chain flag (laid out as Mips3::Block, which it is registered as).
struct Mips3RecompBlock { uint32_t pc; uint32_t words; const uint32_t *code; void (*fn)(mips::Mips3 &); uint8_t *chain; };
// A chunk of the lean generator (Mips3::LeanChunk, which it is registered as): its words, its flag's place (its blocks'
// `chain`: only a name here) and the hooks the generator knew in it. A function made of several pieces of the
// program has an entry for each, one after the other (parts, at the first).
struct Mips3RecompChunk { uint32_t pc; uint32_t words; const uint32_t *code; uint8_t *chain; uint32_t top; const uint32_t *hooks; uint32_t nhooks; uint32_t parts; };
// layout: the layout of the program's Mips3 object the set was made for (mips3_recomp_layout); hotspots: a number made of
// the machine's hotspots (Mips3::add_hotspot), whose cycles the blocks hold as constants; host: where the set's blocks
// find the program's table (set when the set is attached)
struct Mips3RecompSet
{
	const char *name;
	const Mips3RecompBlock *blocks;
	size_t count;
	Mips3RecompSet *next;
	uint32_t layout;
	uint32_t hotspots;
	const Mips3RcHost **host;
	const Mips3RecompChunk *chunks;   // (lean sets only, else none)
	size_t nchunks;
	uint32_t ram_size;
};
// the sets the program knows: registered by a module when it is loaded (recomp_module.cpp; in a module, its own list)
void mips3_recomp_register(Mips3RecompSet *set);
const Mips3RecompSet *mips3_recomp_sets();
