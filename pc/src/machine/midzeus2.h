// Midway Zeus 2 board (Cruis'n Exotica, 1999): TMS320C32 at 60 MHz, the Zeus 2 graphics chip, DCS2 sound on an ADSP-2104,
// Midway's I/O ASIC with the security PIC, an M48T35 timekeeper, a FireWire link (TSB12LV01A + IBM21S851) for linked
// cabinets. Hardware behaviour follows MAME's midzeus.cpp (BSD-3-Clause, copyright-holders: Aaron Giles) and the devices
// it uses (midwayic.cpp, timekpr.cpp, tsb12lv01a.cpp, ibm21s850.cpp, video/zeus2.cpp); this is a standalone
// re-implementation for the PC port. A machine of its own beside MidVUnit: the boards share the CPU core and the sound
// board's code, nothing else.
#pragma once

#include <algorithm>
#include <cstdint>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../cpu/tms320c3x/tms320c3x.h"
#include "../emu/mame_sched.h"
#include "../emu/ring_worker.h"
#include "../emu/mame_screen.h"
#include "vunit_comm.h"
#include <array>
#include <deque>
#include <unordered_map>
#include <unordered_set>

class zeus2_device;
struct zeus2_gpu_sink;
class Dcs2;

// Everything the host feeds into the machine, as MAME's crusnexo input ports read (active low unless said otherwise)
struct ZeusInputs
{
	uint16_t dips   = 0xffff;   // DS1: USA, coin mode 1, test off, dedicated, motion off, stand up, 32M ROMs, link off, master
	uint16_t system = 0xffff;   // coins, starts, slam, test (0x10), service, volume, coin door, bill
	uint16_t in1    = 0xffff;   // radio (0x02), views 1-4 (0x10..0x80); bits 8-11 are the gear (below)
	int      gear   = 0;        // 0 neutral, 1..4: the H shifter's gears 1-4 (IN1 bits 8-11, active high)
	uint16_t keypad = 0xffff;   // KEYPAD, active low: 3 1 2 . 6 4 5 . 9 7 8 . # * 0
	uint8_t  wheel  = 0x80;     // ANALOG3, 0x10..0xf0
	uint8_t  gas    = 0x00;     // ANALOG2
	uint8_t  brake  = 0x00;     // ANALOG1
};

// what the game writes to the cabinet (MAME's outputs)
struct ZeusOutputs
{
	uint8_t wheel_motor = 0;
	uint8_t lamps = 0;
	uint8_t digits[7] = {};
	uint32_t leds = 0;          // the tachometer's 24 LEDs
};

class MidZeus2
{
public:
	MidZeus2();
	~MidZeus2();

	// version: "exotica-2.4" (crusnexo), "exotica-2.0" (crusnexoa), "exotica-1.6" (crusnexob), "exotica-1.3" (crusnexoc),
	// "exotica-1.0b8764" (crusnexod), "exotica-1.0b8643" (crusnexoe). The zip is MAME's merged crusnexo set.
	bool load_roms(const std::string &zip_path, const std::string &version, std::string &err);
	void reset();
	// emulate until the screen's next VBLANK begins (a picture is finished); false if nothing was shown yet
	bool run_frame();

