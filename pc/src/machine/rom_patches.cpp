#include "rom_patches.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

uint32_t c3x_float(double v)
{
	if (v == 0.0) return 0x80000000u;
	if (v < 0.0)
	{
		// (negative: v = (-2 + f) * 2^e with 0 <= f < 1, sign bit 23 set; |v| in (2^e, 2^(e+1)])
		int e = int(std::ceil(std::log2(-v))) - 1;
		long m = std::lround((v / std::ldexp(1.0, e) + 2.0) * double(1 << 23));
		if (m >= (1 << 23)) { e--; m = std::lround((v / std::ldexp(1.0, e) + 2.0) * double(1 << 23)); }
		if (m < 0) { e++; m = std::lround((v / std::ldexp(1.0, e) + 2.0) * double(1 << 23)); }
		return (uint32_t(e & 0xff) << 24) | 0x00800000u | uint32_t(m & 0x7FFFFF);
	}
	int e;
	double m = std::frexp(v, &e);           // v = m * 2^e, 0.5 <= |m| < 1
	e -= 1;
	double f = v / std::ldexp(1.0, e) - 1.0; // 0 <= f < 1 for positive v
	return (uint32_t(e & 0xff) << 24) | uint32_t(std::lround(f * double(1 << 23)));
}

namespace {

// position of the first occurrence of `w` in ram[0, limit)
long find_word(const std::vector<uint32_t> &ram, uint32_t w, size_t limit)
{
	for (size_t i = 0; i < std::min(limit, ram.size()); i++)
		if (ram[i] == w) return long(i);
	return -1;
}

long find_seq(const std::vector<uint32_t> &ram, const uint32_t *seq, size_t n, size_t limit)
{
	for (size_t i = 0; i + n <= std::min(limit, ram.size()); i++)
	{
		bool ok = true;
		for (size_t k = 0; k < n && ok; k++) ok = ram[i + k] == seq[k];
		if (ok) return long(i);
	}
	return -1;
}

constexpr uint32_t OP_CMPI_IMM_R2 = 0x04E20000;   // CMPI imm16,R2

// No level of detail. Both games choose an object's model in the object loop (USA: TRIVIAL_REJECTION in DIRQ.ASM):
//     CMPI  DEGRADE_DIST,R2          ; the object's distance (USA 8000, World 10000)
//     LDIGT <degraded model>,AR1     ; beyond it: the cruder model
//     ...
//     CMPI  DEGRADE_DIST_LEVEL2,R2   ; 15000
//     LDIGT <degraded model 2>,AR1   ; beyond it: the crudest
// for objects that have such models: in both games the cars. The two loads are turned into NOPs: AR1 keeps the model the
// object has when it is near. `second` = where the second comparison follows the first (USA 4 words on, World 6).
// USA decides how to transform a car by the model it got (DYNAMIC_OBJECT compares the pointers), so that is all.
void no_lod(std::vector<uint32_t> &ram, uint32_t near_dist, size_t second, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	for (size_t i = 0; i + second + 1 < scan; ++i)
		if (ram[i] == (0x04E20000u | near_dist) && (ram[i + 1] & 0xffff0000u) == 0x54C90000u &&
		    ram[i + second] == (0x04E20000u | 15000u) && (ram[i + second + 1] & 0xffff0000u) == 0x54C90000u)
		{
			ram[i + 1] = 0x0C800000u;
			ram[i + second + 1] = 0x0C800000u;
			applied += 2;
			log += "  level of detail off: the full model at any distance\n";
			return;
		}
	log += "  level of detail: the model choice was not found\n";
}

// World has two more switches by distance (2.4: 4B9 and 62C):
//  * a car beyond 10000 is transformed as a rigid model - right for the cruder model, which has no moving parts. With the
//    full model kept, that reading of it gave a striped band across the sky. "CMPI 10000,R0 / BLE <moving parts>" becomes
//    an unconditional branch: the full model is always read as what it is.
//  * the road's pieces and the scenery along it (objects with flag 1, not 800h) keep their points beyond a distance held
//    in RAM (15000 or 20000, set per track) but are drawn with a cruder list of polygons common to their class: the far
//    road is a plain dark surface that turns into the real one as it comes near. "CMPI @dist,R1 / BLTD <own polygons>"
//    becomes an unconditional branch.
void world_no_lod(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	int cars = 0, road = 0;
	for (size_t i = 0; i + 2 < scan; ++i)
	{
		if (!cars && ram[i] == 0x04E02710u && (ram[i + 1] & 0xffff0000u) == 0x6A080000u && (ram[i - 1] & 0xffff0000u) == 0x08400000u)
		{ ram[i + 1] = 0x6A000000u | (ram[i + 1] & 0xffffu); cars = 1; }
		if (!road && (ram[i] & 0xffff0000u) == 0x04A10000u && (ram[i + 1] & 0xffff0000u) == 0x6A270000u && ram[i + 2] == 0x02F1F000u)
		{ ram[i + 1] = 0x6A200000u | (ram[i + 1] & 0xffffu); road = 1; }
	}
	applied += cars + road;
	log += std::string("  level of detail off: cars read with their moving parts ") + (cars ? "yes" : "NOT FOUND") + ", road and scenery with their own polygons " + (road ? "yes" : "NOT FOUND") + "\n";
}

void draw_distance(std::vector<uint32_t> &ram, int pct, int &applied, std::string &log)
{
	pct = std::clamp(pct, 10, kMaxDrawDistance);
	if (pct == 100) return;
	const size_t scan = 0x20000;

	// level-of-detail switch distances (model degrade): CMPI 8000,R2 and CMPI 15000,R2 in the object loop
	long l1 = find_word(ram, OP_CMPI_IMM_R2 | 8000, scan), l2 = find_word(ram, OP_CMPI_IMM_R2 | 15000, scan);
	if (l1 >= 0 && l2 >= 0)
	{
		uint32_t d1 = uint32_t(std::clamp(8000 * pct / 100, 500, 32767));
		uint32_t d2 = uint32_t(std::clamp(std::max(15000 * pct / 100, int(d1) + 1), 600, 32767));
		ram[size_t(l1)] = OP_CMPI_IMM_R2 | d1;
		ram[size_t(l2)] = OP_CMPI_IMM_R2 | d2;
		applied += 2;
		log += "  level-of-detail distances " + std::to_string(d1) + " / " + std::to_string(d2) + "\n";
	}

	const double k = double(pct) / 100.0;
	const uint32_t blk[5] = {c3x_float(15000), c3x_float(5000), c3x_float(80000), c3x_float(15000), c3x_float(45000)};
	long b = find_seq(ram, blk, 5, scan);

	if (pct > 100)
	{
		// no model degrading at all from 200 % on: the instruction that loads the cruder model is turned into a NOP
		if (pct >= 200 && l1 >= 0 && l2 >= 0)
		{
			ram[size_t(l1) + 1] = 0x0C800000;
			ram[size_t(l2) + 1] = 0x0C800000;
			applied += 2;
			log += "  level-of-detail switching disabled\n";
		}

		// scenery sections are activated k times further ahead. Only the activation distance changes: the deactivation distances
		// (sections behind the camera) stay, otherwise the 20-entry section table fills up with sections nobody sees and the game
		// runs out of road ahead (it restarts). A CPU hook additionally holds new sections back while the table is nearly full.
		if (b >= 0)
		{
			ram[size_t(b) + 2] = c3x_float(80000.0 * k);
			applied++;
			log += "  scenery activation distance x" + std::to_string(pct) + "%\n";
		}
		const uint32_t act[2] = {75000u, 80000u};   // ACTIVEHI1 / ACTIVEHI of the object lists
		long a2 = find_seq(ram, act, 2, scan);
		if (a2 >= 0)
		{
			// the active object window. With the original 1100 objects more than 1.5x locked the game up (the pool ran dry); the host now
			// adds objects to the pool (MidVUnit::setup_idle_hooks), ACTIVEHI_MAX can be overridden for tests.
			double ka = k;
			if (const char *e = std::getenv("ACTIVEHI_MAX")) ka = std::min(k, std::atof(e));
			ram[size_t(a2)] = uint32_t(75000 * ka);
			ram[size_t(a2) + 1] = uint32_t(80000 * ka);
			applied++;
		}

		// The engine projects with a 1/z table of 5000 entries (z / 16, up to 80000). A longer table is built in a free stretch of the
		// ROM image and the table pointer, the table limit (CMPI/LDIGT 4999 in the projection code) and the far clip are moved.
		const uint32_t hs[3] = {c3x_float(256.0), c3x_float(200.0), 80000u};
		long h = find_seq(ram, hs, 3, 0x1000);
		if (h >= 1)
		{
			const uint32_t old_ptr = ram[size_t(h) - 1];
			const size_t entries = size_t(4999 * k) + 2;
			// the part of the ROM window above the last graphics ROM is empty (all ones) and not part of the RAM boot copy
			size_t start = 0x300000;
			for (size_t i = 0; i < entries + 80 && start; i++)
				if (start + i >= ram.size() || ram[start + i] != 0xffffffffu) start = 0;
			if (start && old_ptr >= 80 && old_ptr + 5000 < ram.size())
			{
				// 80 entries in front of the label serve negative indices (points just behind the camera)
				for (size_t i = 0; i < 80; i++) ram[start + i] = ram[old_ptr - 80 + i];
				for (size_t i = 0; i < entries; i++)
					ram[start + 80 + i] = i < 5000 ? ram[old_ptr + i] : c3x_float(512.0 / (16.0 * double(i)));
				ram[size_t(h) - 1] = 0xC00000u + uint32_t(start + 80);
				ram[size_t(h) + 2] = uint32_t(80000 * k);
				const uint32_t lim = uint32_t(4999 * k);
				int n = 0;
				for (size_t i = 0; i < 0xC8F4; i++)
					if ((ram[i] & 0xffff) == 0x1387 && (ram[i] & 0x00600000) == 0x00600000) { ram[i] = (ram[i] & 0xffff0000u) | lim; n++; }
				applied++;
				log += "  longer 1/z table (" + std::to_string(entries) + " entries), far clip " + std::to_string(uint32_t(80000 * k)) + ", " + std::to_string(n) + " table limits\n";
			}
			else
				log += "  no free ROM space for the longer 1/z table\n";
		}
	}

	// far clip: objects whose nearest point is beyond HIGH_CLIP_LEV8 (80000) are dropped. Only shortened here
	// (beyond 80000 the engine's 1/z table ends). It sits right after SCRNHXI/SCRNHYI = 256.0, 200.0.
	const uint32_t hs[3] = {c3x_float(256.0), c3x_float(200.0), 80000u};
	long h = find_seq(ram, hs, 3, 0x1000);
	if (h >= 0 && pct < 100)
	{
		ram[size_t(h) + 2] = uint32_t(std::max(4000, 80000 * pct / 100));
		applied++;
		log += "  far clip " + std::to_string(ram[size_t(h) + 2]) + "\n";
	}
}

// World has its own object/projector layout. Keep this separate from USA's
// draw_distance(): the thresholds, object pool and 1/z table pointer differ.
void world_draw_distance(std::vector<uint32_t> &ram, int pct, int &applied, std::string &log)
{
	pct = std::clamp(pct, 25, kMaxDrawDistance);
	if (pct == 100) return;
	const double k = double(pct) / 100.0;
	const size_t scan = std::min<size_t>(0x20000, ram.size());

	// World streams by road-piece index, not USA's Euclidean DACT_DIST.
	// The watcher compares the player's road index + this lookahead with the
	// active end, then promotes the newly visible objects from the idle list.
	if (pct > 100)
		for (size_t i = 0; i + 5 < scan; ++i)
			if (ram[i] == 0x0860000Bu && (ram[i + 1] & 0xffff0000u) == 0x15200000u &&
			    ram[i + 2] == 0x08600005u && (ram[i + 3] & 0xffff0000u) == 0x15200000u &&
			    ram[i + 4] == 0x08600002u && (ram[i + 5] & 0xffff0000u) == 0x15200000u)
			{
				ram[i] = 0x08600000u | uint32_t(11 * pct / 100);
				++applied;
				log += "  World road-piece lookahead " + std::to_string(11 * pct / 100) + "\n";
				break;
			}

	// Keep World's original model selection at longer distances. Forcing the
	// nearest LOD made distant objects read beyond their valid model stream.
	if (pct < 100) for (size_t i = 0; i + 7 < scan; ++i)
		if (ram[i] == 0x04E22710u && ram[i + 1] == 0x54C90B03u &&
		    ram[i + 6] == 0x04E23A98u && ram[i + 7] == 0x54C90B04u)
		{
			const uint32_t near = uint32_t(std::clamp(10000 * pct / 100, 500, 32767));
			const uint32_t far = uint32_t(std::clamp(std::max(15000 * pct / 100, int(near) + 1), 600, 32767));
			ram[i] = 0x04E20000u | near;
			ram[i + 6] = 0x04E20000u | far;
			applied++;
			log += "  World model detail thresholds " + std::to_string(near) + " / " + std::to_string(far) + "\n";
			break;
		}

	// The far clip sits in RAM word 0x40. The object projection reads it in
	// several places; find the instruction rather than assuming a ROM revision.
	uint32_t far_addr = 0;
	for (size_t i = 0; i + 3 < scan; ++i)
		if (ram[i] == 0x27030204u && (ram[i + 1] & 0xffff0000u) == 0x04A30000u &&
		    (ram[i + 2] & 0xffff0000u) == 0x6A290000u)
		{
			far_addr = ram[i + 1] & 0xffffu;
			break;
		}
	if (far_addr && far_addr < scan && ram[far_addr] == 80000u)
	{
		ram[far_addr] = uint32_t(80000 * k);
		applied++;
		log += "  World far clip " + std::to_string(ram[far_addr]) + "\n";
	}

	// World deactivates objects at the integer distance following its object
	// allocator's base pointer. The allocator signature protects other 80000s.
	if (pct > 100)
		for (size_t i = 0; i + 3 < scan; ++i)
			if ((ram[i] & 0xffff0000u) == 0x08280000u && (ram[i + 1] & 0xffff0000u) == 0x08290000u &&
			    ram[i + 2] == 0x087B044Bu && (ram[i + 3] & 0xffff0000u) == 0x64000000u)
			{
				const uint32_t addr = (ram[i + 1] & 0xffffu) + 1;
				if (addr < scan && ram[addr] == 80000u)
				{
					ram[addr] = uint32_t(80000 * k);
					applied++;
					log += "  World object activity distance " + std::to_string(ram[addr]) + "\n";
				}
				break;
			}

	// Projected coordinates use a table indexed by distance/16 and capped at
	// 4999. Beyond 100%, place an extended copy in unused graphics-ROM space.
	if (pct > 100)
		for (size_t i = 0; i + 4 < scan; ++i)
			if (ram[i] == 0x09E3FFFCu && ram[i + 1] == 0x04E31387u &&
			    ram[i + 2] == 0x54E31387u && ram[i + 3] == 0x080B0003u &&
			    (ram[i + 4] & 0xffff0000u) == 0x022B0000u)
			{
				const uint32_t ptr_addr = ram[i + 4] & 0xffffu;
				const uint32_t old = ptr_addr < scan ? ram[ptr_addr] : 0;
				const uint32_t limit = uint32_t(4999 * k);
				const size_t count = size_t(limit) + 2, need = count + 80;
				size_t start = 0, free_words = 0;
				for (size_t n = 0x20000; n < ram.size(); ++n)
				{
					free_words = ram[n] == 0xffffffffu ? free_words + 1 : 0;
					if (free_words >= need) { start = n + 1 - need; break; }
				}
				if (old < 80 || old + 5000 >= scan || !start)
				{
					log += "  World 1/z table: no safe expansion area\n";
					break;
				}
				for (size_t n = 0; n < 80; ++n) ram[start + n] = ram[old - 80 + n];
				for (size_t n = 0; n < count; ++n)
					ram[start + 80 + n] = n < 5000 ? ram[old + n] : c3x_float(512.0 / (16.0 * double(n)));
				ram[ptr_addr] = 0xC00000u + uint32_t(start + 80);
				int sites = 0;
				for (size_t n = 0; n < scan; ++n)
					if ((ram[n] & 0xffffu) == 0x1387u &&
					    ((ram[n] & 0xffff0000u) == 0x04E30000u || (ram[n] & 0xffff0000u) == 0x54E30000u ||
					     (ram[n] & 0xffff0000u) == 0x04F20000u || (ram[n] & 0xffff0000u) == 0x55720000u))
					{ ram[n] = (ram[n] & 0xffff0000u) | limit; ++sites; }
				applied++;
				log += "  World 1/z table " + std::to_string(count) + " entries, " + std::to_string(sites) + " limits\n";
				break;
			}
}

// 16-bit short float immediate of the C3x (4 bit exponent, sign, 11 bit mantissa), positive values only
uint32_t c3x_short(double v)
{
	if (v <= 0.0) return 0x8000;
	int e = int(std::floor(std::log2(v)));
	e = std::clamp(e, -7, 7);
	long m = std::lround((v / std::ldexp(1.0, e) - 1.0) * 2048.0);
	if (m >= 2048) { m = 0; e++; }
	if (m < 0) m = 0;
	return (uint32_t(e & 0xf) << 12) | uint32_t(m);
}

// widescreen: let the 3D engine keep objects and polygons that lie beyond the arcade's 512 px wide picture
void widescreen(std::vector<uint32_t> &ram, int margin, int &applied, std::string &log)
{
	if (margin <= 0) return;
	const size_t scan = 0x20000;

	// 1. object trivial rejection (DIRQ): "CMPF/ADDF SCRNHX" tests against the screen edges with the projected radius in R4.
	//    The Y test's delay slot holds a NOP; enlarging R4 there by `margin` pixels widens the X tests (and, harmlessly, the lower Y test).
	//      ADDF ($0054),R2 / BLTD x / NOP / SUBF R4,R3 / CMPF ($0054),R3
	for (size_t i = 0; i + 5 <= std::min(scan, ram.size()); i++)
		if (ram[i] == 0x01A20054 && (ram[i + 1] & 0xffff0000) == 0x6A270000 && ram[i + 2] == 0x0C800000 && ram[i + 3] == 0x17830004 && ram[i + 4] == 0x04230054)
		{
			ram[i + 2] = 0x01E40000u | c3x_short(double(margin));   // ADDF margin,R4
			applied++;
			log += "  object rejection widened by " + std::to_string(margin) + " px\n";
			break;
		}

	// 2. polygons that reach beyond +-1023 pixels were sent to the clipper (CLIP), which splits them and drops every piece that lies
	//    wholly off the arcade's 512 x 400 picture. With margins that removes geometry that should be visible, and the hardware
	//    (and our GPU) can draw large polygons directly anyway: only coordinates beyond +-16383 (16 bit DMA fields) are still clipped.
	//      CLIPCK: OR R1,R5 / LSH -10,R5 / RETSEQ / LDI 0,R5
	for (size_t i = 0; i + 3 <= std::min(scan, ram.size()); i++)
		if (ram[i] == 0x09E5FFF6 && ram[i + 1] == 0x78850000 && ram[i + 2] == 0x08650000)
		{
			ram[i] = 0x09E5FFF2;
			applied++;
			log += "  large polygons are no longer split by the clipper\n";
			break;
		}

	// 3. polygon clip (CLIP): "all X > 511" tests
	const uint32_t seq[5] = {0x086101FF, 0x274201C0, 0x27430140, 0x02820003, 0x086301FF};   // LDI 511,R1 / SUBI3 / SUBI3 / AND / LDI 511,R3
	int n = 0;
	for (size_t i = 0; i + 5 <= std::min(scan, ram.size()); i++)
	{
		bool ok = true;
		for (int k = 0; k < 5 && ok; k++) ok = ram[i + k] == seq[k];
		if (!ok) continue;
		ram[i] = 0x08610000u | uint32_t(511 + margin);
		ram[i + 4] = 0x08630000u | uint32_t(511 + margin);
		n++;
	}
	if (n) { applied += n; log += "  polygon clip right edge moved (" + std::to_string(n) + " sites)\n"; }
}

// Rubber banding (RACER.ASM GETPOWER): the opponents' engine power is 1 + correction * RELATIVITY, the correction growing with the
// distance to the player (+20..40 % when behind, -10..40 % when ahead). RELATIVITY is a per-racer factor in the race table
// (1.0 for most racers, 0.35 / 0.30 for two of them); scaling the ten factors scales the whole effect and keeps the racers' ratios.
void rubberband(std::vector<uint32_t> &ram, int pct, int &applied, std::string &log)
{
	if (pct == 100) return;
	pct = std::clamp(pct, 0, 300);
	const double accel[3] = {0.90, 0.87, 0.84};
	for (size_t i = 0; i + 14 < 0x20000; i++)
		if (ram[i] == c3x_float(accel[0]) && ram[i + 6] == c3x_float(accel[1]) && ram[i + 12] == c3x_float(accel[2]) && ram[i + 1] == 0)
		{
			static const double rel[10] = {1.0, 1.0, 1.0, 1.0, 1.0, 0.35, 1.0, 0.30, 1.0, 1.0};
			for (int k = 0; k < 10; k++)
			{
				double v = rel[k] * double(pct) / 100.0;
				ram[i + 1 + size_t(k) * 6] = v == 0.0 ? 0x80000000u : c3x_float(v);
			}
			applied++;
			log += "  opponent rubber banding " + std::to_string(pct) + "%\n";
			return;
		}
}

// Frame governor (CUSA.ASM MAINLOOP): a new game frame starts only when at least FRAMRATE vblanks have passed. Races and the
// head-to-head logo set it to 2 (INTRO.ASM INIT_GAMELEG), i.e. at most 28.5 frames per second. Everything that moves is scaled by
// NFRAMES (vblanks since the last frame), so with 1 the game simply takes smaller steps more often, provided the CPU finishes a
// frame within one vblank (the host raises the CPU clock for that).
void smooth_frames(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = 0x20000;
	// MWAIT0: LDI (INFRAMES),R0 / CMPI (FRAMRATE),R0 / BLT MWAIT0
	long best = -1;
	for (size_t i = 0; i + 3 < scan && best < 0; i++)
		if ((ram[i] & 0xffff0000u) == 0x08200000u && (ram[i + 1] & 0xffff0000u) == 0x04A00000u && ram[i + 2] == 0x6A07FFFDu)
			best = long(ram[i + 1] & 0xffff);
	if (best < 0) { log += "  frame governor not found\n"; return; }
	// FRAMRATE is "minimum vblanks - 1": the wait for it comes before the page swap request, which itself waits for the next vblank.
	// 0 (the attract mode's value) allows a frame per vblank. Every "LDI 1/2,R0 / STI R0,(FRAMRATE)" becomes 0.
	int n = 0;
	for (size_t i = 0; i + 1 < scan; i++)
		if ((ram[i] == 0x08600001u || ram[i] == 0x08600002u) && ram[i + 1] == (0x15200000u | uint32_t(best))) { ram[i] = 0x08600000u; n++; }
	applied += n;
	log += "  frame governor -> 0 (" + std::to_string(n) + " sites)\n";
}

// Bug fix in the original program: a routine that unlinks an object from a list (link at +20h)
//   PUSH AR1 / LDI (list),R0 / SUBI 20h,R0 / loop: LDI R0,AR1 / LDI *+AR1(20h),R0 / RETSEQ / CMPI R0,AR4 / BNE loop / ... / POP AR1 / RETSU
// returns with RETSEQ when the object is not in the list, leaving AR1 on the stack: the return goes to AR1's value (a data
// address) and the CPU runs into data. Rare in the original; with the long draw distance it happens (crash or watchdog reset).
// The RETSEQ becomes "BEQ to the POP AR1 / RETSU" at the routine's end.
void fix_unlink_return(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = 0x20000;
	for (size_t i = 0; i + 24 < scan; i++)
	{
		if (!(ram[i] == 0x0F290000u && (ram[i + 1] & 0xffff0000u) == 0x08200000u && ram[i + 2] == 0x18600020u && ram[i + 3] == 0x08090000u &&
		      ram[i + 4] == 0x08400120u && ram[i + 5] == 0x78850000u && ram[i + 6] == 0x048C0000u && ram[i + 7] == 0x6A06FFFBu))
			continue;
		for (size_t e = i + 8; e < i + 24; e++)
			if (ram[e] == 0x0E290000u && ram[e + 1] == 0x78800000u)
			{
				ram[i + 5] = 0x6A050000u | uint32_t(e - (i + 6));   // BEQ e (displacement from the next instruction)
				applied++;
				log += "  list unlink: RETSEQ with AR1 still pushed fixed\n";
				return;
			}
	}
}

// DEBRIS_SORT (ROADBLCK.ASM) looks for the road piece nearest to every debris object (knocked-over barrels, barriers) and links the
// object behind it in the object list. The search starts with MAXDIST = 9999999999.0 as "nearest so far", but compares squared
// distances, so it only finds road pieces within 100000 units. The original never has anything active further away than 80000. With
// a longer draw distance debris stays active while its road section is already deleted: nothing is found, the pointer of the last
// search (a road piece that has been freed) is used, and linking behind a free object corrupts the free list and the object lists
// (the game hangs in a list scan and the watchdog resets it). MAXDIST becomes 1e30.
void fix_debris_maxdist(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const uint32_t maxdist = c3x_float(9999999999.0);
	int n = 0;
	for (size_t i = 0; i < 0x20000; i++)
		if (ram[i] == maxdist) { ram[i] = c3x_float(1e30); n++; }
	if (n == 1) { applied++; log += "  debris sort: search distance limit raised\n"; }
	else if (n > 1) log += "  debris sort: MAXDIST matched " + std::to_string(n) + " words\n";
}

// The frame governor FRAMRATE (a game picture at most every FRAMRATE + 1 vblanks) is set to 2 by INIT_GAMELEG and to 1, the
// race's value, by ALL_JOINUP (INTRO.ASM), which every start of a race runs through after INIT_GAMELEG: a single race, the
// first leg of "Cruise the USA", a new challenger. The one exception is the next leg of the tour, started from the map screen
// (BONUS.ASM): "CLRI R0 / STI R0,@DID_TIMED_OUT / CALL INIT_GAMELEG / DIE". It never reaches ALL_JOINUP, so the second and
// all later legs run at a picture every 3 vblanks (19.3 instead of 28.9 per second): an oversight in the game, on the machine
// as well. The two instructions before the call are redundant (INIT_GAMELEG clears DID_TIMED_OUT itself), which leaves room:
// the four words become "CALL INIT_GAMELEG / LDI 1,R0 / STI R0,@FRAMRATE / DIE".
void cruise_leg_rate(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	for (size_t i = 0; i + 4 < 0x20000; i++)
	{
		if (!(ram[i] == 0x18000000u && (ram[i + 1] & 0xffff0000u) == 0x15200000u && (ram[i + 2] & 0xff000000u) == 0x62000000u && (ram[i + 3] & 0xff000000u) == 0x60000000u))
			continue;
		const size_t leg = ram[i + 2] & 0xffffffu;   // INIT_GAMELEG: CLRI R0, a few STI R0,@..., LDI 2,R0 / STI R0,@FRAMRATE
		if (leg + 12 >= 0x20000 || ram[leg] != 0x18000000u) continue;
		bool clears = false;
		size_t k = leg + 1;
		for (; k < leg + 10 && (ram[k] & 0xffff0000u) == 0x15200000u; k++) clears |= ram[k] == ram[i + 1];
		if (!clears || ram[k] != 0x08600002u || (ram[k + 1] & 0xffff0000u) != 0x15200000u) continue;
		ram[i] = ram[i + 2];            // CALL INIT_GAMELEG
		ram[i + 1] = 0x08600001u;       // LDI 1,R0
		ram[i + 2] = ram[k + 1];        // STI R0,@FRAMRATE
		applied++;
		log += "  cruise the USA: the race's frame rate in every leg\n";
		return;
	}
}

} // namespace

