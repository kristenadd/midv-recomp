// Atari / Midway Seattle board with the widget board (California Speed, 1998): QED R5000 at 150 MHz, Galileo GT64010 system
// controller (PCI host, DRAM, chip selects, timers, DMA), National PC87415 IDE controller with the game's hard disk, 3dfx
// Voodoo 1 (2 MB frame buffer, 4 MB texture memory), DCS2 sound on an ADSP-2115, Midway's I/O ASIC with the security PIC,
// the widget board (analog inputs through an ADC0848, the wheel motor and lamps, an SMC91C94 Ethernet chip). Behaviour
// follows MAME's seattle.cpp, gt64xxx.cpp, midwayic.cpp and the devices they use (BSD-3-Clause, copyright-holders: Aaron
// Giles, Ted Green); a standalone re-implementation for the PC port.
#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <deque>

#include "../emu/mame_sched.h"
#include "../emu/ring_worker.h"
#include "vunit_comm.h"

namespace mips { class Mips3; }
class Dcs2;
class ChdReader;
class PciIde;
class voodoo1_device;
struct SeattleSmc;

// what the host feeds in, as MAME's calspeed input ports read (active low unless said otherwise)
struct SeattleInputs
{
	uint16_t dips   = 0xffff;   // DIPS: 0x0040 boot ROM test, 0x0010 Obsidian manufacturing test
	uint16_t system = 0xffff;   // coin 1 0x01, coin 2 0x02, start 0x04, tilt 0x08, test 0x10, service 0x40, volume down 0x800 / up 0x1000
	uint16_t in1    = 0xffff;   // radio 0x02, views 1-3 0x10/0x20/0x40; bits 12-15: the gear (below)
	int      gear   = 0;        // 0 neutral, 1..4: the H shifter (IN1 bits 12-15, active high)
	uint16_t in2    = 0xffff;
	uint8_t  analog[8] = { 0x80, 0x00, 0x00, 0x80, 0x80, 0x80, 0x80, 0x80 };   // AN0 wheel (0x10..0xf0), AN1 gas, AN2 brake
};

// what the game writes to the cabinet
struct SeattleOutputs
{
	uint8_t wheel_motor = 0;    // output mode 4: the wheel motor, a signed byte
	int8_t wheel_force = 0;     // (MAME's m_wheel_force = ~motor)
	uint16_t lamps = 0;         // output mode 5
	uint8_t status_leds = 0;
	uint64_t motor_writes = 0;
};

class Seattle
{
public:
	Seattle();
	~Seattle();

	// version "calspeed-2.1a" (calspeed), "calspeed-1.0r8" (calspeeda), "calspeed-1.0r7a" (calspeedb): the zip is MAME's
	// calspeed set (boot ROM, sound ROM), the CHD the game's disk (roms/calspeed/<name>.chd beside the zip in MAME's layout)
	bool load(const std::string &zip_path, const std::string &chd_path, const std::string &version, std::string &err);
	void reset();
	// emulate until the screen's next VBLANK begins; false if nothing was shown yet
	bool run_frame();

	SeattleInputs inputs;
	SeattleOutputs outputs;

	// the picture the Voodoo shows (0x00RRGGBB)
	const uint32_t *frame() const { return m_frame.data(); }
	int frame_w() const { return m_frame_w; }
	int frame_h() const { return m_frame_h; }
	int frame_stride() const { return FRAME_STRIDE; }
	static constexpr int FRAME_STRIDE = 1024;
	double refresh_hz() const;
	uint64_t frames() const { return m_frames; }
	double emu_seconds() const { return m_sched->time().as_double(); }

	std::function<void(const int16_t *, int frames, double rate)> on_audio;

