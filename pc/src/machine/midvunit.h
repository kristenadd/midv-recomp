// Midway V-Unit (Cruis'n USA) machine: TMS320C31 + video DMA + inputs.
// Hardware behaviour follows MAME's midvunit driver (BSD-3-Clause,
// copyright-holders: Aaron Giles); this is a standalone re-implementation.
#pragma once
#include <array>
#include <map>
#include <unordered_map>
#include "rom_patches.h"
#include "../video/texrepl.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <string>
#include <vector>

#include "../audio/dcs.h"
#include "dcs_worker.h"
#include "vunit_comm.h"
#include "../video/video_backend.h"
#include "../cpu/tms320c3x/tms320c3x.h"

// Everything the host feeds into the machine. Bits are active-low like the real boards.
struct MachineInputs
{
	uint16_t in0  = 0xffff;   // coins/start/test/service/volume/gear (active low)
	uint16_t in1  = 0x007f;   // radio + 3 view buttons (active low), motion bits (active high)
	uint16_t dsw  = 0xf9bf;   // dip switches (link master, motion off)
	uint8_t  wheel = 0x80;    // ADC ch1, 0x10..0xf0, 0x80 = centre
	uint8_t  accel = 0x00;    // ADC ch2
	uint8_t  brake = 0x00;    // ADC ch3
	int      gear  = 0;       // 0 = neutral/none, 1..4  (H-pattern emulation on IN0)
};

// IN0 bit assignments
namespace in0bit {
constexpr uint16_t COIN1 = 0x0001, COIN2 = 0x0002, START = 0x0004, TILT = 0x0008, TEST = 0x0010,
                   SERVICE = 0x0040, COIN3 = 0x0080, VOLDN = 0x0100, VOLUP = 0x0200,
                   GEAR4 = 0x0400, GEAR3 = 0x0800, GEAR2 = 0x1000, GEAR1 = 0x2000, COIN4 = 0x4000;
}
namespace in1bit {
constexpr uint16_t RADIO = 0x0002, VIEW1 = 0x0010, VIEW2 = 0x0020, VIEW3 = 0x0040;
}

// One textured/flat quad as submitted by the game through the DMA queue.
struct VQuad
{
	uint16_t dma[16];      // raw queue words
	uint8_t  page;         // destination video page (0/1)
};

// A map for the pictures in between (vunit_interp.cpp): what std::unordered_map offers there, without a node per
// entry - the entries lie in one vector, an index table finds them, and both keep their memory from picture to picture
// (9,000 polygons a picture, several maps of them: with std::unordered_map the matching took 4.9 ms a picture).
template <class K, class V> struct IpMap
{
	using Item = std::pair<K, V>;
	using iterator = typename std::vector<Item>::iterator;
	std::vector<Item> items;
	std::vector<uint32_t> slot;   // index + 1 into items, 0: free
	size_t mask = 0;
	static size_t hash(uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 29; return size_t(k); }
	iterator begin() { return items.begin(); }
	iterator end() { return items.end(); }
	size_t size() const { return items.size(); }
	bool empty() const { return items.empty(); }
	void clear() { items.clear(); std::fill(slot.begin(), slot.end(), 0u); }
	void place(size_t i) { size_t at = hash(uint64_t(items[i].first)) & mask; while (slot[at]) at = (at + 1) & mask; slot[at] = uint32_t(i + 1); }
	void reserve(size_t n)
	{
		items.reserve(n);
		size_t cap = 64;
		while (cap < n * 2) cap <<= 1;
		if (cap <= slot.size()) return;
		slot.assign(cap, 0u); mask = cap - 1;
		for (size_t i = 0; i < items.size(); i++) place(i);
	}
	iterator find(K k)
	{
		if (slot.empty()) return items.end();
		size_t at = hash(uint64_t(k)) & mask;
		while (const uint32_t v = slot[at]) { if (items[v - 1].first == k) return items.begin() + ptrdiff_t(v - 1); at = (at + 1) & mask; }
		return items.end();
	}
	size_t count(K k) { return find(k) != items.end() ? 1 : 0; }
	std::pair<iterator, bool> emplace(K k, const V &v)
	{
		const iterator it = find(k);
		if (it != items.end()) return {it, false};
		if ((items.size() + 1) * 2 > slot.size()) reserve(std::max<size_t>(64, items.size() * 2 + 2));
		items.emplace_back(k, v);
		place(items.size() - 1);
		return {items.end() - 1, true};
	}
	V &operator[](K k) { return emplace(k, V{}).first->second; }
	void swap(IpMap &o) { items.swap(o.items); slot.swap(o.slot); std::swap(mask, o.mask); }
};
struct IpWay { float dx, dy, za, zb; };   // the way a corner came and its depth before and now (0: not known)

class RasterWorker;

class MidVUnit
{
public:
	MidVUnit();
	~MidVUnit();