	ZeusInputs inputs;
	ZeusOutputs outputs;
	// Four cores' worth of work (the Arcade1Up cabinet; set before load_roms): the sound board and the Zeus 2's drawing
	// each on a thread of its own, the main CPU on the caller's. The main CPU waits for the sound board only where it reads
	// it, and gets what the board has at that time of the machine's: runs repeat. The picture (frame_rgb, the GPU sink's
	// calls and on_picture) is made on the drawing's thread, a frame behind at most: frame_sync() before looking at it.
	// The game's waits - for the vertical blank, and the sort of its object list, repeated until the picture's time is
	// up - are skipped. on_audio is called on the sound's thread.
	bool threads = false;
	int zeus_core = -1, dcs_core = -1;   // the cores they are pinned to, -1 any
	std::function<void()> on_picture;    // (threads) a picture is complete, on the drawing's thread
	void frame_sync();
	double dcs_waited() const { return m_dcs_ring ? m_dcs_ring->waited : 0.0; }   // (seconds the main CPU has waited for the sound)
	uint64_t waits_skipped = 0, wait_cycles_skipped = 0, sort_cycles_skipped = 0, reply_cycles_skipped = 0;
	// The power-up without its chip tests (every ROM added up, 250 pictures) and without the empty loop that leaves their
	// screen standing (160 pictures); the TEST menu's own keep both. Set before reset(). See find_chip_tests().
	bool skip_chip_tests = false;
	bool fixed_clock = false;   // the clocks read a fixed date (runs repeat)
	// A correction of the game's program (on unless switched off before reset()): the blink of the item chosen on a menu
	// screen (MANUAL / AUTO on the transmission screen: 8 times two palettes, 6 pictures each) ends when its object no
	// longer is that item. The game goes on to the next screen before the blink is over and gives the object's place to
	// the next screen's objects - on the car selection a block of the floor, which then keeps the blink's green palette
	// (a palette of 36 colours on a texture of 55: green noise in the floor). See find_menu_blink().
	bool fix_menu_blink = true;
	// Full detail at any distance (the launcher's "no level of detail", [video] no_lod; set before reset()): the program
	// in RAM is patched so that no object is drawn from a cruder model when it is far, a far car keeps its wheels,
	// driver and shadow, and its parts are placed as near it. See apply_no_lod(). Off: the game as it is.
	bool no_lod = false;
	// (the recompiler, as MidVUnit's) the program RAM as reset() leaves it with this machine's settings ([0]) and with
	// no_lod the other way: a module made from this run holds the blocks of both
	std::vector<std::vector<uint32_t>> patch_images() const;
	std::vector<std::pair<uint32_t, uint32_t>> patch_sites() const;
	// the patches of no_lod in a copy of the program RAM (n words); the number of sites changed, what was done in log
	static int apply_no_lod(uint32_t *ram, size_t n, std::string *log = nullptr);
	// The draw distance ([video] draw_distance, percent of the original; set before reset(), taken each picture). The track
	// is loaded in sections ahead of the player, as many as the track's script says, and an object is drawn up to a far
	// limit; both are scaled, the object pool is made larger to hold what more sections bring, and the object test gets
	// the true 1/z beyond the end of the game's table. See find_draw_distance(). 100: the game as it is.
	int draw_distance = 100;
	// (tests) the draw distance's state: sections ahead (the game's, the one in use), objects free in the pool (now, the
	// fewest seen since reset), objects the pool was made larger by, pictures the pool's reserve held the loading back,
	// pictures the end of the track's list of sections held it
	struct DrawDistanceState { int game_ahead = 0, ahead = 0, free = 0, free_min = 1 << 30, pool_extra = 0; uint64_t held = 0, past_table = 0, past_far = 0; int32_t depth_max = 0; uint64_t faded = 0, at_end = 0, fx_skipped = 0, ring_sent = 0; };
	DrawDistanceState dd_state;
	// Fade in at the draw distance ([video] distance_fade): the game brings a section's objects in, at once, when they
	// come nearer than its depth limit (draw_distance). With the fade such an object is drawn with the game's own
	// translucency for its first half second, thinner at first - as the game itself fades in most of a new section's
	// objects. See apply_distance_fade(). (tests: dd_state.faded, objects faded in)
	bool distance_fade = false;