// The attract mode's music (4.5: 5994..59A1; ATTRDRNE.ASM, INIT_ATTR_LEG). With the operator's setting on the game plays it
// only at the first of the four demo drives it goes through ("LDI @ATTRWAVE,R0 / BNE NO_MUSIC"). Without the branch: at
// every one. The setting's own test after it stays.
void usa_attract_sound(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	for (size_t i = 0; i + 13 < scan; ++i)
		if ((ram[i] & 0xffff0000u) == 0x08200000u && ram[i + 1] == 0x6A06000Cu && ram[i + 3] == 0x1A600004u &&
		    ram[i + 8] == 0x086A001Eu && ram[i + 12] == 0x086A003Fu)
		{
			ram[i + 1] = 0x0C800000u;   // NOP
			applied++;
			log += "  attract sound: at every demo drive\n";
			return;
		}
	log += "  attract sound: the test for the first demo drive not found\n";
}

int apply_rom_patches(std::vector<uint32_t> &ram, const RomPatchOptions &opt, std::string &log)
{
	int applied = 0;
	fix_unlink_return(ram, applied, log);
	fix_debris_maxdist(ram, applied, log);
	if (opt.no_lod) no_lod(ram, 8000, 4, applied, log);   // (before draw_distance, which moves the two distances)
	draw_distance(ram, opt.draw_distance_pct, applied, log);
	rubberband(ram, opt.rubberband_pct, applied, log);
	widescreen(ram, opt.wide_margin, applied, log);
	if (opt.smooth_frames) smooth_frames(ram, applied, log);
	if (opt.cruise_leg_rate) cruise_leg_rate(ram, applied, log);
	if (opt.attract_sound_always) usa_attract_sound(ram, applied, log);
	return applied;
}