	// NVRAM: the CMOS (0x20000 bytes), the PIC's 256 bytes; the disk's written sectors are kept apart (disk_overlay)
	std::vector<uint8_t> cmos_image() const;
	void set_cmos_image(const std::vector<uint8_t> &d);
	// the save as a folder, as MAME keeps it: "nvram" (the CMOS), "ioasic" (the PIC's memory) and "disk.dif" (the sectors
	// the game wrote to its disk: each a 4-byte LBA and 512 bytes). load_nvram: false when none of them was there.
	bool load_nvram(const std::string &dir);
	bool save_nvram(const std::string &dir) const;
	// Linked cabinets: the widget board's Ethernet (the SMC91C94, seattle.cpp) on the room's transport, the V-Unit games'
	// (machine/vunit_comm.h: one game hosts, the others join; docs/NETWORK.md). Started by the program; while it is
	// active every frame the game sends goes to the other cabinets and theirs come in, polled every millisecond of the
	// game's time. Counts for the tests.
	VunitComm link;
	// The board's serial number (the PIC's), moved by this many tens: set before load(), or by set_serial before reset().
	// The game makes its Ethernet address from it (00:A0:AF and three bytes of the serial): two cabinets with the same
	// serial have the same address, and each takes the other's frames for its own - linked cabinets need their own.
	uint32_t serial_offset = 0;
	void set_serial(uint32_t offset) { serial_offset = offset; pic_generate_serial(); }
	uint64_t ether_frames_out = 0, ether_frames_in = 0, ether_frames_dropped = 0;
	uint64_t ether_waits = 0, ether_catchups = 0;   // (pictures a sender's frames were held for one more; two given at once)
	bool ether_paced = true;   // (tests: false hands every frame to the chip as it arrives)
	FILE *ether_log = nullptr;   // (tests: every frame sent and taken, its time and bytes)
	// the CMOS's words, for the operator options the game program writes into it before a start (machine/calspeed_options.h)
	uint32_t *cmos_words() { return m_cmos.data(); }

	// The sound board apart from the main CPU (an experiment, docs/CALSPEED.md; set before load()): 0 off, both on one
	// scheduler as in MAME; 1 on a scheduler of its own; 2 the same on a thread of its own, kept on sound_core. In 1 and 2 the
	// board is told what the main CPU did with its times, and runs in steps of kSoundStep behind it. sound_ahead false: the
	// main CPU waits for it at every access (loading, where it hands over a word at a time); true: it sees the board's
	// side as it was one step before, and never waits for the step that runs. 1 and 2 give the same game, whatever the
	// threads' speed; both differ from 0 in when the board's answers arrive.
	int sound_split = 0, sound_core = -1;
	void set_sound_ahead(bool on) { m_snd_ahead = on; }
	void settle();                    // until the threads have done everything handed to them
	double sound_waited() const { return m_snd_ring ? m_snd_ring->waited : 0.0; }

	mips::Mips3 &cpu() { return *m_cpu; }
	Dcs2 *dcs() { return m_dcs.get(); }   // the sound board (its ADSP-2115: recompiled as the other games' sound programs)
	voodoo1_device &voodoo() { return *m_voodoo; }
	PciIde &ide() { return *m_ide; }
	msched::scheduler &sched() { return *m_sched; }
	uint32_t peek32(uint32_t phys);
	uint8_t *ram() { return m_ram.data(); }
	size_t ram_size() const { return m_ram.size(); }
	std::string stopped_reason() const;
	std::string debug_state() const;   // (tests) the PCI stall, the CPU's suspension, interrupt lines
	uint64_t unmapped_reads = 0, unmapped_writes = 0;
	bool trace_unmapped = false;
	bool fixed_clock = false;
	bool trace_io = false;     // print the sound (DCS) and disk (IDE) traffic with times, to compare with MAME (tools: --trace-io)