	// the picture: the visible area of the CRTC as the game programmed it (always MAME's)
	// The picture to show (the PC version's settings, zeus2_device::set_display): `scale` times the resolution and
	// `margin` columns more of the world on each side. Scale 1, margin 0: the picture above.
	void set_display(int scale, int margin);
	// the GPU renderer (src/video/zeus2_gpu.h): told everything the board draws; nullptr: none
	void set_gpu(zeus2_gpu_sink *g);
	zeus2_device &zeus_device() { return *m_zeus; }
	const uint32_t *display_rgb() const;
	int display_w() const;
	int display_h() const;
	int display_stride() const;
	void set_hud_spread(float f);   // 0 = HUD in the 4:3 centre, 1 = at the screen edges (with the margin)
	// Widescreen: the game's object screen test (find_wide_cull) lets objects through up to `columns` beyond each side
	// of its 512 columns, so the margins are filled; 0 = the game's own test.
	void set_wide_cull(int columns) { m_wide_cull = std::max(0, columns); }
	int screen_w() const { return m_vis_w; }
	int screen_h() const { return m_vis_h; }
	static constexpr int FRAME_STRIDE = 1024;
	const uint32_t *frame_rgb() const { return m_frame.data(); }   // 0x00RRGGBB
	double refresh_hz() const;
	uint64_t frames() const { return m_frames; }
	double emu_seconds() const { return m_sched->time().as_double(); }

	// sound: stereo frames (left, right) at 'rate'
	std::function<void(const int16_t *, int frames, double rate)> on_audio;

	// NVRAM as MAME keeps it: the files "nvram" (the ZPRAM, 0x20000 x 32 bits), "m48t35" (32 KB), "ioasic" (the PIC's 256 bytes)
	bool load_nvram(const std::string &dir);
	bool save_nvram(const std::string &dir) const;

	// diagnostics
	tms320c3x_device &cpu_debug() { return *m_cpu; }
	uint32_t peek(uint32_t a);
	void poke(uint32_t a, uint32_t v);   // (testing: a RAM word, as the program would write it)
	// The operator's adjustments (the service menu's ADJUSTMENTS MENU): adjustment n in the timekeeper's RAM at 4n, four
	// bytes, the highest first (the game's D909 / D92A). At its start the game puts any value outside its range back to
	// the default. Used by the game program for the launcher's Game settings (Settings::adjustments_exotica).
	// Linked cabinets (the FireWire link between them; fw_* in midzeus2.cpp). `link` is the room's transport (the V-Unit
	// games' machine/vunit_comm.h: one game hosts, the others join): started by the program, polled by run_frame. The
	// cabinets on the bus are those heard from in the last seconds; whenever they change, or a game asks for it, every
	// cabinet's PHY goes through a bus reset, and the cabinet with link ID 1 (the master) is the root. The cabinet
	// number is the DIP switches' (Link on, Linking I.D.).
	VunitComm link;
	int link_cabinet() const;           // 1..4 by the DIP switches, 0 with Link off
	int link_nodes() const;             // cabinets on the bus, this one included
	uint64_t fw_packets_out = 0, fw_packets_in = 0, fw_bus_resets = 0;
	uint64_t fw_blocks_given = 0, fw_blocks_state = 0, fw_blocks_dropped = 0, fw_blocks_joined = 0;   // (the master's answers for the slaves: their blocks, their state only, blocks lost)
	uint64_t link_places_sent = 0, link_places_used = 0;   // (the master's places for all: sent, and taken in this game)
	uint32_t adjustment(int n) const;
	void set_adjustment(int n, uint32_t v);
	uint64_t cpu_cycles() const { return m_exec->total_cycles(); }   // (since the CPU's last reset)
	Dcs2 *dcs() { return m_dcs.get(); }
	zeus2_device &zeus() { return *m_zeus; }

private:
	// bus
	static uint32_t bus_read_thunk(void *c, offs_t a) { return static_cast<MidZeus2 *>(c)->bus_read(a); }
	static void bus_write_thunk(void *c, offs_t a, uint32_t d) { static_cast<MidZeus2 *>(c)->bus_write(a, d); }
	uint32_t bus_read(offs_t a);
	void bus_write(offs_t a, uint32_t d);
	void map_bank();
	struct DcsItem { msched::attotime at; int kind = 0, data = 0; };   // 0 only the time, 1 the reset line, 2 a word, 3 the acknowledge, 4 the time, or as far as a word for the main CPU
	std::unique_ptr<msched::scheduler> m_dcs_sched;                     // (threads) the sound board's own time
	std::unique_ptr<RingWorker<DcsItem>> m_dcs_ring;
	msched::timer *m_dcs_stop = nullptr;
	DcsItem m_dcs_item;
	bool m_dcs_stopped = false;
	uint32_t m_dcs_mark = 0;
	msched::attotime m_dcs_told;                                        // (the main CPU's) the time last sent
	void dcs_run(const DcsItem &it);
	void dcs_post(int kind, int data) { m_dcs_told = now(); m_dcs_ring->push({m_dcs_told, kind, data}); m_dcs_ring->flush(); }
	void dcs_catch_up() { dcs_post(0, 0); m_dcs_ring->sync(); }
	uint32_t m_wait_at = ~0u, m_wait_word = 0;                          // the main loop's wait for the vertical blank
	void find_wait();
	bool wait_hook();
	uint32_t m_sort_at = ~0u, m_sort_head = 0;                          // the object list's sort, which goes on until the picture's time is up
	bool m_sort_done = false;                                           // (the pass before this one found nothing to do either)
	int m_sort_icount = 0;
	msched::attotime m_sort_slice;
	bool sort_hook();
	uint32_t m_reply_at[2] = {~0u, ~0u}, m_reply_pc = 0;                // the loops that wait for a word of the sound board
	int m_reply_icount = 0, m_reply_poll = 0;
	msched::attotime m_reply_slice = msched::attotime::never;
	bool reply_hook();
	uint32_t m_tests_at[2] = {}, m_tests_word[2][2] = {}, m_tests_pause = ~0u;   // the lists of chips, their words 0 and 6; the loop after them
	void find_chip_tests();
	void chip_tests_back();
	msched::attotime now() const { return m_sched->time(); }