// Cruis'n World, attract mode: the routine that prints the start / credits line creates ONE text object (AR0), then calls the
// helper that sets the palette of TWO (*+AR0(C) and *+AR1(C)). AR1 is whatever the last routine left in it. Mostly that is
// harmless; when it is the script pointer of the tyre-flame animation (a pointer into the program), the word 12 after it is
// the first instruction of that animation, and the next car that starts burning rubber - minutes later - runs into the
// damaged code, writes over the interrupt vectors and the board hangs (on the cabinet: watchdog reset). World 2.4:
//     756B  LDI 1,RC / CALL text / CALL font / 756E CALL palette2 / 756F RETSU
// becomes "LDI AR0,AR1 / BU palette2" (the helper's own RETSU returns to the caller): both writes go to the one object.
void world_attract_text_palette(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	for (size_t i = 0; i + 6 < scan; ++i)
	{
		if (ram[i] != 0x05E20058u || ram[i + 1] != 0x05E3017Cu || ram[i + 2] != 0x087B0001u ||
		    (ram[i + 3] & 0xff000000u) != 0x62000000u || (ram[i + 4] & 0xff000000u) != 0x62000000u ||
		    (ram[i + 5] & 0xff000000u) != 0x62000000u || ram[i + 6] != 0x78800000u) continue;
		const size_t helper = ram[i + 5] & 0xffffffu;
		// the helper: LDI $B,R0 / CALL / STI R0,*+AR0(C) / STI R0,*+AR1(C) / RETSU
		if (helper + 4 >= scan || ram[helper] != 0x0860000Bu || ram[helper + 2] != 0x1540000Cu ||
		    ram[helper + 3] != 0x1540010Cu || ram[helper + 4] != 0x78800000u) continue;
		const int32_t disp = int32_t(helper) - int32_t(i + 7);   // relative to the instruction after the branch
		if (disp < -0x8000 || disp > 0x7fff) continue;
		ram[i + 5] = 0x08090008u;                          // LDI AR0,AR1
		ram[i + 6] = 0x6A000000u | (uint32_t(disp) & 0xffffu);   // BU helper
		applied++;
		log += "  World attract text: palette of the one text object only\n";
		return;
	}
}

