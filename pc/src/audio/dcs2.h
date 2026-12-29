// Midway DCS2 audio board, RAM-based: ADSP-2115 @ 16 MHz, SDRC ASIC, 32K x 24 SRAM, 2 MB of sound DRAM that the
// host fills, a 32 KB boot ROM (u2), stereo output. MAME's dcs2_audio_2115_device with set_dram_in_mb(2), as midvplus
// configures it. Behaviour follows MAME's dcs.cpp (BSD-3-Clause, copyright-holders: Aaron Giles).
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "../cpu/adsp2100/adsp2100.h"
#include "../emu/mame_sched.h"

class Dcs2
{
public:
	// rom: the "dcs" region as 16-bit LE words (u2.rom in the low bytes; such a region is 0x8000 words, not erased,
	// so the high bytes are 0). It must outlive the board.
	Dcs2(const uint16_t *rom, size_t rom_words);
	// Cruis'n Exotica (Midway Zeus 2): MAME's dcs2_audio_2104_device - an ADSP-2104 (512 words of internal program RAM), no
	// DRAM: the SDRC's memory page selects from the sound ROMs themselves ("EPROM case"), and the board boots from that page.
	// The ROM's words are the region as MAME has it (ROM_REGION16_LE, the ROMs' bytes in pairs).
	enum class Variant { Ram2115, Rom2104 };
	Dcs2(const uint16_t *rom, size_t rom_words, Variant variant);
	~Dcs2();

	static constexpr double ADSP_CLOCK = 16000000.0;   // XTAL(16'000'000) in add_mconfig_dcs2
	static constexpr uint32_t DRAM_WORDS = (2u << 20) / 2;   // set_dram_in_mb(2)

	// ---- the host side (the I/O ASIC: SOUNDCTL bit 0, SOUNDOUT, SOUNDIN, SOUNDSTAT) ----
	void reset_w(int state);          // 0: held in reset (and the board reset); 1: runs
	void data_w(uint16_t data);       // host -> DCS (SOUNDOUT)
	uint16_t data_r();                // DCS -> host (SOUNDIN read). Does not empty the latch: ack_w does (no auto-ack on DCS2)
	uint16_t data2_r();               // the output control word (SOUNDSTAT bits 8-15)
	uint16_t control_r();             // the latch control word: 0x0800 input empty, 0x0400 output empty
	// the I/O ASIC's FIFO got a word (MAME's fifo_notify: an HLE transfer in progress takes the FIFO's words at once)
	void fifo_notify(int count, int max);
	void ack_w();                     // host has read the output latch (SOUNDIN write, or the I/O ASIC's auto-ack)
	bool output_empty() const { return (m_latch_control & 0x400) != 0; }
	// SOUNDSTAT as MAME's I/O ASIC composes it from the board and its own FIFO status
	uint16_t ioasic_soundstat() { return uint16_t((((control_r() >> 4) ^ 0x40) & 0x00c0) | (fifo_status() & 0x0038) | (data2_r() & 0xff00)); }

	void advance(double adsp_cycles);   // run the DSP for this many ADSP cycles

	// MAME's scheduling (Cruis'n Exotica): the ADSP becomes an executing device of the host's scheduler, added after the
	// host CPU (MAME's device order), and the board's timers, interrupt lines and host calls go through it as in dcs.cpp -
	// synchronize, add_quantum, the queued input lines, the host's eat_cycles. advance() is then not used. Without it the
	// board keeps its own cycle count and the host advances it.
	void attach(msched::scheduler &sched, msched::exec_device &host);
	msched::exec_device *exec() const { return m_exec; }
	uint16_t latch_control() const { return m_latch_control; }   // (the latches as they are, nothing done by looking)
	uint16_t output_word() const { return m_output_data; }
	void host_apart() { m_host = nullptr; }   // (after attach: the host runs on another thread, nothing here touches it)

	// Sound: stereo interleaved int16 frames (left, right) at 'rate' frames per second, in emulated-time order. MAME's midvplus
	// routes DCS channel 0 to the speaker's right input and channel 1 to the left one; the frames are delivered that way.
	std::function<void(const int16_t *, int frames, double rate)> on_audio;
	std::function<void(bool)> on_audio_enable;

	// The I/O ASIC's line callbacks (MAME's set_io_callbacks): its sound status bits 6 (output full) and 7 (input empty)
	std::function<void(int)> on_output_full, on_input_empty;
	std::function<void()> on_output;   // (attached to a scheduler) a word for the host is in the latch
	// The I/O ASIC's sound FIFO (MAME's set_fifo_callbacks). Unset, they answer as the I/O
	// ASIC does with an empty FIFO: status 0x08, data 0.
	std::function<uint16_t()> fifo_data_r, fifo_status_r;