	// the TMS320C32's peripheral registers (MAME's tms320c32_control_r / _w)
	uint32_t c32_control_r(uint32_t off);
	void c32_control_w(uint32_t off, uint32_t data);

	// disk ASIC JR, disk ASIC
	uint32_t disk_asic_jr_r(uint32_t off);
	void disk_asic_jr_w(uint32_t off, uint32_t data);
	uint32_t disk_asic_r(uint32_t off);
	void disk_asic_w(uint32_t off, uint32_t data);

	// I/O ASIC and its PIC (midwayic.cpp)
	uint32_t ioasic_r(uint32_t off);
	void ioasic_w(uint32_t off, uint32_t data);
	void ioasic_update_irq();
	uint16_t ioasic_fifo_status() const;
	uint8_t pic_status_r();
	uint8_t pic_read();
	void pic_write(uint8_t data);
	void pic_generate_serial();

	// M48T35 timekeeper (timekpr.cpp)
	uint8_t tk_read(uint32_t off);
	void tk_write(uint32_t off, uint8_t data);
	void tk_tick();
	void tk_counters_to_ram();
	void tk_counters_from_ram();

	// FireWire link (tsb12lv01a.cpp) and PHY (ibm21s850.cpp)
	uint32_t fw_read(uint32_t off);
	void fw_write(uint32_t off, uint32_t data);
	void fw_check_interrupts();
	void fw_poll();                     // the transport: what arrived, the hello, the cabinets on the bus
	void fw_bus_reset();                // this PHY's bus reset: node numbers anew, PHRST
	void fw_atf_end();                  // a packet written into the ATF is complete: onto the bus
	void fw_send_raw(uint8_t kind, const uint32_t *q, size_t n);
	void fw_deliver(int from, const std::vector<uint32_t> &q);   // a packet from the bus into the GRF
	bool fw_master_take(int from, const std::vector<uint32_t> &q);   // (the master: a slave's packet it keeps for its questions)
	void fw_master_answer(const std::vector<uint32_t> &p);           // (the master: the slaves' answers to what it has sent)
	void fw_flush();                    // what fw_send_raw has gathered: out as one of the transport's packets
	void fw_update_irq();
	void phy_reset_tick(int32_t param);

	// crusnexo's own
	void leds_w(uint32_t off, uint32_t data);
	uint32_t analog_r(uint32_t off);