// Cruis'n World guards its program with a checksum. A process compares the sum of the code (computed at start) with a word in
// the ROM; when they differ it does not report anything: every 35 frames it writes a random value to a random word of the
// 7,000 words of game state (World 2.4: B447 LDI (sum),R0 / LDI (ptr),AR0 / LDI *AR0,R1 / CMPI R0,R1 / BEQ exit / ... /
// XOR $385F,R0 / STI R0,*AR0). Any patch of the code sets it off: the car's road friction becomes 1.0 and the car stands
// (Hawaii, piece 193, at 400 % draw distance), polygons turn to garbage, the game hangs minutes later. The comparison is made
// unconditional ("BU exit"), so the process ends at once whatever the sum is.
void world_code_checksum(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	for (size_t i = 0; i + 6 < scan; ++i)
		if ((ram[i] & 0xffff0000u) == 0x08200000u && (ram[i + 1] & 0xffff0000u) == 0x08280000u && ram[i + 2] == 0x0841C000u &&
		    ram[i + 3] == 0x04810000u && (ram[i + 4] & 0xffff0000u) == 0x6A050000u && ram[i + 5] == 0x086A00C1u)
		{
			ram[i + 4] = 0x6A000000u | (ram[i + 4] & 0xffffu);   // BEQ -> BU
			applied++;
			log += "  World code checksum: the memory scrambler is off\n";
			return;
		}
	log += "  World code checksum: guard not found\n";
}