	// MAME transfers the host's program and sound data uploads itself for a RAM-based DCS2 (ENABLE_HLE_TRANSFERS, on for
	// a RAM-based board): the words are written into memory and the checksum replies are sent by the board, not by the DSP program.
	bool hle_transfers = true;
	// a board whose I/O ASIC FIFO feeds the DCS (Seattle): run MAME's transfer watchdog (off: no extra timer for the others)
	bool fifo_watchdog = false;

	// MAME's speedup at the data word the idle loop polls (set_polling_offset(0x3839)): after five reads without a write
	// every read eats 2000 cycles, at most the rest of the time slice. It changes the program's timing (the program's
	// self-tests read the word too and take seconds longer: DRAM test 1.05 s without it, 3.08 s in MAME, whose slices are up
	// to 1/60 s; with the caller's slices that long it is 3.09 s here), so it is on, as in MAME. Off: every instruction runs.
	void set_polling_speedup(bool on) { m_polling_on = on; update_fast_pages(); }
	static constexpr uint32_t POLLING_OFFSET = 0x3839;
	// (California Speed's board: set_polling_offset(0x39c0); set before the board runs)
	uint32_t polling_offset = POLLING_OFFSET;

	bool halted() const { return m_halted; }
	// (inside a time slice: what has run of it, the cycles the program ate included, the ones taken by an abort not)
	uint64_t total_cycles() const
	{
		if (m_exec) return m_exec->total_cycles();
		return m_chunk ? m_cyc + uint64_t(int64_t(m_chunk) - m_cpu->icount() - m_stolen) : m_cyc;
	}
	adsp21xx_device &cpu_debug() { return *m_cpu; }
	// diagnostics
	uint64_t stat_writes = 0, stat_hle_words = 0, stat_output_writes = 0;
	uint16_t sdrc_reg(int i) const { return m_sdrc_reg[i & 3]; }
	const uint16_t *dram() const { return m_dram.data(); }
	const uint32_t *internal_program_ram() const { return m_internal_program_ram; }   // (0x200 words on the 2104)
	const uint32_t *sram_program() const { return m_sram_pgm.data(); }                // program 0x0800-0x3fff

private:
	enum : uint8_t { PG_UNMAP, PG_SRAM, PG_ROM, PG_DRAM, PG_IO, PG_IRAM, PG_CTRL };
	struct Page { uint8_t kind = PG_UNMAP; uint32_t offset = 0; };   // offset: words into the SRAM, or into the bank's window

	void dcs_reset();
	void boot();
	uint16_t fifo_status() { return fifo_status_r ? fifo_status_r() : uint16_t(0x08); }

	// bus
	static uint32_t pgm_read_thunk(void *c, uint32_t a) { return static_cast<Dcs2 *>(c)->pgm_read(a); }
	static void     pgm_write_thunk(void *c, uint32_t a, uint32_t d) { static_cast<Dcs2 *>(c)->pgm_write(a, d); }
	static uint16_t data_read_thunk(void *c, uint32_t a) { return static_cast<Dcs2 *>(c)->data_read(a); }
	static void     data_write_thunk(void *c, uint32_t a, uint16_t d) { static_cast<Dcs2 *>(c)->data_write(a, d); }
	uint32_t pgm_read(uint32_t a);
	void     pgm_write(uint32_t a, uint32_t d);
	uint16_t data_read(uint32_t a);
	void     data_write(uint32_t a, uint16_t d);
	uint16_t page_read(const Page &p, uint32_t a);
	void     page_write(const Page &p, uint32_t a, uint16_t d);
	// the whole data space as the program sees it (the fast pages included): the sample output and the HLE uploads use it
	uint16_t space_read(uint32_t a);
	void     space_write(uint32_t a, uint16_t d);
	void     space_pgm_write(uint32_t a, uint32_t d);
	void     update_fast_pages();

	// SDRC ASIC
	void     sdrc_reset();
	void     sdrc_remap_memory();
	void     sdrc_update_bank_pointers();
	uint16_t sdrc_r(uint32_t off);
	void     sdrc_w(uint32_t off, uint16_t data);

	// latches
	uint16_t input_latch_r();
	void     input_latch_ack_w();
	void     output_latch_w(uint16_t d);
	uint16_t output_control_r();
	void     output_control_w(uint16_t d);
	uint16_t latch_status_r();
	void     set_input_empty_line(int s);
	void     set_output_full_line(int s);

	// HLE transfers
	int  preprocess_write(uint16_t data);
	int  preprocess_stage_1(uint16_t data);
	int  preprocess_stage_2(uint16_t data);
	void s1_ack_callback1();
	void s1_ack_callback2();
	void s2_ack_callback();

	// control registers 0x3fe0..0x3fff
	uint16_t adsp_control_r(uint32_t off);
	void     adsp_control_w(uint32_t off, uint16_t data);

	// timers
	void update_timer_count();
	void reset_timer();
	void timer_enable(int state);
	void internal_timer_fire();
	void sound_tx(int port, uint32_t data);
	void recompute_sample_rate();
	void dcs_irq();
	void sport0_irq();
	void set_dac_enabled(bool e);
	void abort_timeslice();
	void timer_adjusted(int64_t when);
	void set_line(int line, int state);   // an interrupt input: queued through the scheduler when attached, else at once