	void vsync_changed(int state);
	void host_time(struct tm &t) const;

	std::unique_ptr<tms320c3x_device::bus_t> m_bus;
	std::unique_ptr<tms320c3x_device> m_cpu;
	std::unique_ptr<zeus2_device> m_zeus;
	std::unique_ptr<Dcs2> m_dcs;

	// memory
	std::vector<uint32_t> m_ram0, m_ram1;     // 0x000000 and 0x400000, 0x40000 words each
	std::vector<uint32_t> m_code_orig;        // the program's words as the ROM has them, before the settings' patches (recomp_pristine)
	std::vector<uint32_t> m_iram;             // the C32's 512 words at 0x87fe00 (the whole page 0x87f000 is backed)
	std::vector<uint32_t> m_maindata;         // 0xa00000-0xbfffff, and the RAM's image at reset
	std::vector<uint32_t> m_banked;           // 0xc00000-0xffffff: three banks of 0x400000 words
	std::vector<uint16_t> m_dcs_rom;
	std::vector<uint32_t> m_nvram;            // ZPRAM, 0x20000 words
	uint32_t m_unmapped_page[tms320c3x_device::PAGE_WORDS];
	int m_bank = 0;

	// time: MAME's scheduler (src/emu/mame_sched.h). The devices execute in MAME's order (the TMS320C32, then the sound
	// board's ADSP), and every timer MAME runs for this machine is there, as each one bounds the time slices.
	static constexpr uint32_t CPU_CLOCK = 60000000;   // XTAL(60'000'000); the TMS320C32 takes two clocks a cycle
	std::unique_ptr<msched::scheduler> m_sched;
	msched::exec_device *m_exec = nullptr;
	std::unique_ptr<msched::screen> m_screen;
	msched::timer *m_sound_update_timer = nullptr;   // sound_manager's update, 50 Hz
	msched::timer *m_c32_timer[2] = {};              // midzeus_state's m_timer (never fire: their elapsed time is the count)
	msched::timer *m_tk_timer = nullptr;             // the timekeeper's second
	msched::timer *m_tk_watchdog_timer = nullptr;
	msched::timer *m_phy_reset_timer = nullptr;      // the IBM21S851's reset circuit
	msched::timer *m_pic_time_timer = nullptr;       // the serial PIC2's time-write window
	uint64_t m_frames = 0;
	bool m_frame_done = false;