// The drive out of the garage (World 2.4: 689D..68B3, USA's MOVELOOP): the car drives, one game picture per pass, until it
// is within 700 units of its starting place on the road; then the garage is taken away and the race view begins. A counter
// beside it takes the garage away after 52 passes whatever the car has reached ("ADDI 1,AR6 / CMPI 34h,AR6 / CALLEQ"). The
// car moves by the clock, the counter counts pictures: on the board the garage's pictures take three vblanks (the drawing
// hardware is busy with 2,000 large polygons and the main loop waits for it), 52 of them are 156 vblanks, and the car
// arrives after about 130, so the counter never ends the scene. Here a picture is drawn in no time and takes two vblanks:
// the 52 passes are over after 104 vblanks, the garage goes while the car is still 2,000 units from the road, and for 24
// vblanks there is no ground under the camera (every track; MAME shows the same). The counter gets the same time in
// pictures of two vblanks: 78.
void world_garage_timeout(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	for (size_t i = 0; i + 2 < scan; ++i)
		if (ram[i] == 0x026E0001u && ram[i + 1] == 0x04EE0034u && (ram[i + 2] & 0xffff0000u) == 0x72050000u)
		{
			ram[i + 1] = 0x04EE004Eu;   // CMPI 78,AR6
			applied++;
			log += "  World garage: the car reaches the road before the garage is removed\n";
			return;
		}
	log += "  World garage: counter not found\n";
}

// The attract mode's sound (World 2.5: 7D89..7D94, the start of a demo drive). With the operator's setting on the game still
// draws lots: "LDINE 32h,AR2 / LDIEQ 19h,AR2 / CALL chance / LDI 21h,AR2 / CALLLO sound", 50 or 25 in a thousand - a drive in
// twenty at best, a quarter of an hour of silence (MAME is as silent). Both chances become 1000: every drive. With the setting
// off the game does not come here.
void world_attract_sound(std::vector<uint32_t> &ram, int &applied, std::string &log)
{
	const size_t scan = std::min<size_t>(0x20000, ram.size());
	for (size_t i = 0; i + 4 < scan; ++i)
		if (ram[i] == 0x536A0032u && ram[i + 1] == 0x52EA0019u && (ram[i + 2] & 0xff000000u) == 0x62000000u &&
		    ram[i + 3] == 0x086A0021u && (ram[i + 4] & 0xffff0000u) == 0x72010000u)
		{
			ram[i] = 0x536A03E8u;
			ram[i + 1] = 0x52EA03E8u;
			applied++;
			log += "  World attract sound: at every demo drive\n";
			return;
		}
	log += "  World attract sound: the chance not found\n";
}

