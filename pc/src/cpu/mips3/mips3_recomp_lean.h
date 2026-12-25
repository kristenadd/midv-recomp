// The lean generator of the MIPS recompiler (mips3_recomp_lean.cpp): the same blocks, the same results, C++ that comes out
// much smaller on a 32-bit processor. An option (the environment's RECOMP_LEAN when the module is made); the generator of
// mips3_recomp.cpp stays what the packages use.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mips3.h"

namespace mips {

// what the generator does besides keeping the registers in variables (each can be left out, to measure what it brings)
enum : uint32_t {
	LEAN_ON = 1,        // registers in the function's variables, the FPU's mode and COP1 tested once at the way in, pc only where it is seen
	LEAN_NARROW = 2,    // values known to be sign-extended in 32 bits
	LEAN_RAM = 4,       // plain RAM by one comparison instead of the page table
	LEAN_GROUP = 8,     // one comparison for several accesses from one base register
	LEAN_CHAIN = 16,    // chunks along the program's routines; calls and returns inside a chunk stay in it
	LEAN_STACK = 32,    // the stack pointer looked at once at the way in; the RAM test in fewer instructions
	LEAN_ALL = 63
};

// a stretch of the program; a function is made of one or, with a profile, several (their words one after the other)
struct LeanPiece { uint32_t pc, words; };
struct LeanJob
{
	uint32_t features = 0;
	const std::unordered_set<uint32_t> *slow = nullptr;     // instructions the run saw going to a device
	const std::unordered_set<uint32_t> *strong = nullptr;   // ways in that are certain
	std::vector<uint32_t> hooks, idle_hooks;                // sorted (idle_hooks: Mips3::add_pc_hook)
	uint32_t ram_size = 0, code_top = 0;                    // the RAM at 80000000; the end of the last page with code of the program as it is in memory
};

// where the chunk that begins at word `from` of a run of code ends
size_t lean_cut(const std::vector<uint32_t> &words, size_t run, size_t from);
// the members the lean blocks use besides the others', as checks for a generated file
std::string lean_layout_text();
// (entry: per word 1 a way in, 2 one left to the interpreter, 3 one from inside the function only - a copy of a routine that
// has its own function elsewhere; trusted: a chunk of the program in memory, not of the boot ROM or of code that was overwritten: LeanChunk::top)
void lean_emit(const LeanJob &job, std::string &o, std::string &table, std::string &chunks, size_t words_at, size_t chunk,
               const std::unordered_map<uint32_t, Mips3::Hotspot> &hot, const std::vector<LeanPiece> &pieces, const std::vector<uint32_t> &w,
               const std::vector<uint8_t> &entry, const char *fname, bool trusted);

} // namespace mips