	bool load_roms(const std::string &zip_path, const std::string &version, std::string &err);
	bool is_world() const { return m_world; }
	// Off Road Challenge (1997): the board of Cruis'n World (the security PIC, the control register, 12 MB of image ROMs)
	// without its protection device at 0x9d0000. m_world stays false: that is the game Cruis'n World and what was found in it.
	bool is_offroad() const { return m_offroad; }
	bool native_routines = true;           // the hand-written routines in place of the program's (c3x_native.ipp); set before reset()
	int native_routines_found = 0;         // ...how many of them the program has
	bool native_schedule_ready() const { return m_sync_ready; }   // the game's waits were found (reset): steady_cadence 3 can be used
	void reset();
	// diagnostics for the headless tool
	tms320c3x_device &cpu_debug() { return *m_cpu; }
	void ram_poke(uint32_t a, uint32_t v) { if (a < m_ram0.size()) m_ram0[a] = v; else if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) m_ram1[a - 0x400000] = v; }
	uint32_t ram_peek(uint32_t a) const { return (a >= 0x809000 && a < 0x80A000) ? m_iram_page[a - 0x809000] : a < m_ram0.size() ? m_ram0[a] : (a >= 0x400000 && a - 0x400000 < m_ram1.size()) ? m_ram1[a - 0x400000] : 0xDEADBEEFu; }
	bool in_attract() const
	{
		if (m_offroad) return offroad_attract();
		if (!m_world) return (m_ram0[0xC8F5] & 0xf) == 2;
		const uint32_t flags_addr = m_rom_version == "world-2.5" ? 0xEBDDu :
		                            m_rom_version == "world-2.4" ? 0xEBE3u :
		                            m_rom_version == "world-2.3" ? 0xEBE1u :
		                            m_rom_version == "world-2.0" ? 0xEBBDu :
		                            m_rom_version == "world-1.9" ? 0xEBBAu :
		                            m_rom_version == "world-1.7" ? 0xEB9Eu :
		                            m_rom_version == "world-1.3" ? 0xEE0Au : 0;
		// The World selection menus have flags 0x20/0x42/0x4a and still drive
		// the arcade wheel motor. Only the idle attract states 0/0x40 are muted.
		return flags_addr && (m_ram0[flags_addr] == 0 || m_ram0[flags_addr] == 0x40);
	}
	// The 3D world fills the picture: a race, its finish (bonus), the attract mode's demo race, or the garage of the car
	// selection (a 3D room: the car on the outer lift reaches past the 4:3 picture). Everything else is a menu or a 2D screen
	// made for the arcade's 4:3 picture (boot, race and transmission selection, initials, continue, high scores, logos).
	// At the end of a race the road map unfolds over the picture; once it is open the game loads other palettes (the trophy
	// girls') and sometimes another backdrop behind it, which shows in the margins. From then on: 4:3 with black bars.
	bool world_shown() const
	{
		if (m_offroad) return offroad_shown();
		if (m_world)
		{
			// Cruis'n World: mode (the word before the flags) 2 attract, 3 selection screens and garage, 4 race, 5 and 7 results
			// and tour map. Mode 4 begins before there is a race to see: the drive out of the garage (a room only as wide as the
			// 4:3 picture) and, in the tour, the logo of the next track on black; both end when the countdown starts (flag 8).
			// So the picture is wide in mode 4 with the countdown or the race flag (4) set, and in the attract mode's demo
			// races (mode 2, flag 2); everything else is the arcade's 4:3 picture between black bars. (Read from the flags
			// alone: a state looked up once per frame was a frame late and let the wide picture flash when the car is chosen.)
			// The finish (mode 5, flag 2) stays wide as in Cruis'n USA: the race scene goes on behind the clock, the trophy
			// girl and the tour map while it unfolds. Once the map is open the game draws the map alone, no scene behind it
			// (the flags do not change there): from then on 4:3. The sign is the scene's backdrop, drawn first in every
			// picture of the scene (m_bd_frame).
			const uint32_t fa = world_flags_addr();
			if (!fa) return false;
			const uint32_t mode = m_ram0[fa - 1], flags = m_ram0[fa];
			return (mode == 4 && (flags & 0xcu)) || (mode == 5 && (flags & 0x2u) && m_frame_count - m_bd_frame <= 4) || (mode == 2 && (flags & 0x2u));
		}
		const uint32_t m = m_ram0[0xC8F5]; return (m & 0xf) == 4 || ((m & 0xf) == 5 && !m_map_full) || ((m & 0xf) == 2 && (m & 0x200)) || m_garage;
	}
	// World's game flags word (the mode word is the one before it), by ROM revision
	uint32_t world_flags_addr() const
	{
		return m_rom_version == "world-2.5" ? 0xEBDDu : m_rom_version == "world-2.4" ? 0xEBE3u : m_rom_version == "world-2.3" ? 0xEBE1u :
		       m_rom_version == "world-2.0" ? 0xEBBDu : m_rom_version == "world-1.9" ? 0xEBBAu : m_rom_version == "world-1.7" ? 0xEB9Eu :
		       m_rom_version == "world-1.3" ? 0xEE0Au : 0u;
	}
	uint32_t m_activehi_addr = 0;          // ACTIVEHI1 / ACTIVEHI in RAM (the object lists' active window), see run_frame
	bool m_map_full = false;               // the road map of the bonus screen is fully unfolded
	bool m_garage = false;                 // the car selection is on screen (updated once per frame)   // _MODE == MATTR: the attract mode (nobody is playing)
	uint64_t palette_queue_overflows = 0;  // times the palette transfer queue was full and was flushed by the host
	uint32_t rom_word(uint32_t i) const { return i < m_rom.size() ? m_rom[i] : 0; }
	uint64_t watchdog_resets = 0;          // times the game's watchdog fired (the main loop hung)
	bool debug_routines = false;           // print the track's section routines as they are called (headless)
	// Cruis'n World: single wrong texels in the sky pictures (they are in the ROM: dark blue dots in the clouds, Hawaii) are
	// replaced by a neighbour when a sky is first drawn. See MidVUnit::sky_cleanup.
	bool clean_sky = false;
	// The parts of a car hide each other by their depth, not by the fixed order the game sends them in (which lets a
	// near wheel show over the body when the car rolls or turns: on the cabinet as well). See MidVUnit::car_quad_z.
	bool car_depth = false;
	bool subpixel = false;                 // polygon corners at the places the game computed, not rounded to its pixels (gpu_add_quad, quad_z)
	bool subpixel_log = false;             // (tests, --subpixel-log 1) every 300 frames: how many polygons of the 3D world have exact corners, to stderr
	uint64_t m_sub_all = 0, m_sub_exact = 0, m_sub_backdrop = 0, m_sub_corners = 0, m_sub_frame = 0;
	bool scene_depth = false;              // cars are tested against the depth of the ground and scenery painted before them (car_occluders)
	// Pictures in between (vunit_interp.cpp): for every vblank between two pictures of the game a picture drawn from the
	// same polygons, each part of the way from where it was to where it is. Needs a video backend with a third page
	// (VideoOptions::interpolate).
	bool interpolate = false;
	float interp_test_t = 0;               // (tests, --interp-t) above 0: every picture in between is drawn this far of the way (1 = the new picture itself)
	uint64_t interp_log_from = ~0ull;      // (tests, --interp-log <frame>) the polygons of the pictures completed in the eight frames from this one, to stderr
	bool interp_log_new = false;           // (tests, --interp-new 1) every object new in a picture, to stderr
	bool interp_log_order = false;         // (tests, --interp-order 1) every car painted over ground that is nearer than it is, to stderr
	bool interp_fill = true;               // (tests, --interp-fill 0: without) gaps between the moved polygons show the new picture, not the backdrop
	// Pictures in between at the level of objects (vunit_interp.cpp, "interp3d"): the points of the new picture are
	// projected again with each object's matrix part of the way from the picture before. --interp3d 0: without
	// (the 2D way alone); --interp3d-log 1: every 300 frames how many polygons it covers and how far a point projected
	// with the matrix of the picture before lies from where that picture had it.
	bool interp3d = true, interp3d_log = false;
	// The game draws the picture in between itself (vunit_interp.cpp): its drawing routine is run a second time, with
	// the points its projection loops leave put part of the way from the picture before, and everything it changed is
	// put back. --tween 0: without (interp3d / the 2D way); --tween-test 1: the second run with nothing changed - what
	// it sends must be what the first run sent; --tween-log 1: a line every 300 frames.
	bool tween = true, tween_log = false; int tween_test = 0;
	// ...on a thread of its own, by a second machine of the same game (the twin: tween_twin_make). --tween-thread 0:
	// in this machine, on the thread that asks for the picture.
	bool tween_thread = true;
	uint64_t interp_pictures = 0;          // pictures in between drawn
	uint64_t tween_pictures = 0, tween_failed = 0;   // ...those whose 3D world the game drew itself (tween), and second runs that failed
	double interp_match_ms = 0, interp_match_max = 0, interp_draw_ms = 0, interp_draw_max = 0;   // this thread's time for finding the polygons (per picture of the game) and for handing a picture in between to the renderer: sum and longest
	uint64_t interp_matches = 0;
	uint64_t interp_pre = 0;               // pictures in between that were drawn a vblank ahead and used
	uint64_t interp_early = 0;             // pictures in between handed to the renderer when the pages were swapped (before the line the picture is taken at)
	int interp_flip_line = -1;             // the line the pages were last swapped at
	uint64_t interp_ahead = 0;             // pictures whose polygons were found a vblank before they went on display
	uint64_t interp_plain = 0;             // pictures of the game shown without one before them (2D screens, cuts, pauses)
	uint64_t interp_quads = 0, interp_found = 0;   // polygons of the 3D world in the pictures looked at, and those found in the picture before
	// The depth of the polygons (quad_z): the game projects an object's points into a list of x, y, z and plots each
	// polygon from four of them; when a polygon arrives the four are read, and their z goes to the renderer with it.
	//   perspective    the texture is laid over the polygon with that depth (the hardware steps through it evenly
	//                  along the screen, which bends the texture on a polygon that leads away from the camera)
	//   distance_fade  what lies in the last part of the draw distance is drawn thinner the farther it is, so that
	//                  an object fades in instead of appearing at once
	bool perspective = true;
	bool distance_fade = true;
	float distance_fade_band = 0.0f;       // ...that last part, as a share of what the game draws (0: nothing fades; set with rom_patches.draw_distance_pct)
	bool depth_stats = false;              // (tests) count the polygons with a depth and note each picture's farthest one
	uint64_t depth_quads = 0, depth_hits = 0, depth_odd = 0;
	std::vector<float> depth_far_seen;     // ...per picture
	// A car's cut-out parts (wing mirrors) read a rectangle of the sheet that catches the edge of the parts next to them:
	// dark dots in the air beside the mirror. See MidVUnit::cutout_clip.
	bool clean_cutouts = false;
	// A texture pack's smaller levels (mipmaps, with the anisotropic filter). Off: its full level alone, wherever it is drawn.
	bool texture_mipmaps = true;
	uint32_t sky_texels_cleaned = 0;
	bool dbg_sky_log = false; int m_sky_logged = -1;
	// diagnostics (headless PIXWHY): every textured pixel the CPU rasterizer writes at this place is reported
	int dbg_px = -1, dbg_py = -1;
	bool dbg_rects_all = false;            // (RECTALL): every quad, not only the wide textured ones
	bool dbg_rects = false;                // (headless RECTLOG): every textured quad wider than 100 pixels is reported with the code address
	uint32_t dbg_tex = ~0u;                // (headless TEXWHY): every write of this texture RAM byte is reported
	bool fixed_clock = false;              // World's real-time clock reads a fixed time (headless: the game seeds its random numbers from it, runs repeat only this way)
	bool auto_overclock = true;            // raise the CPU clock while a longer draw distance needs it (see update_clock)
	// Cruis'n World: time the board's drawing hardware needs per pixel, in nanoseconds (0 = draws in no time, as MAME does).
	// See MidVUnit::blit_account.
	double blit_ns_per_pixel = 0.0;
	double blit_ns_per_polygon = 0.0;
	double dbg_blit_pixels = 0; uint64_t dbg_blit_polygons = 0;   // diagnostics (headless BLITLOG): what was given to it since the last report
	int dbg_cpu_div = 1;                   // diagnostics (headless CPUDIV): the main CPU gets one n-th of its instructions
	int cpu_overclock = 1;                 // 1..4: more main CPU instructions per emulated time (the game's heavy frames finish sooner)
	bool skip_raster = false;              // benchmarking: do not rasterise quads on the CPU
	bool world_hold_track_textures = true; // World: see sel_hold in midvunit.cpp
	int clock_q4() const { return m_oc_q4; }
	// 0: the machine as it is. 1: a game frame that would miss the vblank it is due at gets the instructions it still needs
	// (catch_up); frames that are in time run exactly as with 0. 2: the same before every vblank (the first version, kept for
	// the comparison in docs/PERFORMANCE.md; it changes where in the frame the interrupts fall).
	// 3: the native schedule (USA): no time slices. Once per vblank the interrupt is raised and the program then runs on
	// until it waits for the next one (see run_to_hold); the frame governor is answered in sync_governor.
	int steady_cadence = 1;
	// A game frame per vblank in a race (Cruis'n USA 4.4 / 4.5, with the native schedule; 11 December 2026, the way
	// meathax/gauntletdarkleg does it: the game is timed by the vblanks a frame took, NFRAMES). The governor is answered
	// with one vblank instead of FRAMRATE. The processes (MPROC.ASM) count their SLEEPs in game frames, so they fall into
	// two kinds, told apart by the address a process wakes at:
	//  * the ones in native_rate_fast run every frame and see NFRAMES = 1: what moves the picture (cars, road, camera);
	//  * all others are held to the game's own pace: a SLEEP of n lasts n x (FRAMRATE + 1) frames and the process sees
	//    NFRAMES = FRAMRATE + 1 when it runs - the same vblanks, the same steps as in the original (sequences, texts, timers).
	bool native_rate = false;
	uint64_t native_rate_frames = 0;                         // game frames run that way
	std::vector<uint32_t> native_rate_fast;                  // wake addresses of the processes that run every frame (sorted)
	bool native_rate_census = false;                         // (development) count the processes run in a race by wake address
	std::map<uint32_t, uint64_t> native_rate_sites;
	const char *usa_label_at(uint32_t addr, uint32_t &off) const;   // the source's label at or before an address (4.4 / 4.5)
	uint32_t m_nr_sleep_pc = ~0u, m_nr_exec_pc = ~0u, m_nr_done_pc = ~0u;   // PRC_SLEEP, EXEC and DISPPRCX of MPROC.ASM
	uint32_t m_nr_factor = 1;                                // FRAMRATE + 1 (the original's vblanks a frame) while a frame per vblank is run, else 1
	// The places in the fast processes that do something once a call, not by NFRAMES (PERFORMANCE.md, "A game frame per
	// vblank in races"): each on a hook of its own (nr_correct), corrected while a fast process runs with the option on.
	// Set whether the option is on or not, like the other hooks: a recompiled module is made with the hooks of its run.
	struct NrSite { uint32_t pc; uint8_t kind; };
	std::vector<NrSite> m_nr_sites;
	uint32_t m_nr_site_lo = ~0u, m_nr_site_hi = 0;
	uint32_t m_nr_jolt = 0;                                  // the upshift's jolt: calls it still lasts
	bool m_nr_jolt_now = false;
	uint32_t m_nr_vrot_blk = 0;                              // the car block whose way of travel GETDIR turned this call...
	double m_nr_vrot_old = 0, m_nr_yrot_old = 0;             // ...and the way and the body's direction before
	std::unordered_map<uint32_t, uint32_t> m_nr_text;        // texts added by a process at the original's pace: times drawn
	uint32_t m_nr_cam_round[9] = {};   // the camera matrix the game made, while the picture is drawn with the exact one
	bool m_nr_cam_swapped = false;
	void nr_find_sites();
	bool nr_correct(uint8_t kind);   // true: the program goes on elsewhere
	uint64_t sync_frames = 0, sync_unheld = 0;   // mode 3: vblanks run that way / of which the program did not reach a wait in
	bool run_to_hold(int64_t budget);
	bool sync_governor();
	void sync_hold();
	uint32_t usa_label(const char *name) const;
	bool     m_sync_ready = false;         // the waits and the governor of this program are known (USA: by the source's names, World: by pattern)
	uint32_t m_sync_in_addr = 0, m_sync_rate_addr = 0, m_sync_rate_imm = 0;   // the governor: vblanks since the last picture / the minimum (a word, or a constant)
	bool     m_sync_passed = false;        // the wait that held the program lets it through when it comes back
	bool     m_sync_hold = false;          // the program waits for the next interrupt
	int      m_sync_chunk = 0, m_sync_left = 0;   // instructions given to the CPU in the current call / not executed of them
	int64_t  m_sync_work = 0;              // instructions since the main loop last passed its governor
	uint32_t m_sync_need = ~0u;            // vblanks the current game frame has to see before its picture is requested
	uint64_t m_sync_ahead = 0, m_sync_ahead_max = 0;   // emulated time the program's run has used of the scanlines to come / at most
	// The native schedule: how many vblanks' worth of instructions the main loop may run in one vblank before the vblank
	// ends without its wait (it goes on in the next). 0: the machine's choice - 8, so that a heavy game frame stays in
	// its vblank; Off Road Challenge 1: its game frames take less than one, and loading a track (the textures unpacked
	// and decoded, about 26 to 100 vblanks of the board's CPU) is spread over as many vblanks as on the board, instead of
	// being done in one long one - two or three host frames of 110 to 150 ms on the cabinet, and the sound broke off.
	int      sync_budget_vblanks = 0;
	int      m_sync_alive = 0;             // vblanks left for which the main loop counts as running (it passed the governor lately)
	double steady_budget_ms = 0.0;         // optional host time limit per display frame for catch_up (0 = none: the emulation stays deterministic)
	uint64_t instr_total = 0, instr_extra = 0;   // instructions given to the main CPU / of which by catch_up
	uint64_t cycles_total() const { return m_cycles_total; }
	uint64_t catchups = 0, catchup_fails = 0;   // due game frames finished that way / frames that were late even so
	void catch_up();
	uint32_t m_mwait0_pc = 0;              // MWAIT0 in the main loop (the frame's work is done, the governor holds it)
	double m_frame_cpu0 = 0;               // interpreter time (without the time spent in the video backend) at the start of run_frame   // emulated CPU clock, in quarters of the original
	// Diagnostics (QUADSTAT / POLYLOG in the headless tool): what the GPU backends' way of drawing costs. They draw each polygon
	// as its bounding rectangle and cut it to shape per pixel. Per game picture: the polygons by shape, and for each internal
	// resolution the pixels of the rectangles (what the GPU shades) and of the polygons (what survives the cut), computed with
	// the fragment shader's own rules (scanline spans, half a pixel of dilation above 1x), clipped to the page.
	bool quad_stats = false;
	FILE *quad_dump = nullptr;             // (tests, QUADDUMP=<file> of the headless tool) every polygon with the CPU's registers when it arrives
	// WIDELOG (headless): one line per picture from that frame on - mode, flags, the backdrop, world_shown, the quads of the
	// 2D routine and those that cover the whole 4:3 picture (the wide / 4:3 rule after the finish)
	uint64_t wide_log_from = ~0ull;
	int car_log_frames = 0;                // CARZLOG: pictures still to log the cars' polygons of (car_depth, see gpu_flush_quads)
	struct WideCount { int quads = 0, d3 = 0, d2 = 0, bd = 0, full_flat = 0, full_tex = 0, d2_full = 0, d2_big = 0; } m_wc;
	static constexpr int kStatScales = 7;
	static constexpr int kStatScale[kStatScales] = {1, 2, 3, 4, 5, 6, 8};
	enum { ShapeRect, ShapeTriangle, ShapeConvex, ShapeConcave, ShapeBowtie, ShapeDegenerate, kShapes };
	struct PolyFrame
	{
		uint32_t quads = 0, shape[kShapes] = {};
		double shape_box[kShapes] = {}, shape_cover[kShapes] = {};   // at 1x
		double box[kStatScales] = {}, cover[kStatScales] = {};
	};
	PolyFrame poly_cur, poly_race;         // the picture being drawn / the sum over the race's pictures
	uint64_t poly_race_frames = 0;
	std::vector<float> poly_eff;           // per race picture: polygon pixels / rectangle pixels at 6x
	FILE *poly_log = nullptr;              // one line per game picture
	void poly_stat(const VQuad &q);
	void poly_frame_end();
	uint64_t page_flips = 0;               // displayed page changes = new pictures shown (game frame rate)
	int dcs_thread = 0;                    // sound DSP on its own thread: -1 auto (4+ hardware threads), 0 off, 1 on, 2 on and left to its thread (DcsWorker::steal_awake off),
	                                       // 3 on and a frame behind (no wait for it at a frame's end; its sound handed on as it comes - slow cores: the Android program)
	bool intro_long_window = true;         // the longer active window also while the car drives out of the garage (see run_frame)
	uint32_t m_moveloop_pc = ~0u;          // ...INTRO.ASM MOVELOOP, where that drive begins
	bool m_intro_target = false;           // ...and its target has been taken (the drive is on)
	bool idle_skip = true;                 // fast-forward the game's wait loops (see setup_idle_hooks)
	void debug_ram_usage() const;
	int free_objects() const;
	uint32_t ram_word(uint32_t a) const { return a < m_ram0.size() ? m_ram0[a] : 0; }
	// performance counters (read and cleared by the front end)
	double perf_cpu_ms = 0, perf_dcs_ms = 0;   // main CPU interpreter / sound DSP time
	double perf_feed_ms = 0;               // time spent handing quads / state to the video backend
	uint64_t perf_draws = 0, perf_quads = 0;
	const uint64_t *cpu_hits() const;
	uint32_t *cpu_pc_hits(uint64_t **other = nullptr);
	uint64_t *cpu_tag_hits(uint32_t tag_pc, uint32_t lo, uint32_t hi);   // (profiling builds) instructions in [lo, hi) by object class, see tms320c3x.h   // C3X_PROFILE builds: executed instructions by address (0x20000 entries), else null
	bool m_pchist_on = false;
	std::map<uint32_t, uint32_t> m_pchist;
	bool read_telemetry(struct Telemetry &t) const;   // player car state for motion / force feedback
	RomPatchOptions rom_patches;           // applied to the RAM copy at reset
	// The recompiler (tools/recomp): the words of the program the patches change with other settings than the current
	// ones, as (address, word) for every word seen there, sorted - draw distance, widescreen and rubber band at many
	// values, the switches on and off. Where two of them differ only in the low 16 bits (a constant, a direct address),
	// a recompiled block reads those bits from memory.
	std::vector<std::pair<uint32_t, uint32_t>> patch_sites() const;
	// ...and the program as other settings patch it ([0]: as the current ones do): draw distance below and above the
	// original, the full models, the widescreen, each with and without the others, and the single switches. Where a patch
	// replaces a whole instruction, the recompiler makes the block for each of them.
	std::vector<std::vector<uint32_t>> patch_images() const;

	// emulate one full video frame; returns true if the visible image changed
	bool run_frame();
	// Test (cruisn_headless REPLAY=<file>, tools/mamecmp): the video hardware alone, fed with the accesses another
	// emulator's program made (recorded there with the time in the frame, in 1/65536 from the start of the vertical
	// blank), the CPU not running. The software
	// renderer's picture after replay_frame_end() must then be that emulator's picture, pixel for pixel.
	void replay_access(uint32_t when, bool read, offs_t addr, uint32_t data);
	void replay_frame_end();

	MachineInputs inputs;
	// The link to other cabinets (vunit_comm.h). Off until link.start(): the bus then reads as a cabinet alone, as before.
	// The game also has to be told by its DIP switches that it is linked, and which cabinet it is (link_dsw).
	VunitComm link;
	// the DIP switches as a linked game needs them: `cabinet` 1..4 (1 the master), `cabinets` 2..4 of them in the room
	uint16_t link_dsw(uint16_t dsw, int cabinet, int cabinets) const;

	// ---- video output (what the "monitor" shows) ---------------------------------------
	int screen_w() const { return m_vis_w; }
	int screen_h() const { return m_vis_h; }
	const uint32_t *frame_rgba() const { return m_frame.data(); }   // stride = 512
	static constexpr int FRAME_STRIDE = 512;
	double refresh_hz() const { return m_refresh_hz; }

	// ---- GPU video path -------------------------------------------------------------------------
	// With a backend attached, quads are rendered on the GPU (soft rasterizer disabled).
	void attach_video_backend(IVideoBackend *gpu);
	// frames nobody sees (the fast boot behind the loading picture): the GPU gets no picture per frame, only what the frames
	// changed, once, at gpu_show()
	bool gpu_hidden = false;
	void gpu_show();
	void set_shadow_mode(int m) { m_shadow_mode = m; }
	void set_wide_margin(int m) { m_wide = m; }
	// The margin changed while the game runs (the pause menu, 14 December 2026): the program patches are made anew for it and
	// the words that differ written into the ROM image and, where the game has not changed them, into its RAM copy. With
	// wide_live the widescreen hooks are installed at reset whatever the margin, and do nothing while it is 0.
	bool wide_live = false;
	void set_live_wide_margin(int m);
	TexRepl texrepl;                         // texture export / replacement (configure + load before attach_video_backend)
	void set_hud_spread(float f) { m_hud_spread = f; }   // 0 = HUD in the 4:3 centre, 1 = pushed to the screen edges
	void present_gpu();                       // flush pending draws and present the display page
	int  display_page() const { return m_present_page; }
	// ---- the port's own drawing onto the picture that is on display (pause menu). The machine does not run meanwhile; the
	// game's palette is handed back to the video backend when it draws again.
	uint32_t mem_peek(uint32_t a) const { return a >= 0xC00000 && a - 0xC00000 < m_rom.size() ? m_rom[a - 0xC00000] : ram_peek(a); }   // RAM or program ROM
	static uint32_t colour_rgb(uint32_t w) { auto c = [](uint32_t v) { v &= 31; return (v << 3) | (v >> 2); }; return (c(w >> 10) << 16) | (c(w >> 5) << 8) | c(w); }
	int wide_margin() const { return m_wide; }
	// has the picture on display changed since this was last asked? (a page flip, the CPU or polygons drawing into the page
	// that is shown, the port's own drawing)
	bool take_display_changed() { const bool d = m_display_dirty; m_display_dirty = false; return d; }
	bool m_display_dirty = true, m_front_drawn = false;
	uint64_t m_latched_flips = ~0ull;
	int m_latched_page = -1;
	void ui_palette(int first, const uint32_t *rgb, int count);   // palette entries for ui_draw
	void ui_draw(const GpuQuad *quads, int count);                // x in arcade pixels of the 512 px picture
	std::vector<uint32_t> m_ui_pal;
	bool m_ui_active = false;
	int m_ui_lo = 0x7fffffff, m_ui_hi = -1;

	// ---- outputs ------------------------------------------------------------------------
	uint8_t wheel_motor = 0;     // WHLCTLZ latch (force feedback command)
	uint8_t lamps[8] = {};       // DRVCTLZ optional drivers

	// audio hooks (DCS)
	std::function<void(uint8_t)> on_sound_data;
	std::function<void(int)> on_dcs_reset;
	std::function<void(const int16_t *, int, double)> on_audio;   // mono PCM blocks + rate
	std::function<void(bool)> on_audio_enable;

	// ---- persistent state ---------------------------------------------------------------
	std::vector<uint32_t> &nvram() { return m_nvram; }
	void load_default_nvram();                 // embedded, pre-calibrated CMOS image
	bool load_nvram(const std::string &path);
	bool save_nvram(const std::string &path) const;

	// ---- debug ---------------------------------------------------------------------------
	uint32_t cpu_pc() const { return m_cpu->pc(); }
	uint64_t total_cycles() const { return m_cycles_total; }
	uint64_t frames() const { return m_frame_count; }
	uint64_t quads_last_frame = 0;
	uint64_t quads_frame_before = 0;       // ...those of the whole frame before
	uint64_t stat_vram_reads = 0, stat_vram_writes = 0, stat_pal_writes = 0, stat_tex_writes = 0;
	Dcs1 *dcs() { return m_dcs.get(); }
	const uint8_t *texture_ram() const { return m_textureram.data(); }
	const uint32_t *palette_rgb() const { return m_palette_rgb.data(); }
	// The frame left as palette indices (bits 0-14 of each pixel) for the display to look up with palette_rgb() - on the
	// GPU, say (the Android program). Off: frame_rgba() is 0x00RRGGBB at the end of run_frame.
	bool palette_on_display = false;
	// The software rasteriser on a thread of its own (machine/raster_worker.h): the same pixels, the main CPU's thread
	// freed of the drawing. Set before the first frame; without a GPU backend only.
	bool raster_thread = false;
	// the cores the rasteriser's and the sound CPU's threads are kept on (-1: wherever the system puts them)
	int raster_core = -1, dcs_core = -1;
	// (raster_thread) the frame's picture is finished by the rasteriser's thread after run_frame returns: frame_sync()
	// waits for it (then frame_rgba() is the frame's, as without the thread). on_frame_ready, if set, is called on that
	// thread with each finished picture: the frame (stride FRAME_STRIDE; palette indices with palette_on_display,
	// 0x00RRGGBB otherwise), its size and the palette it was shown with - copy what is needed before returning.
	void frame_sync();
	std::function<void(const uint32_t *frame, int w, int h, const uint32_t *palette)> on_frame_ready;
	const uint16_t *video_ram() const { return m_videoram.data(); }