// Off Road Challenge (found in revision 1.63; a revision without these instructions is left as it is).
//
// Widescreen. The game does not cut its polygons at the picture's edges (the drawing hardware does), so they reach into
// the margins by themselves. What it does at the edges is to leave out what lies beside the picture:
//   * a model, a piece of ground: by the sphere around it, against x = 0 and the picture's width (two routines, 1.63:
//     1C48 and 2582). The margin is added to the sphere's radius there by a hook (MidVUnit::setup_offroad_hooks);
//   * a corner of a polygon: the routine that projects the corners notes for each whether it lies more than 16 pixels
//     outside the picture (1.63: 1ED7 and 1F17: CMPI -16,R2 / LDILT 1,R1 / CMPI 528,R2 / LDIGT 1,R1), and the polygon
//     routines go by these notes. The two limits are moved outwards by the margin here;
//   * a polygon of something that reaches over an edge: left out when all four corners are left of x = 0 (by their
//     signs: a hook, see there) or right of the last column, which the program keeps as a number beside the picture's
//     size (1.63: 11230 256.0, 512.0, 400.0, 512, 400, 511, 399). The 511 gets the margin here; the clipper for
//     polygons of more than 2,048 pixels uses the same number.
// Draw distance. What is drawn is decided in three places, and all three are numbers in the program's data:
//   * the track's pieces and the scenery are objects that are switched on and off by how far they are from the camera
//     (1.63: 19E0 off, 19FD on): on when nearer than 2,377,764, off beyond 2,579,236 (11209 and 11207, with the limits for
//     what lies behind the camera beside them). Doubling the two alone shows a mountain at the horizon of El Paso that
//     the original leaves out (692 -> 941 polygons in one picture).
//     These two are SQUARES: the routine at E036 leaves in an object's word 0xA the square of its distance in units of
//     32 (x, y and z times 1/32 from 11238, squared and added), with the sign of its depth. 2,377,764 is 1542 squared -
//     on at 49,344 units, a little beyond the far limit below - and 2,579,236 is 1606 squared: off at 51,392. So they
//     go with the SQUARE of the setting. Until 28 November 2026 they were multiplied by the setting itself: at 600 % the
//     scenery came on at 2.45 times the original distance while the far limit was at 6 times - whole pieces of track
//     appeared at once in the middle of the picture (the user: "die kommen einfach reingeschossen", and after a fade by
//     time was laid over it: "das sind Objekte, die komplett da sein sollten und zu den 600 % gehoeren");
//   * an object is left out beyond the far limit 47,296 (11221), a corner beyond 63,680 (11223);
//   * the projection reads 1/z from a table of 63,680 entries in ROM (pointer 111A7, last index 111A8) and takes the last
//     entry for anything farther. The ROM has no room for a longer one, so MidVUnit maps one on a page of its own
//     (kOffroadZTable) and the pointer and the last index are set to it here.
// All of them are scaled by the setting; below 100 % only the limits are (the table is long enough).
uint32_t offroad_z_entries(int draw_distance_pct)
{
	return draw_distance_pct > 100 ? uint32_t(double(kOffroadZEntries) * draw_distance_pct / 100.0) : kOffroadZEntries;
}

void offroad_z_table(const std::vector<uint32_t> &rom, int draw_distance_pct, std::vector<uint32_t> &table)
{
	table.clear();
	uint32_t ptr = 0;
	for (size_t i = 0; i + 1 < 0x20000 && i + 1 < rom.size() && !ptr; i++)
		if (rom[i + 1] == kOffroadZEntries - 1 && rom[i] >= 0xC00000u + kOffroadZBefore && rom[i] < 0xC00000u + rom.size() - kOffroadZEntries) ptr = rom[i];
	if (!ptr || draw_distance_pct <= 100) return;
	const uint32_t entries = offroad_z_entries(draw_distance_pct);
	table.assign(((kOffroadZBefore + entries + 0xfffu) & ~0xfffu), 0u);
	const size_t base = size_t(ptr - 0xC00000u) - kOffroadZBefore;
	for (uint32_t i = 0; i < kOffroadZBefore + kOffroadZEntries; i++) table[i] = rom[base + i];
	for (uint32_t z = kOffroadZEntries; z < entries; z++) table[kOffroadZBefore + z] = c3x_float(504.0 / (double(z) + 1.0));
}

// The depth of the projected points. An object's points are projected into a list of x, y and a third word, by one of
// several loops (1.63: 1DA0, 1DE0, 1E20, 1E40, 1E80, 1EC0, 1F00, chosen by where the object is). All work out a point's
// depth - FIX R2,IR0, the index into the 1/z table - but only those that clip or test the point store it as the third
// word (STI IR0,*+AR3(1)); the three for an object that is wholly in view (1E20, 1E40, 1E80) leave the word as it is,
// with whatever an earlier object put there. Read for the renderer's perspective, such a list gave polygons with one
// corner at 600 and the next at 35,000. Here those loops are made to store it too:
//      RPTB end                     RPTB end                 (one word earlier: a NOP of the padding before it)
//      LDI  AR7,AR5                 LDI  AR7,AR5
//      eleven MPYF3 / ADDF3 ...     ...
//      FIX  R2,IR0                  FIX  R2,IR0
//      (the next instruction)       STI  IR0,*+AR3(1)        (where FIX was)
// and the branches that enter the loop go to the RPTB's new place. One instruction more per point; nothing else in the
// program reads the word (the loops that store it are the ones whose polygons are clipped with it).
static int offroad_depth_points(std::vector<uint32_t> &ram, std::string &log)
{
	const size_t n = std::min<size_t>(0x20000, ram.size());
	int done = 0;
	for (size_t i = 0x100; i + 16 < n; i++)
	{
		if ((ram[i] >> 24) != 0x64 || ram[i + 1] != 0x080D000Fu || ram[i + 13] != 0x05110002u || ram[i + 14] == 0x15510301u) continue;
		if (ram[i - 1] != 0x0C800000u) continue;                           // (no room before it)
		if ((ram[i + 9] >> 24) != 0xC0) continue;                          // STF R2,*AR3++(1) || STF R3,*+AR3(1): the point's place
		for (size_t k = 0; k < 14; k++) ram[i - 1 + k] = ram[i + k];       // RPTB .. FIX, one word earlier
		ram[i + 13] = 0x15510301u;                                         // STI IR0,*+AR3(1)
		// what branches to the loop's old first word: relative branches around it (delayed ones count from three words on)
		for (size_t a = i > 0x100 ? i - 0x100 : 0; a < i + 0x100 && a < n; a++)
		{
			if (a + 1 >= i - 1 && a <= i + 13) continue;
			const uint32_t w = ram[a];
			if ((w & 0xFFC00000u) != 0x6A000000u) continue;                // Bcond / BcondD with a displacement
			const bool delayed = (w & 0x00200000u) != 0;
			const size_t target = a + (delayed ? 3 : 1) + size_t(int32_t(int16_t(w)));
			if (target == i) ram[a] = (w & 0xFFFF0000u) | uint16_t(int16_t(w) - 1);
		}
		done++;
		i += 14;
	}
	if (done) log += "  the depth of projected points stored in " + std::to_string(done) + " more loops\n";
	return done;
}