	// ---- the PC version's changes to the game (2.1a; docs/CALSPEED.md "The game's code") ----
	// Widescreen: `columns` more of the world on each side of the 512 (0: the cabinet's 4:3). The game's projection is
	// widened at its entry (set_projection, 0x80024A10): the field of view and the width by (512 + 2 columns) / 512, the
	// x offset by -columns, so scale and centre stay and the game sends the margins. Any time; the next 3D picture has it.
	void set_wide_columns(int columns) { m_wide_columns = columns < 0 ? 0 : columns; }
	int wide_columns() const { return m_wide_columns; }
	// Full detail at any distance: the cars' models are drawn at their first level of detail (draw_car, 0x8004F214, picks
	// the first level whose distance lies beyond the car; the first level's distance is made endless while on, the game's
	// own given back when off). Past the last level the game draws no car at all (3000 / 4300 units): with this on every
	// car is drawn at any distance.
	bool no_lod = false;
	// The extra work of these changes (more cars, more detail, more of the world at the sides) takes the board's CPU longer
	// than its frame: the race drew 40 % fewer pictures with no_lod at the board's clock. While a race runs with a change
	// on, the CPU gets twice its instructions in the same time (Mips3::overclock_q4; 1.5 times was enough, measured
	// 17 Dec 2026), as the V-Unit games' auto_overclock, and the Voodoo takes no time for the pixels of the widescreen's
	// margins (voodoo1_device::set_pixel_time). Off: the board's clock.
	bool auto_overclock = true;
	// A game picture every frame in the race. The game draws as fast as the board lets it: on the board a picture every
	// second frame, in busy scenes every third (docs/CALSPEED.md "Performance"), and its own clock, not the pictures,
	// moves the race. While a race runs, the board works four times as fast between two refreshes - the CPU's
	// instructions (Mips3::overclock_q4 16) and the Voodoo's time for what it works off (voodoo1_device::set_work_time) -
	// so the picture is done before every vblank; the refresh, the timers and the game's clock stay the board's. Four
	// times: at three, one picture in 300 still took two frames; at six and eight single pictures took longer (18 Dec
	// 2026). Goes before auto_overclock. Two things of the game were made for fewer pictures and go with it:
	// - The computer's cars are moved every second frame only (five of the nine a turn, 8001BD5C). For every picture the
	//   game carries their position on to the picture's time, but not their turn - a car rolling through the air turned
	//   30 times a second - and for a car in the air with the speed it last drove at, which threw it forward and back by
	//   17 units every frame. hook_car_pose carries the turn on as well, and a car in the air by its own movement. (With
	//   a picture every second frame every picture shows the same one of the two.)
	// - The corners of the 3D view are rounded to an eighth of a pixel before the textures' slopes are worked out. On the
	//   sky, whose far edge is almost infinitely far away, that moved the clouds by up to a third of a pixel to and fro
	//   from one picture to the next. hook_fine_corners makes the step 1/1024.
	bool full_rate = false;
	// The game's copy routine (8007FF40, a megabyte a frame in a race: a sixth of the CPU's instructions) copies eight
	// bytes per turn of a six-instruction loop. The turns the CPU would run one after the other anyway - plain memory on
	// both sides, cycles left in the slice - are done as one copy, with the registers, the cycles and the block count as
	// after those turns; the last turn and everything else is the game's code. false: every turn as code (tests).
	bool fast_copy = true;
	// The player races, from the start lights to the race's end, by the game's phase (below; the attract mode's demo race is
	// 0 to 2). Measured on all 14 tracks and in continued races, 19 Dec 2026. (Not by the words used until then: 0x806E1DF8 == 3
	// with 0x806E3C70 set is not true on Monterey Bay, Highway 1, Yosemite and Mt Shasta and only later in the race on San
	// Diego and Mojave Desert - no picture every frame, the HUD in the middle, no Modern force feedback there. 0x806E3EF4 is 1
	// only in a game started from the attract mode, 0x800FA528 stays 0 always.)
	bool racing() const { const uint32_t p = phase(); return p == 11 || p == 12 || p == 13 || p == 15; }
	// The game's phase (80019C28 sets it; 8001E1D8's table runs it): 11 the start lights, 12 the race, 15 over the finish line and 13 out of time
	// - racing() stays true in both for some seconds, the 3D picture goes on - 16 the initials, 2 the records, 4 the track
	// selection.
	uint32_t phase() const { return ram32(0x80701D80); }
	// The race's HUD is drawn: racing() and phase 10, which a linked race has before the start lights (it waits for the other
	// cabinets there, the HUD already up - its first pictures had the HUD at the 4:3 places, the user, 20 Dec 2026). Alone the
	// game goes from 9 to 11.
	bool hud_up() const { return racing() || phase() == 10; }
	bool race_over() const { return racing() && (phase() == 15 || phase() == 13); }
	// the game's code where the changes go in is the 2.1a program (checked by its words); false: another program
	bool enhancements_supported();
	// the CPU calls these at the entries (mips3 PC hooks, installed by load)
	void hook_set_projection();
	void hook_draw_car();
	void hook_small_triangle(float sign);
	void hook_net_retry();
	void hook_copy_loop();
	void hook_car_pose();
	void hook_fine_corners(int reg);
	void hook_fine_clipped();

private:
	// ---- the physical bus (CPU side) ----
	uint32_t bus_read(uint32_t pa, uint32_t mask);
	void bus_write(uint32_t pa, uint32_t data, uint32_t mask);
	void map_cpu_space();