private:
	friend struct MachineBusThunks;
	bool m_world = false;
	bool m_offroad = false;
	std::string m_rom_version;
	uint16_t m_world_bit_index = 0;
	uint16_t m_pic_latch = 0;
	uint8_t m_pic_state = 0, m_pic_index = 0, m_pic_total = 0, m_pic_addr = 0, m_pic_time_index = 0;
	uint8_t m_pic_data[16] = {}, m_pic_buffer[16] = {}, m_pic_nvram[256] = {}, m_pic_time[7] = {};
	bool m_pic_time_written = false;
	void pic_write(uint8_t data);
	uint16_t pic_status();
	uint8_t pic_read() const;

	// bus
	bool m_replay_vblank = false;   // replay: the recorded program is in the vertical blank (the picture is taken at its start)
	uint32_t bus_read(offs_t addr);
	void     bus_write(offs_t addr, uint32_t data);
	static uint32_t read_thunk(void *ctx, offs_t addr) { return static_cast<MidVUnit *>(ctx)->bus_read(addr); }
	static void     write_thunk(void *ctx, offs_t addr, uint32_t d) { static_cast<MidVUnit *>(ctx)->bus_write(addr, d); }
	static void     write_block_thunk(void *ctx, offs_t addr, const uint32_t *d, uint32_t n) { static_cast<MidVUnit *>(ctx)->bus_write_block(addr, d, n); }
	void bus_write_block(offs_t addr, const uint32_t *data, uint32_t n);

	uint32_t io_read(offs_t addr);
	void     io_write(offs_t addr, uint32_t data);

	uint64_t now_cycles() const;

	// video
	void dma_queue_write(uint32_t data);
	void dma_trigger();
	void video_control_write(int reg, uint32_t data);
	void page_control_write(uint32_t data);
	void update_screen_rows(int from, int to, int page);   // inclusive rows
	void draw_quad(const VQuad &q);
	void configure_screen();

	// wheel board / galil
	void wheel_board_write(uint32_t data);
	void galil_set_input(const char *s);

	// ADC
	void adc_write(uint8_t v);
	uint8_t adc_read();
	void adc_conversion_done();

	// members ---------------------------------------------------------------------------
	std::unique_ptr<tms320c3x_device::bus_t> m_bus;
	std::unique_ptr<tms320c3x_device> m_cpu;
	std::unique_ptr<Dcs1> m_dcs;
	int run_cpu(int cycles);
	void setup_idle_hooks();
	void setup_world_feedback_hooks();
	void setup_offroad_hooks();
	// Cruis'n World, a longer draw distance: the look-ahead of the scenery does not reach across the place where the
	// track goes under water or comes up again (world_zone_setup, world_zone_lookahead)
	struct WorldZone { uint32_t car = 0, look = 0, list = 0, next = 0, flags = 0; int enter = -1, leave = -1, glass_on = -1, glass_off = -1, full = 0, now = 0; } m_wz;
	void world_zone_setup();
	// (the track is under water just now: the game's own flag, found by world_zone_setup at any draw distance)
	bool world_under_water() const { return m_wz.flags && m_wz.flags < m_ram0.size() && (m_ram0[m_wz.flags] & 0x200u) != 0; }
	void world_zone_lookahead();
	// subpixel, the backdrop: where the sky's tiles lie between the whole pixels the games put them on (backdrop_shift:
	// m_bd_dx, m_bd_dy are added to the corners of the backdrop's quads while they are sent; 0 otherwise)
	float m_bd_dx = 0, m_bd_dy = 0, m_bd_frac = 0;
	uint32_t m_bd_fix_pc = ~0u, m_bd_sin_addr = 0, m_bd_cos_addr = 0, m_bd_ptr_addr = 0;
	void world_backdrop_shift(const VQuad &q);
	uint32_t m_usa_bd_lo = 0, m_usa_bd_hi = 0;   // (Cruis'n USA: the backdrop's routine)
	void usa_backdrop_shift(const VQuad &q);
	// (Off Road Challenge: the sky's routine, the two places that round, what they cut off, and each corner's own
	// amount - m_bd_corner, added like m_bd_dx / m_bd_dy)
	uint32_t m_or_sky_lo = 0, m_or_sky_hi = 0, m_or_sky_fixx = ~0u, m_or_sky_fixy = ~0u, m_or_sky_roll = ~0u;
	float m_or_sky_fx = 0, m_or_sky_fy = 0, m_bd_corner[8] = {};
	double m_or_sky_cos = 1.0, m_or_sky_sin = 0.0;
	int32_t m_or_sky_row = 0;
	void offroad_sky_shift(const VQuad &q);
	bool offroad_race_scene() const;       // ...a race is on the screen (not the screens that follow it)
	uint32_t offroad_mode() const;         // Off Road Challenge: the game's mode word (see offroad_shown), ~0 when not known
	void offroad_sky(const VQuad &q);      // ...widescreen: the sky's pictures repeated into the margins
	std::vector<uint32_t> m_or_ztable;         // ...its longer 1/z table (draw distance above 100 %), mapped at kOffroadZTable
	uint32_t m_or_2d_lo = 0, m_or_2d_hi = 0;   // ...its 2D routine (the sprites: HUD, texts, the sky's pictures)
	int m_or_sky_n = 0, m_or_sky_first = 0, m_or_sky_y = 0, m_or_sky_period = 768;   // ...the sky pictures of the picture being drawn
	uint32_t m_or_sky_tex[4] = {};
	bool offroad_attract() const;          // Off Road Challenge: nobody is playing
	bool offroad_telemetry(Telemetry &t) const;
	// (the truck's angles at the last picture and their change from the one before, kept between calls)
	mutable float m_or_ang[3] = {}, m_or_rate[3] = {};
	mutable uint64_t m_or_ang_frame = ~0ull;
	mutable int m_or_ang_age = 0;
	bool offroad_shown() const;            // ...the 3D world fills the picture (see world_shown)
	int apply_game_patches(std::vector<uint32_t> &rom, const RomPatchOptions &o, std::string &log) const;   // the patches of the game that is loaded
	void sky_cleanup(const VQuad &q);
	void world_backdrop(VQuad q);
	void blit_account(const VQuad &q);
	uint32_t m_usa_wave_addr = 0, m_usa_rmode_addr = 0;   // Cruis'n USA: BONUS_WAVE and RACE_MODE in RAM (the ending, io_read FIFO_STATUS)
	uint64_t m_blit_free = 0;                 // emulated time (CPU cycles) at which the drawing hardware has finished what it was given
	// Cruis'n World's backdrop routine (sky and sea tiles behind the race), see world_backdrop
	uint32_t m_bd_lo = 0, m_bd_hi = 0;        // its code
	uint64_t m_bd_frame = 0;                  // the frame it last drew in: a picture of the 3D scene (world_shown)
	uint32_t m_bd_base_addr = 0;              // the word with the first sky picture's texture page
	void export_panorama(const VQuad &q);     // texture export: all of the sky's pictures, not only the ones in view
	uint32_t m_bd_step = 0, m_bd_count = 0;   // texture page step from one picture to the next, pictures in the panorama
	VQuad m_bd_run[3];
	int m_bd_n = 0;
	struct SortNode { int32_t key; uint32_t obj; };
	std::vector<SortNode> m_sort_nodes;       // scratch of the object sort hook (World)
	uint32_t m_world_active_cell = 0;         // World: the word that points to the first object of the active list
	bool m_sort_wait = false;                 // the list is sorted and the main loop only waits for the page swap
	uint64_t m_run_frame = ~0ull; float m_run_y0 = 0, m_run_y1 = 0, m_run_x0 = 0, m_run_x1 = 0, m_run_shift = 0;   // World, HUD at the edges: the last glyph of a row (gpu_add_quad)
	// World, wide picture: the colour of the ground beside the road (world_backdrop's strips below the sky): the largest
	// ground polygon of a picture outside the middle third, as palette and colour index
	struct Ground { long area = 0; uint16_t pix = 0, idx = 0, tex = 0; int rgb[3] = {0, 0, 0}, u0 = 0, u1 = 0, v0 = 0, v1 = 0; } m_gnd_now, m_gnd;
	bool m_gnd_valid = false, m_gnd_fill = false; int m_gnd_other = 0; uint64_t m_gnd_gen = 0;
	void sky_join(int base, uint32_t pix);    // the sky panorama's pictures made to meet at their joints (no texture pack)
	uint64_t m_join_gen = ~0ull, m_join_sum = 0;
	std::map<uint32_t, uint64_t> m_sky_sum;   // texture page (first texel) -> checksum of the page after it was cleaned
	uint32_t m_campos_ptr_addr = 0, m_dgroups_ptr_addr = 0;   // CAMERAPOSI / DGROUPSI (pointers in the code's constant area)
	bool m_finish_loaded = false;          // the section with this leg's finish line is active (see the section activation hook)
	bool m_tower_armed = false;            // the bridge tower palette is still the first bridge's (see setup_idle_hooks, (f))
	int m_oc_q4 = 4;                       // effective CPU clock factor in quarters (4 = original speed)
	uint32_t m_framrate_addr = 0;          // FRAMRATE, the game's frame governor (minimum vblanks per frame - 1)
	void update_clock();
	uint32_t m_idle_flag_addr = 0, m_idle_sync_addr = 0, m_dgroup_count_addr = 0, m_ofree_addr = 0;
	uint32_t m_car_hits = 0; float m_car_hit[4] = {};   // other cars hitting the player's car (see Telemetry)
	uint32_t m_wreck_addr = 0;             // WRECKFLG
	uint32_t m_obj_hits[5] = {};   // player hits: light (bushes, debris), road objects, walls, animals, immobile objects
	uint32_t m_hit_obj[8] = {}; uint64_t m_hit_frame[8] = {}; int m_hit_next = 0;   // objects hit lately (one count per contact)
	bool m_zsort_first = true;
	void sync_dcs();

	// GPU feed
	IVideoBackend *m_gpu = nullptr;
	std::vector<GpuQuad> m_gq;
	std::vector<GpuQuad> m_gs;             // shadow quads (modern shadow mode), same page as m_gq_page
	float m_depth_far_now = 0;
	std::vector<GpuQuad> m_gz;             // quads of cars whose parts hide each other by depth (car_depth); zp = the vertices' z until flushed
	struct GSeg { int kind; int first, count; uint32_t obj; };   // kind: 0 m_gq, 1 m_gs, 2 m_gz (obj: the car), 3 m_gq: a car tested against what lies in front of it (scene_depth)
	// scene_depth (car_occluders, vunit_interp.cpp): the depth of each corner of m_gq's quads (0: not known), the runs of
	// m_gq painted so far in a batch, a car's quads with their depth as planes, and what can hide it
	std::vector<std::array<float, 4>> m_gq_z, m_ip_qz;
	std::vector<std::pair<int, int>> m_painted;
	std::vector<GpuQuad> m_test_q, m_occ_q;
	struct CarBox { float x0, y0, x1, y1, zmin; };
	static CarBox car_box(const GpuQuad *g, int count);
	void car_occluders(const GpuQuad *world, const std::array<float, 4> *wz, size_t world_count, const CarBox &box);
	void occluder_planes(float zmin);
	std::vector<std::pair<uint32_t, float>> m_cars;   // (a batch's cars: object and nearest depth, one entry per run)
	bool car_tested(uint32_t obj, int count) const;
	// ...and a car's shadow goes with it, and the dust it throws up: the object each of m_gs's quads belongs to (0:
	// none, a HUD panel) and the quad's own nearest depth (0: it has none - a shadow), and the quads of a batch that
	// are not hidden (shadow_hidden)
	std::vector<uint32_t> m_gs_obj;
	std::vector<float> m_gs_depth;
	std::vector<GpuQuad> m_shadow_q;
	std::vector<std::pair<int, int>> m_shadow_runs;   // (the shadow batches of a flush in m_shadow_q: first, count)
	bool shadow_hidden(const GpuQuad &shadow, uint32_t obj, float own_depth, const GpuQuad *world, const std::array<float, 4> *wz, size_t world_count);
	// (...for which the painted quads that can hide anything are kept by the place they cover: cells of 16 pixels,
	// filled as m_painted grows - Cruis'n World paints 550 pieces of shadow a picture, and looking through all of the
	// 4,000 to 6,000 painted quads for each took 4.9 ms a picture)
	static constexpr int kPaintedW = 64, kPaintedH = 28, kPaintedCell = 16, kPaintedX0 = -256, kPaintedY0 = -24;
	std::vector<int> m_painted_cell[kPaintedW * kPaintedH];
	size_t m_painted_runs = 0;
	void painted_reset();
	void painted_index(const GpuQuad *world, const std::array<float, 4> *wz, size_t world_count);
	// one car: painted with draw_depth where something lies in front of it (or its parts sort by depth), else as it is
	void car_draw(int page, const GpuQuad *world, const std::array<float, 4> *wz, size_t world_count, GpuQuad *car, const GpuQuad *plain, int count, bool own_depth, bool tested, int announced);
	std::vector<GSeg> m_gseg;              // the order they were sent in: runs of m_gq, of m_gs and of m_gz
	// pictures in between (vunit_interp.cpp)
	// what is known of a quad beyond what the renderer gets: which polygon it is, the object it belongs to and its
	// corners' depth (quad_z; 0: not known)
	// (grp1, pt: interp3d - the projection group the quad's corners are points of, plus one (0: not known), and which
	// of its points they are)
	struct QuadTag { uint64_t key; uint32_t obj; float z[4]; int32_t grp1 = 0; int16_t pt[4] = {0, 0, 0, 0}; };
	// interp3d. What one run of a projection loop was given: the model's points (src) and the object's matrix (rows of
	// the 3x3, then where it is), in the camera's space. kind: as m_or_proj_kind (1 / 2 the table's index kept from
	// below / above, 4 a flat scaling - f, x0, y0 -, 8 single points anew with a height added: lift).
	struct ProjGroup
	{
		uint32_t src = 0, obj = 0, table = 0, first = 0, n = 0;
		uint32_t ord = 0;   // which of the picture's runs with this object and model (a car's four wheels are one of each)
		uint8_t kind = 0;
		int64_t last = 0;
		double m[9] = {}, t[3] = {}, mid = 0, lift = 0, f = 0, x0 = 0, y0 = 0;
		// kind 16 (Cruis'n USA, Cruis'n World): the points are not a model's but the object's points in the camera's
		// space, as the game's list of projected points has them (proj_quad_source). A paired group's old one
		// (m_ip_pg_was) then holds how the object moved between the two pictures: the linear map m about the
		// points' middles c0 (before) and c1 (now), fitted to the points both have - if they span a space (rigid).
		double c0[3] = {}, c1[3] = {}, mi[9] = {};   // (mi: m's inverse - where a point of the new picture was that the old one did not take)
		bool rigid = false;
		// (of a paired group's old one) a part that spins - a wheel: it keeps the turn it has now and moves with the
		// object it sits on, whose motion m, mi, c0, c1 then are (interp_match)
		bool carried = false;
	};
	// (Cruis'n USA, Cruis'n World) the projection loops - hooks where they begin - and their last runs: the model's
	// points (src), where the projected points go (dst, cap of them), the 1/z table and the last index into it, and
	// the run's group in the picture's record once a polygon has asked for it (rec)
	static constexpr int kProjLoops = 16;
	uint32_t m_pl_pc[kProjLoops] = {}, m_pl_at[kProjLoops] = {};
	struct ProjRun { uint32_t src = 0, dst = 0, cap = 0, table = 0, obj = 0, ord = 0; int32_t limit = 0x1387, rec = -1; int page = -1, again = 0; };
	IpMap<uint64_t, uint32_t> m_pl_seen;                   // (object, model) -> how many runs this picture has had of it
	mutable ProjRun m_pl_run[8];
	void proj_find_loops();
	bool proj_loop_hook(uint32_t pc);
	// tween: the game draws the picture in between itself (vunit_interp.cpp, "The game draws the picture in between").
	// A slot per picture: the machine's memory and processor as they were when the game's drawing routine began
	// (m_tw_entry .. m_tw_exit), and every run of a projection loop in it with the points it left (w: the list's three
	// words a point). cmd0 .. cmd1, q0 .. q1: what the routine sent, in the page's record.
	struct TwGroup
	{
		uint32_t obj = 0, src = 0, ord = 0, dst = 0, n = 0, first = 0, table = 0; int32_t limit = 0;
		uint32_t idx = 0;   // which of the object's runs in this picture, whatever the model (a flag has another one in every picture)
		// (Off Road Challenge: what the loop was given - the rotation's rows, where the object is, and for the loops of
		// kind 4 / 8 the scale and the picture's point / the height added; see offroad_points)
		uint8_t kind = 0; uint32_t mat = 0; double m[9] = {}, t[3] = {}, aux[3] = {};
	};
	struct TwSlot
	{
		uint64_t serial = 0, frame = 0, gen = 0; int page = -1; bool valid = false, open = false;
		uint32_t ret = 0;   // where the routine returns to (it can be called from several places: Off Road Challenge)
		tms320c3x_device::State cpu;
		std::vector<uint32_t> ram0, ram1, iram, w;
		std::vector<TwGroup> g;
		int cmd0 = 0, cmd1 = 0, q0 = 0, q1 = 0;
		IpMap<uint32_t, uint32_t> rank;   // object -> where its first polygon came in the order the routine's polygons were painted in
	};
	static constexpr int kTwSlots = 4;
	TwSlot m_tw_slot[kTwSlots];
	uint64_t m_tw_serial = 0, m_tw_gen[2] = {0, 0};
	int m_tw_cur = -1;
	uint32_t m_tw_entry = ~0u, m_tw_exit[4] = {~0u, ~0u, ~0u, ~0u}, m_tw_end_pc[kProjLoops] = {};
	bool m_pl_other[kProjLoops] = {};   // a loop only the tween takes: the index into the 1/z table in another register (a car's shadow, Cruis'n USA)
	uint32_t m_tw_table = 0;            // the 1/z table the last run of a loop was given
	struct TwOpen { bool on = false; int loop = 0; uint32_t dst = 0, n = 0, obj = 0, src = 0, ord = 0, idx = 0, table = 0; int32_t limit = 0; } m_tw_open;
	IpMap<uint64_t, uint32_t> m_tw_seen, m_tw_was_at, m_tw_seen_obj, m_tw_was_obj, m_tw_now_at;
	const TwGroup *tween_before(const TwGroup &g, bool same_model);
	bool m_tw_run = false, m_tw_done = false;      // the second run is on; it has reached the routine's end
	float m_tw_part = 1.0f;
	const TwSlot *m_tw_now = nullptr, *m_tw_was = nullptr;
	size_t m_tw_k = 0;
	bool m_tw_ok = false; int m_tw_ok_page = -1; float m_tw_ok_t = 0; uint64_t m_tw_ok_serial = 0;
	std::vector<GpuQuad> m_tw_q; std::vector<std::array<float, 4>> m_tw_qz;
	std::vector<std::pair<uint32_t, uint32_t>> m_tw_pull;   // (tween_replay) before the object whose first quad is .first: the quad .second
	std::vector<uint32_t> m_tw_ord; std::vector<uint8_t> m_tw_kind;
	uint64_t m_tw_pulled = 0;
	std::vector<uint32_t> m_tw_y0, m_tw_y1, m_tw_yi;
	std::vector<double> m_tw_a, m_tw_b; std::vector<uint8_t> m_tw_good;
	uint64_t m_tw_runs = 0, m_tw_fail = 0, m_tw_groups = 0, m_tw_paired = 0, m_tw_off = 0, m_tw_same = 0, m_tw_diff = 0, m_tw_log_frame = 0, m_tw_used = 0;
	double m_tw_ms = 0, m_tw_ms_quad = 0, m_tw_ms_cpu = 0, m_tw_ms_pts = 0;
	void tween_find();
	int tween_hook(uint32_t pc);
	void tween_points();
	void tween_offroad(int kind);
	bool tween_run(int page, float t);
	bool tween_core(const TwSlot *now, const TwSlot *was, float t);
	std::string m_rom_zip;                         // (load_roms: what the twin loads too)
	std::unique_ptr<MidVUnit> m_twin;
	bool m_is_twin = false, m_twin_fresh = false, m_twin_failed = false;
	uint64_t m_twin_tex_gen = ~0ull;
	// (a job: slots now / was, where on the way, and what of the settings can change while the game runs)
	struct TwJob { int now = -1, was = -1; float t = 0; uint64_t serial = 0, frame = 0; int shadow = 0, test = 0; float hud = 0; bool clean_sky = false; uint32_t page_control = 0; };
	std::thread m_tw_thread;
	std::mutex m_tw_mutex;
	std::condition_variable m_tw_cv, m_tw_cv_done;
	std::vector<TwJob> m_tw_jobs;
	TwJob m_tw_running;
	bool m_tw_busy = false, m_tw_quit = false;
	int m_tw_result_next = 0;
	uint64_t m_tw_waited = 0, m_tw_late = 0, m_tw_boxes = 0;
	double m_tw_ms_twin = 0;
	void tween_twin_make();
	void tween_twin_config();
	void tween_twin_stop();
	void tween_free_slot(int idx);
	void tween_job_fill(TwJob &j) const;
	void tween_submit(int idx);
	void tween_worker();
	struct RecPage;
	void tween_replay(const RecPage &r, int q0, int q1);
	double proj_factor(uint32_t table, int64_t last, double z) const;
	std::vector<float> m_ip_pgv_was;                       // the old points of the paired kind-16 groups (m_ip_pg_was[g].first)
	std::vector<float> m_ip_pgs_prev, m_ip_pgs_was;        // ...and where the game had them on the screen
	std::vector<uint8_t> m_ip_pgc_prev, m_ip_pgc_was;      // ...and which of them were taken
	// (the old picture's points for proj_between: the picture before's while a picture is matched, and the same
	// vectors under their other name - swapped, not copied - once the match is done and its pictures are drawn)
	const std::vector<float> *m_pb_v0 = nullptr, *m_pb_s0 = nullptr;
	const std::vector<uint8_t> *m_pb_c0 = nullptr;
	std::vector<uint8_t> m_ip_v2;                          // per quad of the matched picture: drawn the 3D way (interp_match decides)
	bool proj_point(const ProjGroup &g, const double *m, const double *t, double lift, double f, double x0, double y0, const float *v, double &x, double &y, double &z) const;
	bool proj_quad_source(const VQuad &q, uint32_t obj, int32_t &grp1, int16_t pt[4]);
	void proj_keep(const ProjGroup &g, const float *points, const int *slots);
	int m_pg_page = 0;                                     // the page whose picture is being computed (interp_begin)
	std::vector<float> m_pg_points; std::vector<int> m_pg_slots;   // (scratch of offroad_points)
	std::vector<int32_t> m_pg_slot_grp, m_pg_slot_pt;      // per place in the game's lists of projected points (offroad_slot): the group and its point
	std::vector<ProjGroup> m_ip_pg_prev;                   // the picture before: its groups (obj filled in)
	std::vector<float> m_ip_pgv_prev;                      // ...and their points
	std::vector<int32_t> m_ip_pg_pair;                     // per group of the matched picture: its group in the picture before, or -1
	std::vector<ProjGroup> m_ip_pg_was;                    // ...and that group itself (kept: the picture before becomes the new one's when the match ends)
	// where a polygon of a paired group is with the matrix `part` of the way from the old one (0) to the new one (1):
	// its corners' places less the new picture's (dxy), and their depth in the camera's space there and now
	bool proj_between(const ProjGroup &now, const ProjGroup &was, const float *points, const float *screen, const int16_t pt[4], float part, float dxy[8], double zt[4], double zn[4]) const;
	std::vector<int32_t> m_ip_pg_back;                     // per group of the picture before: its group in the matched picture, or -1
	uint64_t m_i3_quads = 0, m_i3_src = 0, m_i3_paired = 0, m_i3_checked = 0, m_i3_far = 0, m_i3_frame = 0, m_i3_other = 0, m_i3_spun = 0, m_i3_carried = 0;
	double m_i3_err = 0, m_i3_max = 0;
	std::vector<QuadTag> m_gq_tag, m_gs_tag, m_gz_tag;    // ...of each quad of m_gq / m_gs / m_gz
	// what was sent to the renderer for a page since it was last on display. kind: 0 draw, 1 draw_shadows, 2 draw_depth
	// (first, count: quads in q; obj: the car), 3 CPU-drawn rows (first, count: rows; obj: where in ovl; a, b, c: the
	// layer's offsets), 4 margins cleared, 5 occlude (first, count: the quads of the batch that follows)
	struct RecCmd { uint8_t kind; int first, count; uint32_t obj; int a, b, c; };
	struct RecPage
	{
		std::vector<RecCmd> cmd; std::vector<GpuQuad> q; std::vector<QuadTag> tag; std::vector<uint16_t> ovl; bool valid = false;
		std::vector<ProjGroup> pg; std::vector<float> pgv;   // (interp3d: the picture's projection groups and their points, three floats each)
		// (...and for the groups of kind 16, per point: where the game has it on the screen, and the list's three words
		// as they were when the points were taken)
		std::vector<float> pgs; std::vector<uint32_t> pgw;
		std::vector<uint8_t> pgc;   // (per point: 0 not taken yet, 1 taken, 2 taken and of no use - a point of a kind-16 group is taken when a polygon first has it for a corner)
		void clear() { cmd.clear(); q.clear(); tag.clear(); ovl.clear(); pg.clear(); pgv.clear(); pgs.clear(); pgw.clear(); pgc.clear(); }
	};
	RecPage m_rec[2];
	RecPage m_tw_rec;                                      // tween: what the drawing routine's second run sent
	struct TwResult { uint64_t serial = 0; float t = 0; bool ok = false; RecPage rec; uint64_t groups = 0, paired = 0, off = 0; double ms = 0, ms_cpu = 0, ms_quad = 0, ms_pts = 0; };
	static constexpr int kTwResults = 6;
	TwResult m_tw_results[kTwResults];
	IpMap<uint64_t, uint32_t> m_ip_prev;                  // the picture before: key -> quad in m_ip_prev_q
	IpMap<uint64_t, uint32_t> m_ip_prev_occ;              // ...and how many of its quads had each key before the n-th was told apart
	IpMap<uint64_t, std::pair<uint32_t, uint32_t>> m_ip_prev_pics;   // ...and by the quad's picture alone: how many, one of them
	// (the same for the new picture, and its corners' ways: members so that they keep their memory)
	IpMap<uint64_t, uint32_t> m_ip_now, m_ip_occ;
	IpMap<uint64_t, std::pair<uint32_t, uint32_t>> m_ip_pics;
	IpMap<uint32_t, std::array<float, 4>> m_ip_outline;
	IpMap<uint64_t, IpWay> m_ip_moved;
	IpMap<uint64_t, uint32_t> m_ip_model_head;            // the picture before's quads by their picture: -> the first, m_ip_model_next the others
	std::vector<uint32_t> m_ip_model_next;
	IpMap<uint64_t, uint32_t> m_ip_piece_head;            // the picture before's pieces of cut polygons: key -> the first, m_ip_piece_next the others
	std::vector<uint32_t> m_ip_piece_next;
	std::vector<GpuQuad> m_ip_prev_q, m_ip_from, m_ip_q;  // ...its quads; where each quad of the new picture comes from; the quads of the picture in between
	std::vector<QuadTag> m_ip_prev_tag;
	IpMap<uint32_t, std::array<float, 4>> m_ip_prev_outline;   // ...and the outline of each of its objects (x0, y0, x1, y1 over all its polygons)
	std::vector<std::array<float, 4>> m_ip_za, m_ip_zb;   // the depth of each corner where it comes from and where it is now (0: not known)
	// 0 no place before, 1 found by its key, 2 moved as its object moves, 3 found by its picture, 5 found as a piece of a cut polygon
	std::vector<uint8_t> m_ip_has, m_ip_kind;              // ...and the quad's kind: 0 plain, 1 a shadow, 2 a car's
	std::vector<uint16_t> m_ovl_mirror, m_ip_layer;        // the CPU-drawn layer as the renderer has it; scratch
	std::vector<uint32_t> m_ip_at;                         // where each quad of the record is in m_ip_q (which has some of them twice, see interp_draw)
	bool m_ip_prev_valid = false, m_ip_shown = false;
	int m_ip_steps = 0, m_ip_i = 0, m_ip_page = 0;         // vblanks from the picture before to the new one (0: none in between), the next step, the new picture's page
	uint64_t m_ip_flip_frame = 0;
	QuadTag quad_tag(const VQuad &q, bool is2d);
	void interp_record_batch(RecPage &r);
	void interp_record_overlay(int pg, const uint16_t *layer, int first, int last, int l, int c, int r3);
	void interp_record_margins(int pg);
	void interp_flip(int shown);
	void interp_match(int page);
	std::vector<uint64_t> m_ip_base, m_ip_key;             // the matched picture's keys as they come, and with the n-th of each told apart
	std::vector<uint32_t> m_ip_src;                        // the quad of the picture before that each quad was found as (~0: none)
	std::vector<uint8_t> m_ip_prev_kind;                   // the kinds of the picture before's quads
	std::vector<uint32_t> m_ip_rank, m_ip_prev_rank;       // each quad's place in the order it is painted in (not the record's: a car's quads lie behind its batch's)
	// A polygon that is painted after an object now and was painted before it in the picture before, and does not
	// touch it in the new picture: on the way there it is painted before the object (interp_draw). before: the
	// object's first quad, count: how many it has.
	struct IpPull { uint32_t before, count, quad; };
	std::vector<IpPull> m_ip_pull;
	std::vector<GpuQuad> m_ip_early;
	// Polygons of the picture before that are not in the new one: they have left the picture, and on the way there part
	// of them is still to be seen (interp_match). q: as it was; to: where its corners are taken to be now.
	struct IpGone { GpuQuad q; float to[8]; int at; };   // (at: the quad of the new picture it is drawn before - its place in the order)
	std::vector<IpGone> m_ip_gone;
	int m_ip_fill_at = -1;                                 // the first quad of the matched picture's 3D world, after its backdrop (-1: none)
	// What is laid under the moved polygons, so that a gap between them shows no backdrop (interp_draw): the large opaque
	// polygons of the new picture where it has them (m_ip_under), painted only where the picture before had such a
	// polygon too (m_ip_mask: those, where they were).
	std::vector<GpuQuad> m_ip_mask, m_ip_under, m_ip_cover;
	std::vector<uint32_t> m_ip_ox;                         // scratch
	// what interp_match last worked on: the page, its quads then, whether prev is still the picture it was matched
	// against, whether it is a picture to draw pictures in between for, and its counts
	int m_ip_m_page = -1; size_t m_ip_m_n = 0; bool m_ip_m_valid = false, m_ip_m_ok = false; size_t m_ip_m_world = 0, m_ip_m_found = 0;
	int m_ip_spacing = 0;                                  // vblanks between the last two pictures
	int m_ip_ready = 0;                                    // the step whose picture is on page 2 already (0: none)
	// the picture in between that was drawn ahead (run_frame): for which page, with how many quads and commands in its
	// record, and for how many steps
	bool m_ip_pre_valid = false; int m_ip_pre_page = -1, m_ip_pre_steps = 0; size_t m_ip_pre_n = 0, m_ip_pre_cmds = 0;
	void interp_begin(int page);
	// The palette and the textures as they were when the picture on display was drawn. The game changes them from
	// picture to picture (Off Road Challenge: the opponents' trucks), and the picture in between is drawn a vblank
	// later, when the renderer already has the next picture's: the trucks flickered between two looks.
	std::vector<uint32_t> m_gpu_pal, m_ip_pal_scratch;    // the palette the renderer has; scratch
	std::vector<uint8_t> m_gpu_tex, m_ip_tex_scratch;     // the texture rows the renderer has; scratch
	struct StateWas { bool tex; int lo, hi; std::vector<uint32_t> pal; std::vector<uint8_t> rows; };
	std::vector<StateWas> m_ip_state;                     // what the renderer had and has no more, since the picture on display was completed
	size_t m_ip_state_bytes = 0;
	void interp_note_state(bool tex, int lo, int hi);
	void interp_state(bool was);
	void interp_draw(float t, int page, bool own_state);
	static float car_planes(GpuQuad *g, int count);   // (returns the nearest depth: what the planes' scale is made with)
	int offroad_window(int which);                       // Off Road Challenge: the pieces of track the game is to have the scenery of (setup_offroad_hooks)
	bool car_quad_z(const VQuad &q, float z[4], uint32_t &obj);
	bool quad_z(const VQuad &q, float z[4]) const;   // the depth of a polygon's four corners, from the game's list of projected points
	bool quad_points(const VQuad &q, float z[4], float *xy) const;   // ...and (xy not null) their exact places on the screen
	float depth_far() const;                          // how far the game draws (the units of quad_z)
	// Off Road Challenge: the pieces of the ground's large polygons near the camera (pieces_flush)
	struct PiecePoint { int16_t x, y; uint8_t u, v; float z; uint8_t known; float fx, fy; bool exact; };   // z: the game's depth (0 until known); fx, fy: its exact place (subpixel)
	struct PieceCand { int32_t x, y; float z; float fx, fy; bool exact; };                                // a projected point of the object
	// Off Road Challenge, subpixel: the places of the projected points before the game rounded them (offroad_points), by
	// their word in one of the game's two lists of them (offroad_slot): the CPU's own RAM (0x809800..0x809FFF) and the
	// list the cut-out pictures are projected into (1.63: its address in RAM 0x11202, 17FC5 in a race)
	std::vector<float> m_or_fx, m_or_fy;
	int offroad_slot(uint32_t address) const
	{
		if (address >= 0x809800u && address < 0x80A000u) return int(address - 0x809800u);
		const uint32_t second = m_ram0[0x11202];
		return second >= 0x10000u && second < 0x1F000u && address >= second && address < second + 0x800u ? 0x800 + int(address - second) : -1;
	}
	static constexpr int kOffroadLoops = 16;
	uint32_t m_or_proj_pc[kOffroadLoops] = {};
	uint8_t m_or_proj_kind[kOffroadLoops] = {};   // (1: the index kept from below, 2: from above, 4: the loop for small far objects; the high half: the register with the rotation)
	void offroad_points(int kind);
	std::vector<PiecePoint> m_piece_pts;
	std::vector<PieceCand> m_piece_cand;
	std::vector<uint32_t> m_piece_quads;              // (their places in m_gq)
	uint32_t m_piece_key[3] = {0, 0, 0};
	void pieces_flush();
	bool cutout_clip(const uint16_t *d, uint32_t &lo, uint32_t &hi, bool hud, uint32_t &lo2, uint32_t &hi2);
	struct Cutout { uint64_t gen = 0; uint32_t lo = 0, hi = 0; bool clip = false; uint32_t lo2 = 0, hi2 = 0; };
	std::unordered_map<uint64_t, Cutout> m_cutouts;   // (texture base, rectangle) -> the window found
	// (a HUD picture with a checkerboard in itself - every other texel dark, the others see-through: gpu_add_quad)
	uint32_t board_picture(const uint16_t *d);
	struct Board { uint64_t gen = 0; uint32_t mark = 0; };
	std::unordered_map<uint64_t, Board> m_boards;     // (texture base, rectangle) -> what the renderer is told, 0: none
	float m_hud_spread = 0;
	std::unordered_map<uint32_t, uint8_t> m_pc2d;   // writer PC -> is the 2D (rdma) routine
	bool writer_is_2d();
	bool in_race() const;
	bool hud_shown() const;
	void text_begin();
	struct TextSeen { uint32_t str = 0, posx = 0; int y = 0; uint64_t frame = 0; bool moving = false; int place = 0; };
	TextSeen m_text_seen[64];
	int m_text_next = 0;
	bool m_text_on = false;                // a string of the text list is being drawn
	float m_text_shift = 0;                // ...and this is where its letters go (page pixels added to the game's x)
	static constexpr int kHudTop = 110, kHudBottom = 290;   // rows of the HUD's top and bottom bands (the middle stays centred)
	uint64_t m_tex_gen = 1;                 // bumped on every texture RAM write
	// World's selection screens against the track's textures (sel_hold)
	bool m_sel_on = false;
	std::vector<uint8_t> m_sel_written;                       // per texture word: written since the selection began
	std::vector<std::pair<uint32_t, uint16_t>> m_sel_held;    // (texel offset, word) held back, in the order written
	bool sel_hold(size_t o, uint32_t data);
	void sel_release();
	bool m_repl_pending = false;
	int m_wide = 0;                        // widescreen: extra page pixels on each side (quads are shifted by this)
	uint32_t m_cpu_page_writes[2] = {};    // video RAM words the CPU wrote per page since the last vblank (CPU-drawn screens)
	int m_shadow_mode = 0;                 // 0 original, 1 modern, 2 off
	int m_gq_page = 0;
	int m_present_page = 0;
	int m_pal_lo = 0x7fffffff, m_pal_hi = -1;
	int m_tex_lo = 0x7fffffff, m_tex_hi = -1;
	int m_ovl_lo[2] = {0x7fffffff, 0x7fffffff}, m_ovl_hi[2] = {-1, -1};
	std::vector<uint16_t> m_cpu_layer;     // CPU-written video RAM pixels, bit 15 = valid
	void gpu_flush_quads();
	void gpu_sync_state();
	void gpu_add_quad(const VQuad &q);
	void dcs_write(uint8_t d);
	uint64_t m_dcs_synced = 0;
	double   m_dcs_ahead = 0;
	std::unique_ptr<DcsWorker> m_dcs_worker;
	void dcs_direct() { if (m_dcs_worker) m_dcs_worker->drain(); }   // before touching m_dcs on the main thread
	void dcs_end_frame();
	// with the worker the DSP's sound output is collected and handed to on_audio at the end of the frame (on the main thread)
	struct AudioEvent { int count; double rate; int enable; };   // enable: -1 = `count` samples, 0/1 = on_audio_enable
	std::vector<AudioEvent> m_aud_ev;
	std::vector<int16_t> m_aud_pcm;
	// (dcs_thread 3, the sound CPU a frame behind: no drain at the end of the frame - the worker runs a frame's slices
	//  while the main CPU runs the next; the sound it made so far is taken under this lock)
	std::mutex m_aud_mx;
	std::vector<AudioEvent> m_aud_ev_out;
	std::vector<int16_t> m_aud_pcm_out;
	bool dcs_pipelined() const { return m_dcs_worker && dcs_thread == 3; }