// Off Road Challenge's rubber band (1.63: the routine at B742, called once a frame from B785). All opponents share one
// throttle factor (RAM 1D0B0) that their throttle routine (B58C..B61B) multiplies into the drive value of each truck
// (truck + 9; the trucks are records of 0xBC words from 1C0E1, the player first). In a race it is
//     factor = (factor + low + span * t) / 2,   t = (player - last - 3200) / (first - last + 6400)
// with the positions along the track (truck + 15h) of the player, the first and the last truck: 0 with the player at
// the back of the field, 1 at its front, below 0 without a bound when the player falls behind it. low and span come from
// the difficulty d (RAM 1C0B8, 0.4 in a first race), set by B3BB: low = 0.75 + 0.2 d^2, span = 0.27 - 0.17 d^2 - the
// opponents get 78 % of their throttle behind a player who is last and 102 % ahead of one who leads.
// The setting scales span and keeps the factor of a player in the middle of the field (t = 0.5): with k = (1 - pct) / 2
//     low' = low + k * span = (0.75 + 0.27 k) + (0.2 - 0.17 k) d^2,   span' = pct * span.
// The four numbers become immediates of B3BB's instructions (floats of 16 bits: eleven bits of mantissa); 0.2, -0.17 and
// 0.27 are data there (1D100..1D102, filled in when the program starts and not part of the code's image).
static int offroad_rubberband(std::vector<uint32_t> &ram, int pct, std::string &log)
{
	if (pct == 100) return 0;
	const double p = double(std::clamp(pct, 0, 300)) / 100.0, k = (1.0 - p) / 2.0;
	auto imm = [](double v) -> uint32_t {    // a number as the 16-bit float of an instruction
		if (v == 0.0) return 0x8000u;
		int e = 0;
		if (v > 0.0)
		{
			while (v / std::ldexp(1.0, e) >= 2.0) e++;
			while (v / std::ldexp(1.0, e) < 1.0) e--;
			uint32_t f = uint32_t(std::lround((v / std::ldexp(1.0, e) - 1.0) * 2048.0));
			if (f == 2048) { f = 0; e++; }
			return e < -7 ? 0x8000u : (uint32_t(e & 0xf) << 12) | f;
		}
		while (v / std::ldexp(1.0, e) < -2.0) e++;
		while (v / std::ldexp(1.0, e) >= -1.0) e--;
		return e < -7 ? 0x8000u : (uint32_t(e & 0xf) << 12) | 0x800u | (uint32_t(std::lround((v / std::ldexp(1.0, e) + 2.0) * 2048.0)) & 0x7ffu);
	};
	static const uint32_t code[9] = {0x0722C0B8u, 0x0A020002u, 0x0720D100u, 0x24810200u, 0x01E1F400u, 0x1421D0B1u, 0x0A22D101u, 0x01A2D102u, 0x1422D0B2u};
	const long c = find_seq(ram, code, 9, std::min<size_t>(0x20000, ram.size()));
	if (c < 0) { log += "  Off Road rubber band: not found\n"; return 0; }
	ram[size_t(c) + 2] = 0x07600000u | imm(0.2 - 0.17 * k);     // LDF (D100),R0   -> LDF number,R0
	ram[size_t(c) + 4] = 0x01E10000u | imm(0.75 + 0.27 * k);    // ADDF 0.75,R1
	ram[size_t(c) + 6] = 0x0A620000u | imm(-0.17 * p);          // MPYF (D101),R2  -> MPYF number,R2
	ram[size_t(c) + 7] = 0x01E20000u | imm(0.27 * p);           // ADDF (D102),R2  -> ADDF number,R2
	log += "  Off Road opponent rubber banding " + std::to_string(pct) + "%\n";
	return 1;
}

int apply_offroad_rom_patches(std::vector<uint32_t> &ram, const RomPatchOptions &opt, std::string &log)
{
	int applied = 0;
	if (opt.depth_points) applied += offroad_depth_points(ram, log);
	applied += offroad_rubberband(ram, opt.rubberband_pct, log);
	// Level of detail. An object with detail levels (flag 0x20 of its word 5) is drawn from a cruder model when it is far
	// ahead along the track: the object loop (1.63: 1C61..1C96) takes its position less the player's and steps to the next
	// model record at each of two thresholds - 7168 and 9216 for most objects, 11264 and 13312 for those with flag 0x80,
	// 4096 and 9216 for those with flag 0x2000 (six words of data, 1122A..1122F). no_lod: no object ever gets there
	// (the full model at any distance); a longer draw distance moves them out with it, as in the Cruis'n games.
	if (opt.no_lod || opt.draw_distance_pct > 100)
	{
		const size_t n = std::min<size_t>(0x20000, ram.size());
		static const uint32_t lod[6] = {0x1C00, 0x2400, 0x2C00, 0x3400, 0x1000, 0x2400};
		for (size_t i = 0; i + 6 <= n; i++)
		{
			if (!std::equal(lod, lod + 6, ram.begin() + i)) continue;
			for (int k = 0; k < 6; k++)
				ram[i + k] = opt.no_lod ? 0x3FFFFFFFu : uint32_t(double(lod[k]) * double(opt.draw_distance_pct) / 100.0);
			applied++;
			log += opt.no_lod ? "  detail levels off: the full model at any distance\n" : "  detail levels " + std::to_string(opt.draw_distance_pct) + " % as far away\n";
			break;
		}
	}
	// What lies behind the camera. Beside the two distances stand the limits for an object whose depth is negative:
	// on while the square of its distance (in units of 32, less its radius in units of 1 - the game mixes the two) is
	// above -4,096, off below -16,384: 2,048 and 4,096 units behind. A mountain beside the track has a radius of
	// 20,000 and more; once its middle was a little behind the camera it was switched off, and in the margin of a
	// wide picture - where one looks 42 degrees to the side - a mountain 180 pixels wide was gone from one picture to
	// the next (28 November 2026). With a wide picture or a longer draw distance these two become 50,000 and 60,000
	// units: what is switched on is still left out by the sphere tests when nothing of it is in front of the camera.
	constexpr uint32_t kOffBehind = uint32_t(-(1875 * 1875)), kOnBehind = uint32_t(-(1563 * 1563));
	if (opt.draw_distance_pct > 100 || opt.wide_margin > 0)
	{
		const size_t n = std::min<size_t>(0x20000, ram.size());
		for (size_t i = 0; i + 4 <= n; i++)
			if (ram[i] == 2579236u && ram[i + 1] == 0xFFFFC000u && ram[i + 2] == 2377764u && ram[i + 3] == 0xFFFFF000u)
			{
				ram[i + 1] = kOffBehind; ram[i + 3] = kOnBehind;
				applied++; log += "  objects behind the camera stay switched on up to 50,000 units\n";
				break;
			}
	}
	if (opt.draw_distance_pct != 100)
	{
		const double k = double(opt.draw_distance_pct) / 100.0;
		const size_t n = std::min<size_t>(0x20000, ram.size());
		// On / off by distance: off beyond, off behind, on within, on behind - squares of the distance in units of 32
		// (see above). The game switches on by the distance and leaves out by the depth (the far limit): at the picture's
		// sides the depth is less than the distance, in the margins of a wide picture by a quarter, and what stands there
		// came on well inside the far limit. With a longer draw distance the distance is therefore at least the far
		// limit's at the picture's corner (the focal length is 504 pixels, the picture 512 x 400 and the margins).
		const double side = 256.0 + double(std::max(0, opt.wide_margin));
		const double corner = k > 1.0 ? std::max(1.0, 47296.0 * 1.03 * std::sqrt(1.0 + (side * side + 200.0 * 200.0) / (504.0 * 504.0)) / 49344.0) : 1.0;
		const double on = 1542.0 * k * corner, off = 1606.0 * k * corner;
		for (size_t i = 0; i + 4 <= n; i++)
			if (ram[i] == 2579236u && ram[i + 2] == 2377764u && (ram[i + 1] == 0xFFFFC000u || ram[i + 1] == kOffBehind) && (ram[i + 3] == 0xFFFFF000u || ram[i + 3] == kOnBehind))
			{
				ram[i] = uint32_t(std::min(off * off, 2147000000.0)); ram[i + 2] = uint32_t(std::min(on * on, 2000000000.0));
				applied++; log += "  objects are switched on " + std::to_string(opt.draw_distance_pct) + " % as far away\n";
				break;
			}
		for (size_t i = 0; i + 3 <= n; i++)   // far limits: 47296.0, -4096.0, 63680.0
			if (ram[i] == 0x0F38C000u && ram[i + 1] == 0x0B800000u && ram[i + 2] == 0x0F78C000u)
			{
				ram[i] = c3x_float(47296.0 * k); ram[i + 2] = c3x_float(63680.0 * k);
				applied++; log += "  far limits scaled\n";
				break;
			}
		if (opt.draw_distance_pct > 100)
			for (size_t i = 0; i + 2 <= n; i++)   // the 1/z table: its pointer and its last index
				if (ram[i + 1] == kOffroadZEntries - 1 && ram[i] >= 0xC00000u + kOffroadZBefore && ram[i] < 0xC00000u + ram.size() - kOffroadZEntries)
				{
					ram[i] = kOffroadZTable + kOffroadZBefore;
					ram[i + 1] = offroad_z_entries(opt.draw_distance_pct) - 1;
					applied++; log += "  1/z table of " + std::to_string(offroad_z_entries(opt.draw_distance_pct)) + " entries\n";
					break;
				}
	}
	if (opt.wide_margin > 0)
	{
		int n = 0;
		for (size_t i = 0; i + 4 <= std::min<size_t>(0x20000, ram.size()); i++)
			if (ram[i] == 0x04E2FFF0u && ram[i + 1] == 0x53E10001u && ram[i + 2] == 0x04E20210u && ram[i + 3] == 0x54E10001u)
			{
				ram[i] = 0x04E20000u | (uint32_t(-(16 + opt.wide_margin)) & 0xffffu);
				ram[i + 2] = 0x04E20000u | uint32_t(528 + opt.wide_margin);
				n++;
			}
		if (n) { applied += n; log += "  polygon corners: the picture's edges moved out by " + std::to_string(opt.wide_margin) + " px (" + std::to_string(n) + " sites)\n"; }
		for (size_t i = 0; i + 7 <= std::min<size_t>(0x20000, ram.size()); i++)
			if (ram[i] == 0x08000000u && ram[i + 1] == 0x09000000u && ram[i + 2] == 0x08480000u && ram[i + 3] == 0x200u && ram[i + 4] == 0x190u &&
			    ram[i + 5] == 0x1FFu && ram[i + 6] == 0x18Fu)
			{
				ram[i + 5] = uint32_t(511 + opt.wide_margin);
				applied++;
				log += "  polygons: the last column is " + std::to_string(511 + opt.wide_margin) + "\n";
				break;
			}
	}
	return applied;
}