	// the menu blink (fix_menu_blink): the loop's head and the place after its first wait, and the object it blinks
	void find_menu_blink();
	bool menu_blink_hook();
	uint32_t m_blink_head = ~0u, m_blink_second = ~0u, m_blink_end = ~0u;
	uint32_t m_blink_obj = 0, m_blink_tex = 0, m_blink_model = 0;
	// linked places (link_places_hook): where the game stores its place among all cars and among the linked players,
	// the car list's head; the master's places for cabinets 1..4 (0 none) and when this cabinet had them
	void find_link_places();
	bool link_places_hook();
	void link_places_rank(uint32_t own);
	// the car list's head; the master's places for cabinets 1..4 (0 none) and when this cabinet took them; places waiting
	// for the moment at which all cabinets take them; the smallest shift of the host clocks seen in the master's places
	// (master to here, ms; a window of three seconds and the one before), and the master's time there and back to each slave
	void link_places_tick();
	struct LpMin { int64_t cur = INT64_MAX, prev = INT64_MAX; uint64_t start = 0; void add(int64_t v, uint64_t now); int64_t get() const { return std::min(cur, prev); } };
	struct LpWait { uint32_t at; uint8_t overall[4], linked[4]; };   // (at: host time in ms)
	uint32_t m_lp_overall_at = ~0u, m_lp_linked_at = ~0u, m_lp_list = 0, m_lp_overall_word = 0, m_lp_linked_word = 0;
	uint8_t m_lp_overall[4] = {}, m_lp_linked[4] = {};
	uint64_t m_lp_frame = 0, m_lp_ran = 0;
	bool m_lp_have = false;
	std::deque<LpWait> m_lp_wait;
	LpMin m_lp_shift, m_lp_rtt[5];
	// the object screen test's left edge (the picture's centre column, 256) and right edge (511) (set_wide_cull)
	void find_wide_cull();
	void apply_wide_cull();
	uint32_t m_cull_centre = 0, m_cull_right = 0, m_cull_centre_word = 0, m_cull_right_word = 0;
	int m_wide_cull = 0;
	// the draw distance (draw_distance): the words of the section loader (sections ahead, the player's section, the next
	// section to load), the depth at which a section's objects are brought in, the object test's far limit and the clamp of its 1/z table, the object pool's free count; the
	// hooks in the object test and at the end of the pool's set-up; the game's own values of the two scaled words
	void find_draw_distance();
	void apply_draw_distance();
	bool dd_kz_hook();
	bool dd_pool_hook();
	bool df_hook();
	uint32_t m_dd_ahead = 0, m_dd_player = 0, m_dd_next = 0, m_dd_far = 0, m_dd_near = 0, m_dd_free = 0, m_dd_clamp = 0, m_dd_objsize = 0;
	uint32_t m_dd_list = 0;   // the word holding the place in the track's list of sections the loader reads next (2.4: $0597)
	uint32_t m_dd_kz_at = ~0u, m_dd_pool_at = ~0u, m_df_at = ~0u;
	// The track effect (2.4: an object of type 26FF calls DE91, which takes an entry of a table of 50 that only some
	// tracks' environment routines set up by calling DE55; each of them first stores the environment word $1165).
	// Elsewhere such objects lie only behind the race's end, in sections the game's own distance never loads; a longer
	// distance loads them and the effect read an unset table (object addresses over the interrupt vectors). The hooks:
	// the setup marks the table set up, a store into the environment word (a track's environment routine, before it
	// may call the setup) unmarks it; on a track without it the effect is not made, as when the table is full.
	uint32_t m_fx_at = ~0u, m_fx_setup_at = ~0u;
	std::vector<uint32_t> m_fx_env_at;   // the stores into the environment word
	bool m_fx_ready = false;
	static constexpr int kFxHook = 7, kFxStores = 32;   // hook slots 7 (the maker), 8 (the setup), 9 on (the stores)
	bool fx_hook();

	// The ring of commands for the Zeus (2.4: 2000h words, its next free word at $046E, the next to send at $046D): the

	// object loop writes, an interrupt (B66D) sends up to 77h words a time while the Zeus takes them. The game never looks

	// whether the ring is full - its own pictures need up to about 7,700 words. With more drawn (draw distance, full

	// detail, wide picture: 22,000) the loop wrote over words not yet sent and the Zeus read the rest out of step (a

	// palette taken for a microcode, the models' words for commands, the program lost). A hook at the loop's head (2.4:

	// 6858, before each object) sends the words written so far, as the interrupt would, once more than half the ring

	// waits. Only with one of those settings on.

	uint32_t m_ring_at = ~0u, m_ring_w = 0, m_ring_r = 0;

	static constexpr int kRingHook = kFxHook + 2 + kFxStores;   // hook slot 41
	static constexpr int kWaitHook = kRingHook + 1;   // (and the sort's, the wait for the sound board's, the next)

	void find_ring();

	bool ring_hook();

	uint32_t m_dd_ahead_game = 0, m_dd_ahead_written = ~0u, m_dd_far_game = 0, m_dd_far_written = ~0u, m_dd_near_game = 0, m_dd_near_written = ~0u;
	// the fade at the draw distance (distance_fade): the hook after an object is brought in, the four lists the game draws
	// (their heads), the objects in them, and those being faded in (their model, the upper half of their word 10h before,
	// how far they are faded in: the game's source weight, 8..F7h)
	void apply_distance_fade();
	uint32_t ram_word(uint32_t a) const;
	void ram_store(uint32_t a, uint32_t v);
	uint32_t m_df_lists[4] = {};
	std::unordered_set<uint32_t> m_df_now;
	struct DfObj { uint32_t model, upper, alpha; };
	std::unordered_map<uint32_t, DfObj> m_df;