public:
	const DcsWorker *dcs_worker_debug() const { return m_dcs_worker.get(); }
private:
	void dcs_deliver(bool drain);

	std::vector<uint32_t> m_code_orig;      // pristine first 128K words of the ROM (patches are applied to m_rom at reset)
	size_t m_world_dd_table_start = 0, m_world_dd_table_words = 0; // World-only extended projection table to clear on reset
	std::vector<uint32_t> m_ram0, m_ram1;   // 0x000000 / 0x400000, 128K words each
	std::vector<uint32_t> m_rom;            // maindata, mapped at 0xc00000 (4M words)
	std::vector<uint32_t> m_nvram;          // 0x2000 words
	std::vector<uint32_t> m_paletteram;     // 0x8000 words
	std::vector<uint16_t> m_videoram;       // 0x80000 entries, two 512x512 pages
	std::vector<uint8_t>  m_textureram;     // 4 MB
	std::vector<uint32_t> m_palette_rgb;    // 32768 entries, 0x00RRGGBB
	uint32_t m_iram_page[0x1000] = {};      // page 0x809000: the TMS320C31 internal RAM sits in its upper half (mapped as a fast page)
	uint32_t *const m_iram = m_iram_page + 0x800;   // 0x809800
	uint32_t m_ctrl[0x80] = {};             // TMS320C31 peripheral registers at 0x808000