// The power-up's screen of the CPU board (MEMTEST.ASM, TEST_CHIPS): it goes through a list of chips, seven words each - the
// test, the box's corners, the name, RAM or ROM. The colour, video and fast RAM come first and are tested before the list
// itself is walked; from the first ROM on (TESTING_CHIPS) it adds up every ROM and tests the texture RAM, some 400 frames.
// A RAM chip whose test is -1 ends the walk: the first ROM's entry is made one. Only data changes, the program's code stays.
// (The program ROMs' boxes, U10 to U13, are red with this port in any case: their sums are those of the ROMs as they come,
// and the patches of this file are in them.)
int skip_chip_tests(std::vector<uint32_t> &rom, std::string &log)
{
	auto entry = [&](size_t i) {   // (the corners in the picture, RAM or ROM)
		return rom[i + 1] < rom[i + 3] && rom[i + 3] < 560 && rom[i + 2] < rom[i + 4] && rom[i + 4] < 450 && rom[i + 6] < 2;
	};
	constexpr size_t kFirst = 10, kEntries = 34;   // (six RAMs, the four fast RAMs, then the list proper: 24 entries, USA 28)
	for (size_t i = 0; i + kEntries * 7 <= std::min<size_t>(0x20000, rom.size()); i++)
	{
		if (rom[i + 1] != 130 || rom[i + 2] != 250 || rom[i + 3] != 190 || rom[i + 4] != 266) continue;   // U85, the first
		bool all = true;
		for (size_t k = 0; k < kEntries && all; k++) all = entry(i + k * 7) && rom[i + k * 7] >= 0xC00000u && rom[i + k * 7] < 0xD00000u;
		const size_t first = i + kFirst * 7;
		if (!all || rom[first + 6] != 1 || rom[first - 1] != 1 || rom[i + 5 * 7 + 6] != 0) continue;
		rom[first] = 0xffffffffu;
		rom[first + 6] = 0;
		log += "  power-up: the ROMs' and the texture RAM's tests left out\n";
		return 1;
	}
	log += "  power-up: the list of chip tests not found\n";
	return 0;
}

int apply_world_rom_patches(std::vector<uint32_t> &ram, const RomPatchOptions &opt, std::string &log)
{
	int distance_applied = 0;
	world_code_checksum(ram, distance_applied, log);   // (needed by every other patch)
	world_attract_text_palette(ram, distance_applied, log);   // (a fault of the game itself, always corrected)
	if (opt.world_garage_timeout) world_garage_timeout(ram, distance_applied, log);
	if (opt.attract_sound_always) world_attract_sound(ram, distance_applied, log);
	if (opt.no_lod) { no_lod(ram, 10000, 6, distance_applied, log); world_no_lod(ram, distance_applied, log); }
	world_draw_distance(ram, opt.draw_distance_pct, distance_applied, log);
	// (the polygon clipper is USA's, word for word: its two changes apply; the object rejection is done by a hook, see
	// MidVUnit::setup_world_feedback_hooks)
	widescreen(ram, opt.wide_margin, distance_applied, log);
	if (opt.rubberband_pct == 100) return distance_applied;
	const int pct = std::clamp(opt.rubberband_pct, 0, 300);
	// World racer entries are four words wide, versus six in USA (acceleration, relativity, two ids). The first three
	// acceleration values and the two exceptional relativity values match all seven revisions.
	// Checked against the code (2.4): the racer's init copies the entry's second word to its +26h (4EBD), and the power
	// routine at 5185..51B9 is USA's GETPOWER word for word, "MPYF *+AR7(26h),R3 / ADDF 1.0,R3" included. The table is read
	// from the ROM (C10F48) when a race's racers are made, so a change applies from the next race. The nine opponents of a
	// race use the entries 0..8. Measured in a race: 0 % gives a power factor of exactly 1.0 after the start (the start's
	// random "blast" of 1.20 to 1.25 is not part of the rubber band, as in USA), 100 % 0.6 to 1.4, 150 % 0.4 to 1.47.
	for (size_t i = 0; i + 40 < std::min<size_t>(0x20000, ram.size()); i++)
	{
		if (ram[i] != c3x_float(0.90) || ram[i + 4] != c3x_float(0.87) ||
		    ram[i + 8] != c3x_float(0.84) || ram[i + 1] != c3x_float(1.0) ||
		    ram[i + 21] != c3x_float(0.35) || ram[i + 29] != c3x_float(0.30)) continue;
		static const double rel[10] = {1, 1, 1, 1, 1, 0.35, 1, 0.30, 1, 1};
		for (int k = 0; k < 10; k++)
		{
			const double value = rel[k] * double(pct) / 100.0;
			ram[i + 1 + size_t(k) * 4] = c3x_float(value);
		}
		{ char at[32]; std::snprintf(at, sizeof at, " (table at %zX)", i); log += "  World opponent rubber banding " + std::to_string(pct) + "%" + at + "\n"; }
		return distance_applied + 1;
	}
	log += "  World opponent rubber banding table not found\n";
	return distance_applied;
}
