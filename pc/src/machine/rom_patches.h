// Optional modifications of the game program (applied to the RAM copy made at boot; the ROM image stays untouched).
// Every patch is located by the instruction/constant pattern it modifies, so a patch that does not match this ROM
// version is skipped instead of corrupting it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The longest draw distance the patches are made for, in percent of the original. The Cruis'n games project with a 1/z
// table whose last index is a 16-bit number in the instructions that test it (4999 times the factor: 32,493 at 650 %,
// 32,767 is the most); Off Road Challenge has no such bound and takes the same limit. The setting goes to 600 %, and the
// fade at the draw distance uses what is left above it (main_win.cpp).
constexpr int kMaxDrawDistance = 650, kMaxDrawDistanceSetting = 600;
// The distance the game is made to draw with the setting `pct` when things fade in at its end ("distance fade"): 12 %
// beyond it, up to the patches' limit. The game programs set it, and the recompiler makes its modules for it too.
constexpr int faded_draw_distance(int pct) { return pct > 100 ? (pct * 112 / 100 < kMaxDrawDistance ? pct * 112 / 100 : kMaxDrawDistance) : pct; }

struct RomPatchOptions
{
	int draw_distance_pct = 100;   // 100 = original; <100 culls far objects, >100 pushes level-of-detail switches and traffic further out
	bool world_garage_timeout = true;   // Cruis'n World: the garage stays until the car has reached the road (rom_patches.cpp)
	bool attract_sound_always = false;   // Cruis'n USA and World, attract mode sound on: at every demo drive, not only at some (rom_patches.cpp)
	bool no_lod = false;           // the full model at any distance: the cruder models of far objects are never chosen (rom_patches.cpp)
	int rubberband_pct = 100;      // strength of the opponents' catch-up boost relative to the original (0 = none)
	int wide_margin = 0;           // extra arcade pixels of 3D view on each side of the 512 px wide image (widescreen)
	// EXPERIMENTAL, not offered in the launcher: frame governor off (a game frame per vblank). Breaks the game's timing: ~290
	// SLEEP calls and other counters run per game frame, not per vblank (race start countdown twice as fast). See PERFORMANCE.md.
	bool smooth_frames = false;
	// "Cruise the USA": every leg after the first runs with the frame governor at 2 (a picture every 3 vblanks, 19 per second,
	// instead of every 2) in the original, because the code that starts the next leg from the map screen does not set it back
	// to the race's value. true = it does. See rom_patches.cpp.
	bool cruise_leg_rate = true;
	// Off Road Challenge: every projection loop notes a point's depth beside its x and y (three of its loops do not;
	// the renderer's perspective and fade need it: MidVUnit::quad_z, rom_patches.cpp)
	bool depth_points = true;
	// The power-up's long chip tests (the ROMs' checksums, the texture RAM) left out: skip_chip_tests, rom_patches.cpp
	bool skip_chip_tests = false;
};

// all three games: ends the list of chips the power-up tests before its ROMs; the number of patches applied (0: no such list)
int skip_chip_tests(std::vector<uint32_t> &rom, std::string &log);

// patches `ram` (the first words of the program, as copied to RAM at boot); returns the number of patches applied
int apply_rom_patches(std::vector<uint32_t> &ram, const RomPatchOptions &opt, std::string &log);
int apply_world_rom_patches(std::vector<uint32_t> &ram, const RomPatchOptions &opt, std::string &log);
int apply_offroad_rom_patches(std::vector<uint32_t> &ram, const RomPatchOptions &opt, std::string &log);
// Off Road Challenge's 1/z table for a longer draw distance (MidVUnit maps it at kOffroadZTable): the words before index 0
// and the original entries from the ROM, then 504 / (z + 1), the original's own formula, up to `entries`.
constexpr uint32_t kOffroadZTable = 0x500000, kOffroadZBefore = 4096, kOffroadZEntries = 63680;
uint32_t offroad_z_entries(int draw_distance_pct);
void offroad_z_table(const std::vector<uint32_t> &rom, int draw_distance_pct, std::vector<uint32_t> &table);

// C3x short-float helpers (exposed for tests)
uint32_t c3x_float(double v);