	// ---- GT64010 ----
	uint32_t gt_reg_r(uint32_t off);
	void gt_reg_w(uint32_t off, uint32_t data, uint32_t mask);
	void gt_update_irqs();
	void gt_timer_cb(int which);
	void gt_perform_dma();
	int gt_dma_fetch_next(int which);
	uint32_t proc_window_start(int lo) const { return m_reg[lo] << 21; }
	uint32_t proc_window_end(int lo) const { return (((m_reg[lo] & ~0x7fu) | (m_reg[lo + 2] & 0x7f)) << 21) | 0x1fffff; }
	uint32_t sub_window_start(int proc_lo, int lo) const { return ((m_reg[proc_lo] & ~0x7fu) << 21) | ((m_reg[lo] & 0xff) << 20); }
	uint32_t sub_window_end(int proc_lo, int lo) const { return ((m_reg[proc_lo] & ~0x7fu) << 21) | ((m_reg[lo + 1] & 0xff) << 20) | 0xfffff; }
	// a DMA address: 0 cpu space, 1 PCI I/O, 2 PCI memory; -1 none
	int dma_space(uint32_t addr) const;
	uint32_t space_read32(int space, uint32_t addr);
	void space_write32(int space, uint32_t addr, uint32_t data);
	uint8_t space_read8(int space, uint32_t addr);
	void space_write8(int space, uint32_t addr, uint8_t data);
public:
	void pci_stall(int state);
private:

	// ---- PCI ----
	uint32_t pci_config_read(uint32_t addr, uint32_t mask);
	void pci_config_write(uint32_t addr, uint32_t data, uint32_t mask);
	uint32_t pci_mem_read(uint32_t addr, uint32_t mask);
	void pci_mem_write(uint32_t addr, uint32_t data, uint32_t mask);
	uint32_t pci_io_read(uint32_t addr, uint32_t mask);
	void pci_io_write(uint32_t addr, uint32_t data, uint32_t mask);
	struct PciFunc { uint32_t main_id, pclass, subsystem; uint8_t revision; uint16_t command = 0, command_mask = 0x01bf, status = 0; uint8_t intr_line = 0xff, intr_pin = 0; };
	PciFunc m_gt_pci{ 0x11ab0146, 0x060000, 0, 0x03 }, m_vd_pci{ 0x121a0001, 0x000000, 0, 0x02 };
	uint32_t m_vd_bar0 = 0xffffffff;   // (MAME's bank adr starts at -1: unmapped)
	uint32_t m_vd_pcictrl[8] = {};
	uint32_t m_config_address = 0;
	uint32_t generic_config_read(PciFunc &f, int reg);
	void generic_config_write(PciFunc &f, int reg, uint32_t data, uint32_t mask);

	// ---- the board's own registers (CS3) ----
	uint32_t cs_read(int cs, uint32_t off, uint32_t mask);
	void cs_write(int cs, uint32_t off, uint32_t data, uint32_t mask);
	void update_vblank_irq();
	void vblank_assert(int state);
	void interrupt_config_w(uint32_t data, uint32_t mask);
	void update_widget_irq();
	void analog_port_w(uint32_t data);
	void output_w(uint32_t data);

	// ---- I/O ASIC (midway_ioasic_device) ----
	uint32_t ioasic_r(uint32_t off);
	void ioasic_w(uint32_t off, uint32_t data, uint32_t mask);
	void ioasic_reset();
	void ioasic_update_irq();
	uint16_t ioasic_fifo_status(uint32_t bytes) const;
	void ioasic_fifo_reset(int state);
	void ioasic_fifo_w(uint16_t data);
	uint16_t ioasic_fifo_r();

