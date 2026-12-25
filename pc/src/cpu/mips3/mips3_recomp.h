// The static recompilation of the MIPS core (mips3.h) for the Seattle board's game, California Speed. As for the other
// games (tools/recomp/README.md): the headless tool runs the machine from the ROMs until the game's program is in memory,
// the code is found there (Mips3Recompiler) and written as C++ files, Zig compiles them into modules/<version>.dll, and the
// game program registers the module's blocks into its CPU (mips3_recomp_attach) and runs static and strict: an address
// the module has nothing for stops the machine (Mips3::strict, stopped_reason). The interpreter runs only what the module
// names for it (mips3_recomp.cpp's head: a block begun where the code has no way in, the rest of a block after an access
// that is not plain memory).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mips3_recomp_registry.h"

namespace mips {

class Mips3;

// The layout of this program's Mips3 object as the blocks use it (a module made for another build is not used), and a
// number made of a CPU's hotspots, whose cycles the blocks hold as constants.
std::string mips3_recomp_layout_text();
uint32_t mips3_recomp_layout();
uint32_t mips3_recomp_hotspots(const Mips3 &cpu);
// the program's side of Mips3RcHost
const Mips3RcHost *mips3_recomp_host();

// The game program's side. Registers the blocks of the loaded module's sets of this version (recomp_load_module has
// loaded the DLL) into the CPU and returns how many; 0 and the reason in `log` when there is none, or the module was made
// for another build or other hotspots. The caller then sets cpu.strict (the static program).
size_t mips3_recomp_attach(Mips3 &cpu, const std::string &version, std::string &log);

// The recompiler's side (the headless tool). It follows what the interpreter runs (Mips3::on_block_start: every block's
// address and words, also code that is later overwritten, such as the boot ROM's loader in RAM), and when asked finds the
// code in memory and writes it as C++: <path>_<k>.cpp, `parts` files.
class Mips3Recompiler
{
public:
	explicit Mips3Recompiler(Mips3 &cpu);
	~Mips3Recompiler();
	// where code may be: virtual address ranges (kseg0 RAM, the boot ROM in kseg1, ...); read through the CPU's mapping
	void add_space(uint32_t va, uint32_t size);
	// from now on every block the interpreter starts is noted (the machine must run without recompiled blocks)
	void collect();
	// what an earlier run found, from the file RECOMP_SNAP named when it was written (development): no run is needed then
	bool load(const char *path);
	// finds the code in memory and writes it (the environment's RECOMP_LEAN=<features>: with the lean generator,
	// mips3_recomp_lean.h); false when nothing was written. The report goes to stderr.
	bool write(const char *path, const char *name, int parts);

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

} // namespace mips