public:
	std::vector<uint8_t> sound_rom;         // 16 MB DCS data region (16-bit LE words, high byte 0xff)

private:
	void palette_write(uint32_t index, uint32_t data);
	uint64_t emu_ns() const { return now_cycles() * 40; }   // emulated time (25 MHz instruction clock)

	// control
	uint16_t m_control_data = 0;
	uint8_t  m_cmos_protected = 0;
	double   m_timer_rate = 10000000.0;
	uint64_t m_timer_start[2] = {0, 0};

	// video state
	uint16_t m_video_regs[16] = {};
	uint16_t m_dma_data[16] = {};
	uint8_t  m_dma_data_index = 0;
	uint16_t m_page_control = 0;
	int      m_vtotal = 432, m_htotal = 666;
	int      m_vis_w = 512, m_vis_h = 400;
	double   m_refresh_hz = 33333333.0 / 2.0 / (666.0 * 432.0);
	int      m_vpos = 0;
	int      m_irq_line = -1;               // scanline (+1) at which IRQ0 is raised, -1 = none
	std::vector<uint32_t> m_frame;          // 512 x 512 RGBA-ish (0x00RRGGBB)
	int      m_partial_next_row = 0;
	bool     m_video_changed = true;

	// scheduling
	uint64_t m_cycles_total = 0;   // cycles completed before the current slice
	int      m_slice_len = 0;
	uint64_t m_frame_count = 0;
	double   m_cycle_frac = 0;
	uint64_t m_adc_event = ~0ull;

	// ADC
	uint8_t  m_adc_channel = 0x0f;
	uint8_t  m_adc_result = 0xff;
	bool     m_adc_intr = false;
	uint8_t  m_adc_shift = 24;

	// wheel board / galil
	uint8_t  m_wheel_board_output = 0;
	uint32_t m_wheel_board_last = 0;
	uint32_t m_wheel_board_u8_latch = 0;
	uint8_t  m_galil_input_index = 0, m_galil_input_length = 0;
	const char *m_galil_input = "";
	uint16_t m_galil_output_index = 0;
	char     m_galil_output[450] = {};

	// comm (link) stub
	uint8_t  m_comm_flags = 0;
	uint16_t m_comm_data = 0;
	// (last: destroyed first, while the video RAM it draws into is still there)
	std::unique_ptr<RasterWorker> m_raster;
	void raster_sync();
	void raster_run(const struct RasterCmd &c);   // (on the rasteriser's thread)
	void copy_screen_rows(int from, int to, int page);
	std::vector<uint32_t> m_pal_snap[2];          // the palette at the end of the last two frames (raster_thread)
	uint32_t m_frame_end_at[2] = {0, 0};          // ...and their FrameEnd commands' place in the queue
	bool m_frame_differs = true;                  // (the rasteriser's thread) a pixel of m_frame changed since it was last handed on
	uint64_t m_pal_gen = 1;                       // palette writes (m_palette_rgb's version)
	uint64_t m_pal_snap_gen[2] = {0, 0};          // ...the version in each of m_pal_snap
	uint64_t m_pal_handed_gen = 0;                // (the rasteriser's thread) the version last handed to on_frame_ready
};