	// the picture
	std::vector<uint32_t> m_frame;
	std::vector<uint32_t> m_hd_frame;   // (set_display)
	int m_hd_stride = 0;
	int m_vis_w = 512, m_vis_h = 400;
	bool m_shown = false;

	// board registers
	uint32_t m_c32_control[0x80] = {};
	uint32_t m_disk_asic_jr[0x10] = {};
	uint32_t m_disk_asic[0x10] = {};
	bool m_cmos_protected = true;
	int m_fw_int_enable = 0, m_fw_int = 0;
	uint8_t m_keypad_select = 0;
	uint8_t m_leds_select = 0;

	// I/O ASIC
	uint32_t m_io_reg[16] = {};
	bool m_io_shuffle_active = false;
	std::atomic<uint16_t> m_io_sound_irq{0x0080};
	bool m_io_irq = false;
	// its PIC (midway_serial_pic2_device and its base)
	uint8_t m_pic_data[16] = {};
	uint16_t m_pic_latch = 0;
	msched::attotime m_pic_latch_expire;
	uint8_t m_pic_state = 0, m_pic_index = 0, m_pic_total = 0, m_pic_nvram_addr = 0, m_pic_time_index = 0;
	uint8_t m_pic_buffer[0x10] = {};
	uint8_t m_pic_nvram[0x100] = {};
	uint8_t m_pic_time_buf[0x10] = {};
	bool m_pic_time_just_written = false;
	static constexpr int PIC_UPPER = 472, PIC_YEAROFFS = 99;

	// timekeeper
	std::vector<uint8_t> m_tk;
	uint8_t m_tk_control = 0, m_tk_seconds = 0, m_tk_minutes = 0, m_tk_hours = 0, m_tk_day = 0, m_tk_date = 0, m_tk_month = 0, m_tk_year = 0;

	// FireWire
	uint32_t m_fw_version = 0, m_fw_node_address = 0, m_fw_ctrl = 0, m_fw_int_status = 0, m_fw_int_mask = 0, m_fw_cycle_timer = 0;
	uint32_t m_fw_isoch_port_num = 0, m_fw_fifo_ctrl = 0, m_fw_diag_ctrl = 0, m_fw_phy_access = 0, m_fw_atf_status = 0, m_fw_itf_status = 0, m_fw_grf_status = 0;
	uint8_t m_phy_regs[0x10] = {};
	std::vector<uint32_t> m_atf;                       // the packet being written into the ATF
	std::deque<std::pair<uint32_t, bool>> m_grf;        // the GRF: quadlets, true at a packet's first
	double m_fw_seen[5] = {};                          // (host clock) when each cabinet was last heard
	uint8_t m_fw_members = 0;                          // the cabinets on the bus (bit c-1)
	uint64_t m_fw_hello_frame = 0;
	uint32_t m_fw_poll_reads = 0;
	struct FwRx { int from, via; uint32_t sframe; std::vector<uint32_t> q; };   // (a packet arrived: its cabinet, who sent it, the sender's picture, its quadlets)
	std::deque<FwRx> m_fw_rx;                          // (arrived, not yet in the GRF, in order: fw_poll)
	uint32_t m_fw_rx_sframe[5] = {};                   // (the sender's picture last put into the GRF)
	double m_fw_wall0 = 0, m_fw_emu0 = 0;               // (the clock and the machine's time when the picture began)
	bool m_fw_grf_drained = true;                      // (the game has found the GRF empty since then)
	struct FwBlock { uint32_t len; std::vector<std::vector<uint32_t>> packets; std::vector<uint32_t> data; };   // (a slave's 6 and 9s)
	std::deque<FwBlock> m_fw_blocks[5];                // (the master: each slave's blocks not yet asked for)
	std::vector<uint32_t> m_fw_state[5];               // (the master: each slave's messages 2 and 3 of its last block)
	std::vector<uint8_t> m_fw_out;                     // (gathered for the transport, fw_send_raw)

	std::string m_version;
};