	// ---- the sound board apart (sound_split) ----
	static constexpr int kSoundStep = 200;   // microseconds
	enum SndKind { SND_STEP, SND_RESET, SND_DATA, SND_READ, SND_ACK, SND_FIFO, SND_FIFO_RESET };
	struct SndItem { msched::attotime at; uint32_t kind, data; };
	struct SndState { uint32_t step = 0, taken = 0; uint16_t irq = 0x80, latch = 0x0c00, data2 = 0, out = 0; };
	void snd_post(SndKind kind, uint32_t data = 0);
	void snd_run(const SndItem &it);         // (the board's side)
	void snd_until(uint32_t mark);           // the board has done the items before mark
	void snd_adopt(const SndState &s);
	void snd_step();                         // (the main CPU's timer)
	void snd_catch_up();
	void snd_irq();
	uint32_t snd_fifo_bytes() const { return m_snd_put - m_snd_v.taken; }
	bool m_snd_ahead = false;
	std::unique_ptr<msched::scheduler> m_snd_sched;
	msched::timer *m_snd_stop = nullptr, *m_snd_timer = nullptr;
	SndItem m_snd_item{};
	bool m_snd_stopped = false;
	SndState m_snd_said[4];                  // the board's state at the end of the last steps
	uint32_t m_snd_board_put = 0, m_snd_board_taken = 0;   // (the board's side) FIFO words in all
	uint16_t m_snd_board_irq = 0x80;
	SndState m_snd_v;                        // (the main CPU's side) as it sees the board
	uint32_t m_snd_put = 0, m_snd_step = 1, m_snd_mark = 0, m_snd_count = 0;
	uint32_t m_snd_in_step = 0, m_snd_out_step = 0, m_snd_fifo_step = 0;   // the step of its last write to each: older news of it do not count
	std::deque<SndItem> m_snd_queue;         // (1: what the board has not done yet)
	std::unique_ptr<RingWorker<SndItem>> m_snd_ring;
	void pic_generate_serial();
	uint8_t pic_status_r();
	uint8_t pic_read();
	void pic_write(uint8_t data);
	void pic_reset();

	void set_irq(int line, int state);

	std::unique_ptr<msched::scheduler> m_sched;
	msched::exec_device *m_exec = nullptr;
	std::unique_ptr<mips::Mips3> m_cpu;
	std::unique_ptr<voodoo1_device> m_voodoo;
	std::unique_ptr<PciIde> m_ide;
	std::unique_ptr<ChdReader> m_chd;
	std::unique_ptr<Dcs2> m_dcs;
	std::unique_ptr<SeattleSmc> m_smc;
	msched::timer *m_link_timer = nullptr;
	void ether_send(const uint8_t *frame, int length);
	void ether_poll();
	uint8_t m_link_sender = 0;   // (this game's mark on its packets, the cabinet's number: the frames are put together again by it)
	uint16_t m_link_seq = 0;
	struct Partial { uint16_t seq = 0, length = 0; uint8_t have = 0, count = 0; uint32_t frame = 0; std::vector<uint8_t> data; };
	std::unordered_map<uint8_t, Partial> m_link_partial;
	struct Arrived { uint32_t frame; double at; std::vector<uint8_t> data; };   // (a whole frame, its sender's picture)
	std::unordered_map<uint8_t, std::deque<Arrived>> m_link_rx;
	uint32_t m_vblanks = 0;
	void ether_deliver();
	uint8_t m_link_own[6] = {};   // (this game's Ethernet address, from its own frames)
	std::unordered_map<uint8_t, std::vector<uint8_t>> m_link_answer;   // (the last answer of each car to a message)
	void ether_answer_late();
	// START with linked cabinets: one at a time opens a race, the host decides (link_start_button)
	enum class StartButton : uint8_t { Free, Waiting, Given, Passed } m_start_button = StartButton::Free;
	uint32_t m_start_at = 0, m_start_joined = 0, m_start_given_at = 0;
	uint8_t m_start_given = 0;   // (host: the cabinet that may open a race, 0 nobody)
	bool m_start_mine = false;
	void link_start_message(uint8_t what, uint8_t cabinet);
	void link_start_button();
	bool link_start_waits() const;
	bool link_start_held() const;
	uint32_t link_start_input(uint32_t system) const;

	std::vector<uint8_t> m_ram;             // SIMM 0: 8 MB
	std::vector<uint8_t> m_rom;             // boot ROM, 512 KB at 0x1fc00000
	std::vector<uint8_t> m_update;          // the update region, 1 MB of 0xff at 0x1fd00000
	std::vector<uint16_t> m_dcs_rom;
	std::vector<uint32_t> m_cmos;           // 0x8000 words
	std::string m_version;