	// attached to a scheduler (see attach)
	msched::scheduler *m_sched = nullptr;
	msched::exec_device *m_exec = nullptr, *m_host = nullptr;
	msched::timer *m_reg_timer = nullptr, *m_sport0_timer = nullptr, *m_internal_timer = nullptr;
	msched::timer *m_transfer_watchdog = nullptr;   // (MAME's dcs_hle_timer: drains the I/O ASIC's FIFO in a transfer)

	std::unique_ptr<adsp21xx_device::bus_t> m_bus;
	std::unique_ptr<adsp21xx_device> m_cpu;

	const uint16_t *m_rom;
	size_t m_rom_words;
	bool m_rom_based = false;   // Variant::Rom2104
	std::vector<uint16_t> m_dram;   // the sound data the host uploads (MAME's m_sounddata)

	uint32_t m_internal_program_ram[0x400] = {};
	// MAME's m_sram: 0x8000 x 32 bits. The data space uses its first 0x4000 16-bit words, the program space the 32-bit words
	// from 0x2400 (byte 0x9000, &m_sram[0x4800] as 16-bit words) on; the two never meet, so they are kept apart here.
	std::vector<uint16_t> m_sram_data;   // 0x4000 words
	std::vector<uint32_t> m_sram_pgm;    // 0x3800 words: program 0x0800-0x3fff
	uint16_t m_iram[0x200] = {};
	uint16_t m_control_regs[32] = {};

	// the data space, one entry per 256-word page, for reads and for writes apart (MAME installs read-only ROM banks over
	// what was there, and a later install replaces only the range it covers)
	Page m_rpage[64], m_wpage[64];
	bool m_sram_pgm_mapped = false;
	size_t m_rom_base = 0, m_dram_base = 0;   // the banks' windows (MAME's m_rom_page / m_dram_page)

	// the polling speedup (MAME's dcs_polling_r / dcs_polling_w): a word of its own over the internal RAM
	bool     m_polling_on = true;
	uint16_t m_polling_value = 0;
	uint32_t m_polling_count = 0;

	// SDRC
	uint16_t m_sdrc_reg[4] = {};
	uint8_t  m_sdrc_seed = 0;

	// host communication
	bool     m_halted = false;
	uint16_t m_latch_control = 0;
	uint16_t m_input_data = 0, m_output_data = 0, m_pre_output_data = 0;
	uint16_t m_output_control = 0;
	uint64_t m_output_control_cycles = 0;
	int      m_last_output_full = 0, m_last_input_empty = 0;
	uint16_t m_progflags = 0;

	// HLE transfer state (MAME's hle_transfer_state)
	int32_t  m_t_dcs_state = 0, m_t_state = 0, m_t_start = 0, m_t_stop = 0, m_t_type = 0, m_t_temp = 0, m_t_writes_left = 0;
	int32_t  m_t_fifo_entries = 0;
	uint16_t m_t_sum = 0;

	// time, in ADSP cycles
	double   m_carry = 0;
	uint64_t m_cyc = 0;
	int      m_chunk = 0;
	int      m_stolen = 0;   // cycles of the time slice taken back by abort_timeslice
	static constexpr int64_t NEVER = INT64_MAX;

	// the ADSP's internal timer
	bool     m_timer_enable = false, m_timer_ignore = false;
	uint64_t m_timer_start_cycles = 0;
	uint32_t m_timer_start_count = 0, m_timer_scale = 1, m_timer_period = 0;
	uint64_t m_timers_fired = 0;
	int64_t  m_int_next = NEVER;

	// SPORT1 autobuffer output (MAME's m_reg_timer) and the SPORT0 1 kHz tick (m_sport0_timer)
	bool     m_reg_active = false;
	double   m_reg_next = 0, m_reg_period = 0;
	int64_t  m_sp0_next = NEVER;
	int64_t  m_irq1_clear = NEVER;   // the end of the IRQ1 pulse (one cycle, MAME's minimum quantum)
	int      m_ireg = 0;
	uint16_t m_incs = 0, m_size = 0, m_ireg_base = 0;   // (MAME's types: the M register is taken as 16 bits unsigned)
	double   m_sample_rate = 31250.0;
	bool     m_dac_enabled = false;

	// the reply timers of the HLE transfers (MAME's s1_ack, s1_ack2, s2_ack)
	int64_t  m_s1_ack_next = NEVER, m_s1_ack2_next = NEVER, m_s2_ack_next = NEVER;
	msched::timer *m_ack_timer[3] = {};
	void ack_later(int which);   // 1: s1_ack_callback1, 2: s1_ack_callback2, 3: s2_ack_callback, 1 us from now
	uint16_t m_s1_ack_param = 0, m_s2_ack_param = 0;
};