	// GT64010
	uint32_t m_reg[0xd00 / 4] = {};
	struct GtTimer { msched::timer *timer = nullptr; uint32_t count = 0; uint8_t active = 0; };
	GtTimer m_gt_timer[4];
	msched::timer *m_dma_timer = nullptr;
	int m_dma_active = 0, m_last_dma = 0;
	int m_irq_state = 0;
	uint32_t m_irq_pending = 0;
	int m_pci_stall_state = 0, m_retry_count = 0, m_pci_cpu_stalled = 0;
	struct StalledWrite { uint32_t addr, data, mask; };
	std::vector<StalledWrite> m_stall_writes;   // (MAME keeps two; calspeed lets two through before the CPU stops)
	struct Window { uint32_t lo = 1, hi = 0; bool contains(uint32_t a) const { return a >= lo && a <= hi; } };
	Window m_win_regs, m_win_ras[4], m_win_cs[4], m_win_pci_io, m_win_mem0, m_win_mem1;
	struct DmaMap { uint32_t low = 0xffffffff, high = 0; int space = -1; };
	DmaMap m_dma_map[7];

	// seattle_state
	uint32_t m_interrupt_enable = 0, m_interrupt_config = 0, m_asic_reset = 0;
	uint8_t m_ethernet_irq_state = 0, m_vblank_irq_num = 0, m_vblank_latch = 0, m_vblank_state = 0;
	uint8_t m_pending_analog_read = 0, m_status_leds = 0;
	uint32_t m_cmos_write_enabled = 0;
	uint16_t m_output_last = 0;
	uint8_t m_output_mode = 0;
	int8_t m_wheel_force = 0;
	int m_wheel_offset = 0;
	bool m_wheel_calibrated = false;
	uint8_t m_widget_ethernet_addr = 0, m_widget_irq_num = 0, m_widget_irq_mask = 0;
	int m_line_state[6] = {};

	// I/O ASIC
	uint32_t m_io_reg[16] = {};
	bool m_io_shuffle_active = false;
	uint16_t m_io_sound_irq = 0x0080;
	int m_io_irq_state = 0;
	static constexpr int FIFO_SIZE = 512;
	uint16_t m_fifo[FIFO_SIZE] = {};
	uint32_t m_fifo_in = 0, m_fifo_out = 0, m_fifo_bytes = 0;
	int m_force_fifo_full = 0;
	uint32_t m_fifo_force_empty_pc = 0;
	int m_wide_columns = 0;
	std::unordered_map<uint32_t, uint32_t> m_lod_dist;   // car record -> its first level's own distance (float bits)
	bool m_car_drawn = false;                            // the game draws a car (hook_small_triangle)
	struct CarMoves { uint32_t time = 0, step = 0; float now[9] = {}, before[9] = {}, at[3] = {}, was[3] = {}; };
	std::unordered_map<uint32_t, CarMoves> m_car_moves;  // car record -> its orientation and place after its last two moves
	uint32_t ram32(uint32_t va) const;
	void set_ram32(uint32_t va, uint32_t v);
	uint8_t m_pic_data[16] = {}, m_pic_buffer[16] = {}, m_pic_nvram[256] = {}, m_pic_time_buf[8] = {};
	uint16_t m_pic_latch = 0;
	msched::attotime m_pic_latch_expire;
	uint8_t m_pic_state = 0, m_pic_index = 0, m_pic_total = 0, m_pic_nvram_addr = 0, m_pic_time_index = 0;
	bool m_pic_time_just_written = false;
	msched::timer *m_pic_time_timer = nullptr;

	// the picture
	std::vector<uint32_t> m_frame;
	int m_frame_w = 640, m_frame_h = 480;
	bool m_frame_done = false, m_shown = false;
	uint64_t m_frames = 0;
	uint64_t m_vd_writes[4] = {};
	struct voodoo_thread_port *m_vd_port = nullptr;
	uint32_t m_vd_window = ~0u;   // the Voodoo's 16 MB in the CPU's space while a write there goes straight to it, ~0 looked up
};
