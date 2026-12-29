// DCS2 audio board -- see dcs2.h
#include "dcs2.h"

#include <cmath>
#include <cstring>

namespace {
constexpr uint16_t LCTRL_OUTPUT_EMPTY = 0x400;
constexpr uint16_t LCTRL_INPUT_EMPTY  = 0x800;

// the ADSP-2115's interrupt inputs (MAME's adsp2100.h; the core's ADSP2101 numbering is the same)
constexpr int ADSP2115_IRQ0 = 0, ADSP2115_IRQ1 = 1, ADSP2115_IRQ2 = 2, ADSP2115_SPORT0_RX = 3, ADSP2115_TIMER = 5;

// MAME's timers in ADSP cycles at 16 MHz: 1 us (the HLE replies), 10 us (the first SPORT0 tick), 1 ms (the SPORT0 tick)
constexpr int64_t CYC_1US = 16, CYC_10US = 160, CYC_1MS = 16000;

enum
{
	IDMA_CONTROL_REG = 0,
	PROG_FLAG_DATA_REG = 5,
	PROG_FLAG_CONTROL_REG = 6,
	S1_AUTOBUF_REG = 15,
	S1_RFSDIV_REG,
	S1_SCLKDIV_REG,
	S1_CONTROL_REG,
	S0_AUTOBUF_REG,
	S0_RFSDIV_REG,
	S0_SCLKDIV_REG,
	S0_CONTROL_REG,
	S0_MCTXLO_REG,
	S0_MCTXHI_REG,
	S0_MCRXLO_REG,
	S0_MCRXHI_REG,
	TIMER_SCALE_REG,
	TIMER_COUNT_REG,
	TIMER_PERIOD_REG,
	WAITSTATES_REG,
	SYSCONTROL_REG
};
} // namespace

// the SDRC registers' fields (MAME's SDRC_* macros)
#define SDRC_ROM_ST     ((m_sdrc_reg[0] >> 0) & 3)    // 0=0000, 1=3000, 2=3400, 3=none
#define SDRC_ROM_SZ     ((m_sdrc_reg[0] >> 4) & 1)    // 0=4k, 1=1k
#define SDRC_ROM_MS     ((m_sdrc_reg[0] >> 5) & 1)    // 0=/BMS, 1=/DMS
#define SDRC_ROM_PG     ((m_sdrc_reg[0] >> 7) & 7)
#define SDRC_SM_EN      ((m_sdrc_reg[0] >> 11) & 1)
#define SDRC_SM_BK      ((m_sdrc_reg[0] >> 12) & 1)
#define SDRC_SMODE      ((m_sdrc_reg[0] >> 13) & 7)
#define SDRC_DM_ST      ((m_sdrc_reg[1] >> 0) & 3)    // 0=none, 1=0000, 2=3000, 3=3400
#define SDRC_DM_PG      ((m_sdrc_reg[2] >> 0) & 0x7ff)
#define SDRC_EPM_PG     ((m_sdrc_reg[2] >> 0) & 0x1fff)

Dcs2::Dcs2(const uint16_t *rom, size_t rom_words) : Dcs2(rom, rom_words, Variant::Ram2115) {}

Dcs2::Dcs2(const uint16_t *rom, size_t rom_words, Variant variant)
	: m_rom(rom), m_rom_words(rom_words), m_rom_based(variant == Variant::Rom2104), m_dram(DRAM_WORDS, 0), m_sram_data(0x4000, 0), m_sram_pgm(0x3800, 0)
{
	m_bus = std::make_unique<adsp21xx_device::bus_t>();
	m_bus->ctx = this;
	m_bus->pgm_read = &Dcs2::pgm_read_thunk;
	m_bus->pgm_write = &Dcs2::pgm_write_thunk;
	m_bus->data_read = &Dcs2::data_read_thunk;
	m_bus->data_write = &Dcs2::data_write_thunk;

	// program: internal RAM 0x0000-0x03ff (dcs2_2115_program_map); the SRAM from 0x0800 is mapped by the SDRC
	// (the 2104: 0x0000-0x01ff, dcs2_2104_program_map)
	for (int p = 0; p < (m_rom_based ? 2 : 4); p++)
		m_bus->ppage[p] = &m_internal_program_ram[p * 256];

	// data: the fixed part of dcs2_2115_data_map (latches and SDRC at 0x0400, internal RAM, control registers)
	m_rpage[0x04].kind = m_wpage[0x04].kind = PG_IO;
	for (int p = 0; p < 2; p++)
	{
		m_rpage[0x38 + p] = m_wpage[0x38 + p] = Page{PG_IRAM, uint32_t(p * 256)};
	}
	m_rpage[0x3f].kind = m_wpage[0x3f].kind = PG_CTRL;

	m_cpu = std::make_unique<adsp21xx_device>(m_bus.get(), m_rom_based ? adsp21xx_device::CHIP_TYPE_ADSP2104 : adsp21xx_device::CHIP_TYPE_ADSP2115);
	// MAME transfers uploads itself only for a RAM-based board (m_dram_in_mb != 0)
	if (m_rom_based)
		hle_transfers = false;
	// (the polling speedup is the RAM-based board's: MAME's crusnexo sets no polling offset)
	if (m_rom_based)
		m_polling_on = false;
	m_cpu->on_sport_tx = [this](int port, uint32_t d) { sound_tx(port, d); };
	m_cpu->on_timer_enable = [this](int s) { timer_enable(s); };
	// the recompiled sound programs are the V-Unit games' (Dcs1); this board's program is translated as it runs
	m_cpu->recomp_enabled = false;

	// power on: MAME's device_start and device_reset reset the board, then the CPU; the board runs from then on (the I/O ASIC
	// only holds it in reset when the host writes SOUNDCTL)
	m_last_input_empty = 1;
	dcs_reset();
	m_cpu->reset();
	m_halted = false;
}

Dcs2::~Dcs2() = default;

// ---- the data and program spaces -------------------------------------------------------------

uint32_t Dcs2::pgm_read(uint32_t)
{
	// unmapped program memory reads as all ones (map.unmap_value_high(), a 32-bit space)
	return 0xffffffffu;
}

void Dcs2::pgm_write(uint32_t, uint32_t) {}

void Dcs2::space_pgm_write(uint32_t a, uint32_t d)
{
	// MAME's m_program->write_dword: the whole word, not masked to 24 bits as the core's own writes are
	a &= 0x3fff;
	if (uint32_t *p = m_bus->ppage[a >> 8])
		p[a & 0xff] = d;
}

uint16_t Dcs2::page_read(const Page &p, uint32_t a)
{
	const uint32_t lo = a & 0xff;
	switch (p.kind)
	{
	case PG_SRAM: return m_sram_data[p.offset + lo];
	case PG_ROM:  return m_rom[(m_rom_base + p.offset + lo) % m_rom_words];
	case PG_DRAM: return m_dram[(m_dram_base + p.offset + lo) % DRAM_WORDS];
	case PG_IRAM: return m_iram[p.offset + lo];
	case PG_IO:
		if (a == 0x0400) return input_latch_r();
		if (a == 0x0402) return output_control_r();
		if (a == 0x0403) return latch_status_r();
		if (a >= 0x0404 && a <= 0x0407) return fifo_data_r ? fifo_data_r() : 0;   // fifo_input_r, the I/O ASIC's fifo_r
		if (a >= 0x0480 && a <= 0x0483) return sdrc_r(a - 0x0480);
		return 0xffff;
	case PG_CTRL:
		if (a >= 0x3fe0) return adsp_control_r(a - 0x3fe0);
		return 0xffff;
	default:
		return 0xffff;
	}
}

void Dcs2::page_write(const Page &p, uint32_t a, uint16_t d)
{
	const uint32_t lo = a & 0xff;
	switch (p.kind)
	{
	case PG_SRAM: m_sram_data[p.offset + lo] = d; break;
	case PG_DRAM: m_dram[(m_dram_base + p.offset + lo) % DRAM_WORDS] = d; break;
	case PG_IRAM: m_iram[p.offset + lo] = d; break;
	case PG_IO:
		if (a == 0x0400) input_latch_ack_w();
		else if (a == 0x0401) output_latch_w(d);
		else if (a == 0x0402) output_control_w(d);
		else if (a >= 0x0480 && a <= 0x0483) sdrc_w(a - 0x0480, d);
		break;
	case PG_CTRL:
		if (a >= 0x3fe0) adsp_control_w(a - 0x3fe0, d);
		break;
	default:
		break;
	}
}

uint16_t Dcs2::data_read(uint32_t a)
{
	a &= 0x3fff;
	if (m_polling_on && a == polling_offset)
	{
		// (MAME installs it again after every SDRC remap: it is always over what else is there)
		// (MAME's eat_cycles takes at most the rest of the time slice; outside a slice nothing)
		if (m_exec) { if (m_polling_count++ > 5) m_exec->eat_cycles(2000); }
		else if (m_polling_count++ > 5 && m_chunk)
			m_cpu->eat_cycles(std::min(2000, std::max(0, m_cpu->icount())));
		return m_polling_value;
	}
	return page_read(m_rpage[a >> 8], a);
}

void Dcs2::data_write(uint32_t a, uint16_t d)
{
	a &= 0x3fff;
	if (m_polling_on && a == polling_offset)
	{
		m_polling_count = 0;
		m_polling_value = d;
		return;
	}
	page_write(m_wpage[a >> 8], a, d);
}

uint16_t Dcs2::space_read(uint32_t a) { return data_read(a); }
void Dcs2::space_write(uint32_t a, uint16_t d) { data_write(a, d); }

void Dcs2::update_fast_pages()
{
	// memory pages go straight to the core; the latches, the SDRC, the control registers and unmapped pages through the
	// bus callbacks
	for (int p = 0; p < 64; p++)
	{
		const Page &r = m_rpage[p], &w = m_wpage[p];
		uint16_t *rp = nullptr, *wp = nullptr;
		switch (r.kind)
		{
		case PG_SRAM: rp = &m_sram_data[r.offset]; break;
		case PG_ROM:  if (m_rom_base + r.offset + 256 <= m_rom_words) rp = const_cast<uint16_t *>(m_rom) + m_rom_base + r.offset; break;
		case PG_DRAM: rp = &m_dram[(m_dram_base + r.offset) % DRAM_WORDS]; break;
		case PG_IRAM: rp = &m_iram[r.offset]; break;
		}
		switch (w.kind)
		{
		case PG_SRAM: wp = &m_sram_data[w.offset]; break;
		case PG_DRAM: wp = &m_dram[(m_dram_base + w.offset) % DRAM_WORDS]; break;
		case PG_IRAM: wp = &m_iram[w.offset]; break;
		}
		// the page of the polled word goes through data_read / data_write
		if (m_polling_on && p == int(polling_offset >> 8))
			rp = wp = nullptr;
		m_bus->drpage[p] = rp;
		m_bus->dwpage[p] = wp;
	}
	for (int p = 8; p < 64; p++)
		m_bus->ppage[p] = m_sram_pgm_mapped ? &m_sram_pgm[size_t(p - 8) * 256] : nullptr;
}

// ---- SDRC ASIC -------------------------------------------------------------------------------

void Dcs2::sdrc_update_bank_pointers()
{
	if (SDRC_SM_EN != 0)
	{
		if (m_rom_based)
		{
			// ROM-based board: the memory page selects from the ROMs
			const size_t pagesize = (SDRC_ROM_SZ == 0 && SDRC_ROM_ST != 0) ? 4096 : 1024;
			if (SDRC_ROM_MS == 1 && SDRC_ROM_ST != 3)
				m_rom_base = (size_t(SDRC_EPM_PG) * pagesize) % m_rom_words;
			update_fast_pages();
			return;
		}
		// RAM-based board: the ROM page selects from the boot ROM, the DRAM page from the sound DRAM
		if (SDRC_ROM_MS == 1 && SDRC_ROM_ST != 3)
			m_rom_base = (size_t(SDRC_ROM_PG) * 4096) % m_rom_words;
		if (SDRC_DM_ST != 0)
			m_dram_base = (size_t(SDRC_DM_PG) * 1024) % DRAM_WORDS;
	}
	update_fast_pages();
}

void Dcs2::sdrc_remap_memory()
{
	auto set = [this](int first, int last, uint8_t kind, uint32_t offset, bool rd, bool wr) {
		for (int p = first; p <= last && p < 64; p++)
		{
			const Page pg{kind, offset + uint32_t(p - first) * 256};
			if (rd) m_rpage[p] = pg;
			if (wr) m_wpage[p] = pg;
		}
	};

	if (SDRC_SM_EN == 0)
	{
		// SRAM disabled: cleaned out
		m_sram_pgm_mapped = false;
		set(0x08, 0x37, PG_UNMAP, 0, true, true);
	}
	else
	{
		// program 0x0800-0x3fff: the SRAM
		m_sram_pgm_mapped = true;
		if (SDRC_SM_BK == 0)
		{
			// map 0: RAM from 0800-37ff
			set(0x08, 0x17, PG_SRAM, 0x0000, true, true);
			set(0x18, 0x27, PG_SRAM, 0x1000, true, true);
			set(0x28, 0x37, PG_SRAM, 0x2000, true, true);
		}
		else
		{
			// map 1: nothing from 0800-17ff, alternate RAM at 1800-27ff, same RAM at 2800-37ff
			set(0x08, 0x17, PG_UNMAP, 0, true, true);
			set(0x18, 0x27, PG_SRAM, 0x3000, true, true);
			set(0x28, 0x37, PG_SRAM, 0x2000, true, true);
		}
	}

	// the ROM page, read only, over what is there
	if (SDRC_ROM_MS == 1 && SDRC_ROM_ST != 3)
	{
		const int baseaddr = (SDRC_ROM_ST == 0) ? 0x0000 : (SDRC_ROM_ST == 1) ? 0x3000 : 0x3400;
		const int pagesize = (SDRC_ROM_SZ == 0 && SDRC_ROM_ST != 0) ? 4096 : 1024;
		set(baseaddr >> 8, (baseaddr + pagesize - 1) >> 8, PG_ROM, 0, true, false);
	}

	// the DRAM page
	if (SDRC_DM_ST != 0)
	{
		const int baseaddr = (SDRC_DM_ST == 1) ? 0x0000 : (SDRC_DM_ST == 2) ? 0x3000 : 0x3400;
		set(baseaddr >> 8, (baseaddr + 0x3ff) >> 8, PG_DRAM, 0, true, true);
	}

	sdrc_update_bank_pointers();
}

void Dcs2::sdrc_reset()
{
	std::memset(m_sdrc_reg, 0, sizeof(m_sdrc_reg));
	sdrc_remap_memory();
}

uint16_t Dcs2::sdrc_r(uint32_t off)
{
	uint16_t result = m_sdrc_reg[off];

	// offset 3 is for security
	if (off == 3)
	{
		switch (SDRC_SMODE)
		{
		default:
		case 0: result = 0x5a81; break;                                    // no-op
		case 1: result = 0x5aa4; break;                                    // write seed
		case 2: result = uint16_t(0x5a00 | ((m_sdrc_seed & 0x3f) << 1)); break;   // read data
		case 3: result = 0x5ab9; break;                                    // shift left
		case 4: result = 0x5a03; break;                                    // add
		case 5: result = 0x5a69; break;                                    // xor
		case 6: result = 0x5a20; break;                                    // prg
		case 7: result = 0x5aff; break;                                    // invert
		}
	}
	return result;
}

void Dcs2::sdrc_w(uint32_t off, uint16_t data)
{
	const uint16_t diff = m_sdrc_reg[off] ^ data;
	uint8_t &seed = m_sdrc_seed;

	switch (off)
	{
	case 0:   // ROM mapping
		m_sdrc_reg[0] = data;
		if (diff & 0x1833)
			sdrc_remap_memory();
		if (diff & 0x0380)
			sdrc_update_bank_pointers();
		break;

	case 1:   // RAM mapping (the /MUTE bit is not used, as in MAME)
		m_sdrc_reg[1] = data;
		if (diff & 0x0003)
			sdrc_remap_memory();
		break;

	case 2:   // paging
		m_sdrc_reg[2] = data;
		if (diff & 0x1fff)
			sdrc_update_bank_pointers();
		break;

	case 3:   // security
		switch (SDRC_SMODE)
		{
		case 0: case 2: break;
		case 1: seed = uint8_t(data & 0xff); break;
		case 3: seed = uint8_t((seed << 1) | 1); break;
		case 4: seed = uint8_t(seed + (seed >> 1)); break;
		case 5: seed = uint8_t(seed ^ ((seed << 1) | 1)); break;
		case 6: seed = uint8_t((((seed << 7) ^ (seed << 5) ^ (seed << 4) ^ (seed << 3)) & 0x80) | (seed >> 1)); break;
		case 7: seed = uint8_t(~seed); break;
		}
		break;
	}
}

// ---- host communication -----------------------------------------------------------------------

void Dcs2::set_input_empty_line(int s)
{
	// MAME keeps the line's last state only where a callback is installed
	if (on_input_empty) { m_last_input_empty = s; on_input_empty(s); }
}

void Dcs2::set_output_full_line(int s)
{
	if (on_output_full) { m_last_output_full = s; on_output_full(s); }
}

uint16_t Dcs2::control_r()
{
	// (MAME boosts the interleave here; unattached, the host syncs the board before every access instead)
	if (m_sched && !hle_transfers)
		m_sched->add_quantum(msched::attotime::from_nsec(500), msched::attotime::from_usec(5));
	return m_latch_control;
}

void Dcs2::reset_w(int state)
{
	if (m_sched)
	{
		if (!state)
		{
			m_sched->synchronize([this](int32_t) { dcs_reset(); });
			m_exec->set_input_line(msched::LINE_RESET, msched::ASSERT);
		}
		else
			m_exec->set_input_line(msched::LINE_RESET, msched::CLEAR);
		return;
	}
	if (!state)
	{
		// going low halts the CPU and runs through the init code again
		dcs_reset();
		m_halted = true;
	}
	else if (m_halted)
	{
		// going high resets and reactivates the CPU (MAME resets a CPU when its RESET line is released)
		m_cpu->reset();
		m_halted = false;
	}
}

uint16_t Dcs2::latch_status_r()
{
	uint16_t result = 0;
	if (!(m_latch_control & LCTRL_INPUT_EMPTY))
		result |= 0x80;
	if (m_latch_control & LCTRL_OUTPUT_EMPTY)
		result |= 0x40;
	if (!hle_transfers || m_t_state == 0)
		result |= fifo_status() & 0x38;
	if (hle_transfers && m_t_state != 0)
		result |= 0x08;
	return result;
}

void Dcs2::fifo_notify(int count, int max)
{
	(void)max;
	if (!hle_transfers || m_t_state == 0 || !fifo_data_r)
	{
		m_t_fifo_entries = 0;
		return;
	}
	m_t_fifo_entries = count;
	if (m_t_state != 5 || m_t_fifo_entries == m_t_writes_left || m_t_fifo_entries >= 256)
		for (; m_t_fifo_entries; m_t_fifo_entries--)
			preprocess_write(fifo_data_r());
}

void Dcs2::data_w(uint16_t data)
{
	stat_writes++;
	if (preprocess_write(data))
	{
		stat_hle_words++;
		return;
	}

	// dcs_delayed_data_w: DCS2 latches at once
	if (m_sched)
		m_sched->add_quantum(msched::attotime::from_nsec(500), msched::attotime::from_usec(5));
	set_line(ADSP2115_IRQ2, ASSERT_LINE);
	if (m_last_input_empty && on_input_empty)
		set_input_empty_line(0);
	m_latch_control &= ~LCTRL_INPUT_EMPTY;
	m_input_data = data;
}

void Dcs2::input_latch_ack_w()
{
	if (!m_last_input_empty && on_input_empty)
		set_input_empty_line(1);
	m_latch_control |= LCTRL_INPUT_EMPTY;
	set_line(ADSP2115_IRQ2, CLEAR_LINE);
}

uint16_t Dcs2::input_latch_r()
{
	// no auto-ack on DCS2: the program acks by writing 0x0400
	return m_input_data;
}

void Dcs2::output_latch_w(uint16_t d)
{
	// MAME latches through a synchronize: at once here, the host is in step with the board
	stat_output_writes++;
	m_pre_output_data = d;
	if (m_sched)
	{
		m_sched->synchronize([this](int32_t) {
			if (!m_last_output_full && on_output_full)
				set_output_full_line(1);
			m_latch_control &= ~LCTRL_OUTPUT_EMPTY;
			m_output_data = m_pre_output_data;
			if (on_output) on_output();
		});
		return;
	}
	abort_timeslice();   // (MAME's synchronize: a timer at once)
	if (!m_last_output_full && on_output_full)
		set_output_full_line(1);
	m_latch_control &= ~LCTRL_OUTPUT_EMPTY;
	m_output_data = m_pre_output_data;
}

void Dcs2::ack_w()
{
	if (m_sched)
	{
		m_sched->synchronize([this](int32_t) { m_latch_control |= LCTRL_OUTPUT_EMPTY; });
		return;
	}
	m_latch_control |= LCTRL_OUTPUT_EMPTY;
}

uint16_t Dcs2::data_r()
{
	// (MAME's host CPU eats 4444 cycles when it reads an empty latch; unattached, output_empty() tells the caller)
	if (m_host && (m_latch_control & LCTRL_OUTPUT_EMPTY))
		m_host->eat_cycles(4444);
	if (m_last_output_full && on_output_full)
		set_output_full_line(0);
	return m_output_data;
}

void Dcs2::output_control_w(uint16_t d)
{
	if (m_sched)
	{
		m_sched->synchronize([this](int32_t p) { m_output_control = uint16_t(p); m_output_control_cycles = 0; }, d);
		return;
	}
	abort_timeslice();   // (MAME's synchronize)
	m_output_control = d;
	m_output_control_cycles = 0;
}

uint16_t Dcs2::output_control_r()
{
	m_output_control_cycles = total_cycles();
	return m_output_control;
}

uint16_t Dcs2::data2_r()
{
	return m_output_control;
}

// ---- HLE transfers (MAME's preprocess_write) -----------------------------------------------------

void Dcs2::ack_later(int which)
{
	if (m_sched)
		m_ack_timer[which - 1]->adjust(msched::attotime::from_usec(1));
	else if (which == 1) m_s1_ack_next = int64_t(m_cyc) + CYC_1US;
	else if (which == 2) m_s1_ack2_next = int64_t(m_cyc) + CYC_1US;
	else m_s2_ack_next = int64_t(m_cyc) + CYC_1US;
}

void Dcs2::s1_ack_callback2()
{
	// if the output is full, stall for a usec
	if (!(m_latch_control & LCTRL_OUTPUT_EMPTY))
	{
		ack_later(2);
		return;
	}
	output_latch_w(0x000a);
}

void Dcs2::s1_ack_callback1()
{
	if (!(m_latch_control & LCTRL_OUTPUT_EMPTY))
	{
		ack_later(1);
		return;
	}
	output_latch_w(m_s1_ack_param);
	// chain to the next word we need to write back
	ack_later(2);
}

void Dcs2::s2_ack_callback()
{
	if (!(m_latch_control & LCTRL_OUTPUT_EMPTY))
	{
		ack_later(3);
		return;
	}
	output_latch_w(m_s2_ack_param);
	output_control_w(uint16_t((m_output_control & ~0xff00) | 0x0300));
}

int Dcs2::preprocess_stage_1(uint16_t data)
{
	switch (m_t_state)
	{
	case 0:
		if (data == 0x001a)
		{
			// command 0x001a transfers chunks of data
			m_t_state++;
			if (hle_transfers)
				return 1;
		}
		else if (data == 0x002a)
		{
			// command 0x002a starts the uploaded program
			m_t_dcs_state = 1;
		}
		break;

	case 1:
		m_t_start = data;   // the start address
		m_t_state++;
		if (hle_transfers)
			return 1;
		break;

	case 2:
		m_t_stop = data;    // the stop address
		m_t_state++;
		if (hle_transfers)
			return 1;
		break;

	case 3:
		// the transfer type: 0 = program memory, 1 = SRAM bank 0, 2 = SRAM bank 1
		m_t_type = data;
		m_t_state++;
		m_t_writes_left = m_t_stop - m_t_start + 1;
		if (m_t_type == 0)
			m_t_writes_left *= 2;
		m_t_sum = 0;
		if (hle_transfers)
		{
			if (m_t_type == 1 && SDRC_SM_BK == 1)
			{
				m_sdrc_reg[0] &= ~0x1000;
				sdrc_remap_memory();
			}
			if (m_t_type == 2 && SDRC_SM_BK == 0)
			{
				m_sdrc_reg[0] |= 0x1000;
				sdrc_remap_memory();
			}
			return 1;
		}
		break;

	case 4:
		m_t_sum = uint16_t(m_t_sum + data);
		if (--m_t_writes_left == 0)
			m_t_state = 0;
		if (hle_transfers)
		{
			if (m_t_type == 0)
			{
				if (m_t_writes_left & 1)
					m_t_temp = data;
				else
					space_pgm_write(uint32_t(m_t_start++), uint32_t(m_t_temp << 8) | (data & 0xff));
			}
			else
				space_write(uint32_t(m_t_start++), data);

			// done: the reply words follow
			if (m_t_state == 0)
			{
				m_s1_ack_param = m_t_sum;
				ack_later(1);
			}
			return 1;
		}
		break;
	}
	return 0;
}

int Dcs2::preprocess_stage_2(uint16_t data)
{
	switch (m_t_state)
	{
	case 0:
		if (data == 0x55d0 || data == 0x55d1)
		{
			// command 0x55d0 or 0x55d1 transfers chunks of sound data
			m_t_state++;
			if (hle_transfers)
				return 1;
		}
		break;

	case 1:
		m_t_start = int32_t(uint32_t(data) << 16);
		m_t_state++;
		if (hle_transfers)
			return 1;
		break;

	case 2:
		m_t_start |= data;
		m_t_state++;
		if (hle_transfers)
			return 1;
		break;

	case 3:
		m_t_stop = int32_t(uint32_t(data) << 16);
		m_t_state++;
		if (hle_transfers)
			return 1;
		break;

	case 4:
		m_t_stop |= data;
		m_t_state++;
		m_t_writes_left = m_t_stop - m_t_start + 1;
		m_t_sum = 0;
		if (hle_transfers)
		{
			if (m_transfer_watchdog && fifo_watchdog) m_transfer_watchdog->adjust(msched::attotime::from_msec(1), m_t_writes_left);
			return 1;
		}
		break;

	case 5:
		m_t_sum = uint16_t(m_t_sum + data);
		if (--m_t_writes_left == 0)
			m_t_state = 0;
		if (hle_transfers)
		{
			// (MAME does not bound the address; it wraps in the 2 MB here)
			m_dram[uint32_t(m_t_start++) % DRAM_WORDS] = data;
			if (m_t_state == 0)
			{
				m_s2_ack_param = m_t_sum;
				ack_later(3);
				if (m_transfer_watchdog) m_transfer_watchdog->reset();
			}
			return 1;
		}
		break;
	}
	return 0;
}

int Dcs2::preprocess_write(uint16_t data)
{
	const int result = (m_t_dcs_state == 0) ? preprocess_stage_1(data) : preprocess_stage_2(data);

	// a word taken here still toggles the input empty line, so the host's interrupts come as they would
	if (result && on_input_empty)
	{
		if (m_last_input_empty)
			set_input_empty_line(0);
		if (!m_last_input_empty)
			set_input_empty_line(1);
	}
	return result;
}

// ---- reset / boot --------------------------------------------------------------------------------

void Dcs2::boot()
{
	// rev 2, RAM-based: boot from the ROM page the SDRC selects; ROM-based: from the memory page
	const uint16_t *base = &m_rom[(size_t(m_rom_based ? SDRC_EPM_PG : SDRC_ROM_PG) * 0x1000) % m_rom_words];
	uint8_t buffer[0x1000];
	for (int i = 0; i < 0x1000; i++)
		buffer[i] = uint8_t(base[i]);
	// (the boot page may name up to 2048 words; the 2115 has 1024 of internal program RAM)
	uint32_t words[0x800];
	std::memcpy(words, m_internal_program_ram, sizeof(m_internal_program_ram));
	m_cpu->load_boot_data(buffer, words);
	// (the 2104 has 512 words of it)
	std::memcpy(m_internal_program_ram, words, m_rom_based ? 0x200 * sizeof(uint32_t) : sizeof(m_internal_program_ram));
}

void Dcs2::dcs_reset()
{
	sdrc_reset();
	m_size = m_incs = 0;
	m_ireg = 0;

	std::memset(m_control_regs, 0, sizeof(m_control_regs));
	set_line(ADSP2115_IRQ0, CLEAR_LINE);
	set_line(ADSP2115_IRQ1, CLEAR_LINE);
	set_line(ADSP2115_IRQ2, CLEAR_LINE);

	m_latch_control |= LCTRL_INPUT_EMPTY | LCTRL_OUTPUT_EMPTY;
	if (!m_last_input_empty && on_input_empty)
		set_input_empty_line(1);
	if (m_last_output_full && on_output_full)
		set_output_full_line(0);

	boot();

	// the internal timer stops; the sample and SPORT0 timers run on, as in MAME
	m_timer_ignore = false;
	m_timer_enable = false;
	m_timer_scale = 1;
	m_int_next = NEVER;
	if (m_internal_timer) m_internal_timer->reset();

	m_t_dcs_state = m_t_state = 0;
}

// ---- execution -------------------------------------------------------------------------------------

void Dcs2::advance(double adsp_cycles)
{
	m_carry += std::max(0.0, adsp_cycles);
	const uint64_t whole = uint64_t(m_carry);
	m_carry -= double(whole);
	const uint64_t target = m_cyc + whole;

	auto next_event = [this]() -> int64_t {
		int64_t n = NEVER;
		n = std::min(n, m_int_next);
		if (m_reg_active) n = std::min(n, int64_t(std::ceil(m_reg_next)));
		n = std::min({n, m_sp0_next, m_irq1_clear, m_s1_ack_next, m_s1_ack2_next, m_s2_ack_next});
		return n;
	};

	while (m_cyc < target)
	{
		int64_t next = std::min<int64_t>(int64_t(target), next_event());
		const int len = int(next > int64_t(m_cyc) ? std::min<int64_t>(next - int64_t(m_cyc), 1 << 30) : 1);
		if (m_halted)
			m_cyc += uint64_t(len);   // time goes on (the board's timers fire) while the CPU is held in reset
		else
		{
			m_chunk = len;
			m_stolen = 0;
			const int ran = m_cpu->run(len);
			const int used = ran - m_stolen;   // (read after the run: an abort inside it sets it)
			m_cyc += uint64_t(std::max(used, 1));
			m_chunk = 0;
			m_stolen = 0;
		}

		// the events that are due, earliest first
		for (int guard = 0; guard < 64; guard++)
		{
			const int64_t now = int64_t(m_cyc);
			int64_t t = NEVER;
			int which = -1;
			auto consider = [&](int64_t when, int id) { if (when <= now && when < t) { t = when; which = id; } };
			consider(m_irq1_clear, 0);
			consider(m_int_next, 1);
			if (m_reg_active) consider(int64_t(std::ceil(m_reg_next)), 2);
			consider(m_sp0_next, 3);
			consider(m_s1_ack_next, 4);
			consider(m_s1_ack2_next, 5);
			consider(m_s2_ack_next, 6);
			if (which < 0)
				break;
			switch (which)
			{
			case 0: m_irq1_clear = NEVER; m_cpu->set_input(ADSP2115_IRQ1, CLEAR_LINE); break;
			case 1: internal_timer_fire(); break;
			case 2: m_reg_next += m_reg_period; dcs_irq(); break;
			case 3: m_sp0_next += CYC_1MS; sport0_irq(); break;
			case 4: m_s1_ack_next = NEVER; s1_ack_callback1(); break;
			case 5: m_s1_ack2_next = NEVER; s1_ack_callback2(); break;
			case 6: m_s2_ack_next = NEVER; s2_ack_callback(); break;
			}
		}
	}
}

void Dcs2::set_line(int line, int state)
{
	if (m_exec) m_exec->set_input_line(line, state);
	else m_cpu->set_input(line, state);
}

void Dcs2::attach(msched::scheduler &sched, msched::exec_device &host)
{
	m_sched = &sched;
	m_host = &host;
	m_exec = &sched.add_device(uint32_t(ADSP_CLOCK), 1);
	m_exec->icountptr = m_cpu->icount_ptr();
	m_exec->breakptr = m_cpu->jit_break_ptr();
	m_exec->run = [this](int cycles) { m_cpu->run(cycles); };
	m_exec->set_input = [this](int line, int state) { m_cpu->set_input(line, state); };
	m_exec->device_reset = [this]() { m_cpu->reset(); };
	// the TIMER devices of add_mconfig_dcs2
	m_reg_timer = sched.timer_alloc([this](int32_t) { dcs_irq(); });
	m_sport0_timer = sched.timer_alloc([this](int32_t) { sport0_irq(); });
	m_internal_timer = sched.timer_alloc([this](int32_t) { internal_timer_fire(); });
	m_transfer_watchdog = sched.timer_alloc([this](int32_t starting_writes_left) {
		if (m_t_fifo_entries && starting_writes_left == m_t_writes_left && fifo_data_r)
			for (; m_t_fifo_entries; m_t_fifo_entries--)
				preprocess_write(fifo_data_r());
		m_transfer_watchdog->adjust(msched::attotime::from_msec(1), m_t_writes_left);
	});
	// the HLE transfers' replies (MAME's timer_set(attotime::from_usec(1)))
	m_ack_timer[0] = sched.timer_alloc([this](int32_t) { s1_ack_callback1(); });
	m_ack_timer[1] = sched.timer_alloc([this](int32_t) { s1_ack_callback2(); });
	m_ack_timer[2] = sched.timer_alloc([this](int32_t) { s2_ack_callback(); });
	// what the legacy model had pending is MAME's timers' now
	m_int_next = m_sp0_next = m_irq1_clear = NEVER;
	m_reg_active = false;
}

void Dcs2::abort_timeslice()
{
	// MAME's device_execute_interface::abort_timeslice: the program stops after the instruction that is running (a translated
	// block: after the block), and the rest of the slice is not counted as time
	if (!m_chunk)
		return;
	const int rem = m_cpu->icount();
	if (rem > 0)
	{
		m_stolen += rem;
		m_cpu->eat_cycles(rem);
	}
}

void Dcs2::timer_adjusted(int64_t when)
{
	// a timer set to fire before the end of the time slice that is running ends that slice, as MAME's scheduler does it
	if (m_chunk && when < int64_t(m_cyc) + m_chunk - m_stolen)
		abort_timeslice();
}

// ---- the ADSP's internal timer ---------------------------------------------------------------------

void Dcs2::update_timer_count()
{
	if (!m_timer_enable)
		return;
	uint64_t elapsed_cycles = total_cycles() - m_timer_start_cycles;
	uint64_t elapsed_clocks = elapsed_cycles / m_timer_scale;
	if (elapsed_clocks < m_timer_start_count + 1)
	{
		m_timer_start_count -= uint32_t(elapsed_clocks);
		m_control_regs[TIMER_COUNT_REG] = uint16_t(m_timer_start_count);
	}
	else
	{
		elapsed_clocks -= m_timer_start_count + 1;
		uint64_t periods_since_start = elapsed_clocks / (m_timer_period + 1);
		elapsed_clocks -= periods_since_start * (m_timer_period + 1);
		m_timer_start_count = uint32_t(m_timer_period - elapsed_clocks);
		m_control_regs[TIMER_COUNT_REG] = uint16_t(m_timer_start_count);
	}
}

void Dcs2::reset_timer()
{
	if (!m_timer_enable)
		return;
	m_timer_start_cycles = total_cycles();
	m_timers_fired = 0;

	// if the interrupt routine is only the DRAM refresh stub, it need not fire
	if (!m_timer_ignore)
	{
		if (m_internal_program_ram[0x18] == 0x0c0030 &&   // ENA SEC_REG
		    m_internal_program_ram[0x19] == 0x804828 &&   // SI = DM($0482)
		    m_internal_program_ram[0x1a] == 0x904828 &&   // DM($0482) = SI
		    m_internal_program_ram[0x1b] == 0x0c0020 &&   // DIS SEC_REG
		    m_internal_program_ram[0x1c] == 0x0a001f)     // RTI
			m_timer_ignore = true;
	}

	// (when ignored, MAME leaves the timer as it was)
	if (!m_timer_ignore && m_internal_timer)
		m_internal_timer->adjust(m_exec->cycles_to_attotime(uint64_t(m_timer_scale) * (m_timer_start_count + 1)));
	else if (!m_timer_ignore)
	{
		m_int_next = int64_t(m_timer_start_cycles + uint64_t(m_timer_scale) * (m_timer_start_count + 1));
		timer_adjusted(m_int_next);
	}
}

void Dcs2::timer_enable(int state)
{
	if (state)
	{
		m_timer_enable = true;
		reset_timer();
	}
	else
	{
		update_timer_count();
		m_timer_enable = false;
		m_int_next = NEVER;
		if (m_internal_timer) m_internal_timer->reset();
	}
}

void Dcs2::internal_timer_fire()
{
	m_timers_fired++;
	const int64_t target = int64_t(m_timer_start_cycles + uint64_t(m_timer_scale) * (m_timer_start_count + 1 + m_timers_fired * uint64_t(m_timer_period + 1)));
	if (m_internal_timer)
	{
		// (MAME: relative to now, a uint64 for the cycles; a target already past wraps to a huge one)
		const int64_t rel = target - int64_t(total_cycles());
		if (!m_timer_ignore && (m_timer_period > 10 || m_timer_scale > 1))
			m_internal_timer->adjust(m_exec->cycles_to_attotime(uint64_t(rel)));
		set_line(ADSP2115_TIMER, ASSERT_LINE);
		set_line(ADSP2115_TIMER, CLEAR_LINE);
		return;
	}
	if (!m_timer_ignore && (m_timer_period > 10 || m_timer_scale > 1))
		m_int_next = std::max<int64_t>(target, int64_t(m_cyc) + 1);
	else
		m_int_next = NEVER;
	// the IRQ line is edge triggered
	m_cpu->set_input(ADSP2115_TIMER, ASSERT_LINE);
	m_cpu->set_input(ADSP2115_TIMER, CLEAR_LINE);
}

// ---- control registers -------------------------------------------------------------------------------

uint16_t Dcs2::adsp_control_r(uint32_t off)
{
	switch (off)
	{
	case PROG_FLAG_DATA_REG:
	{
		const uint16_t r = (m_control_regs[PROG_FLAG_CONTROL_REG] & m_control_regs[PROG_FLAG_DATA_REG]) |
		                   (m_progflags & ~m_control_regs[PROG_FLAG_CONTROL_REG]);
		m_progflags ^= 0x6;
		return r;
	}
	case IDMA_CONTROL_REG:
		return 0xffff;   // (the IDMA address is the 2181's)
	case TIMER_COUNT_REG:
		update_timer_count();
		return m_control_regs[off];
	default:
		return m_control_regs[off];
	}
}

void Dcs2::adsp_control_w(uint32_t off, uint16_t data)
{
	m_control_regs[off] = data;
	switch (off)
	{
	case SYSCONTROL_REG:
		if (data & 0x0200)
		{
			// bit 9: software reboot from the ROM page (MAME pulses the RESET line: a synchronize)
			if (m_exec)
				m_exec->pulse_input_line(msched::LINE_RESET, msched::attotime::zero);
			else
			{
				abort_timeslice();
				m_cpu->reset();
			}
			boot();
			m_control_regs[SYSCONTROL_REG] = 0;
		}
		// SPORT1 disabled: no sound, no sample timer
		if ((data & 0x0800) == 0)
		{
			set_dac_enabled(false);
			m_reg_active = false;
			if (m_reg_timer) m_reg_timer->reset();
		}
		// SPORT0 enabled: the program uses it as a 1 kHz timer
		if (m_sport0_timer)
		{
			if (data & 0x1000)
				m_sport0_timer->adjust(msched::attotime::from_usec(10), 0, msched::attotime::from_hz(1000));
			else
				m_sport0_timer->reset();
		}
		else if (data & 0x1000)
		{
			m_sp0_next = int64_t(total_cycles()) + CYC_10US;
			timer_adjusted(m_sp0_next);
		}
		else
			m_sp0_next = NEVER;
		break;

	case S1_AUTOBUF_REG:
		if ((data & 0x0002) == 0)
		{
			set_dac_enabled(false);
			m_reg_active = false;
			if (m_reg_timer) m_reg_timer->reset();
		}
		break;

	case TIMER_SCALE_REG:
	{
		const uint32_t s = (data & 0xff) + 1;
		if (s != m_timer_scale)
		{
			update_timer_count();
			m_timer_scale = s;
			reset_timer();
		}
		break;
	}
	case TIMER_COUNT_REG:
		m_timer_start_count = data;
		reset_timer();
		break;
	case TIMER_PERIOD_REG:
		if (data != m_timer_period)
		{
			update_timer_count();
			m_timer_period = data;
			reset_timer();
		}
		break;
	}
}

// ---- SPORT1 autobuffer -> PCM, SPORT0 tick ---------------------------------------------------------

void Dcs2::set_dac_enabled(bool e)
{
	if (e == m_dac_enabled)
		return;
	m_dac_enabled = e;
	if (on_audio_enable)
		on_audio_enable(e);
}

void Dcs2::sound_tx(int port, uint32_t)
{
	if (port != 1)
		return;

	if ((m_control_regs[SYSCONTROL_REG] & 0x0800) && (m_control_regs[S1_AUTOBUF_REG] & 0x0002))
	{
		m_ireg = (m_control_regs[S1_AUTOBUF_REG] >> 9) & 7;
		int mreg = (m_control_regs[S1_AUTOBUF_REG] >> 7) & 3;
		mreg |= m_ireg & 0x04;   // the msb comes from the I register
		const int lreg = m_ireg;

		uint16_t source = uint16_t(m_cpu->ireg(m_ireg));
		m_incs = uint16_t(m_cpu->mreg(mreg));
		m_size = uint16_t(m_cpu->lreg(lreg));

		// some DCS versions have not incremented yet: the lower 4 bits are cleared
		source &= ~0xf;
		m_cpu->set_ireg_state(m_ireg, source);
		m_ireg_base = source;
		recompute_sample_rate();
		return;
	}

	set_dac_enabled(false);
	m_reg_active = false;
	if (m_reg_timer) m_reg_timer->reset();
}

void Dcs2::recompute_sample_rate()
{
	if (m_reg_timer)
	{
		// MAME's attotime arithmetic, to the attosecond
		constexpr uint32_t channels = 2;
		msched::attotime sample_period;
		if (m_control_regs[S1_CONTROL_REG] & 0x4000)
		{
			sample_period = msched::attotime::from_hz(uint32_t(ADSP_CLOCK)) * uint32_t(2 * (m_control_regs[S1_SCLKDIV_REG] + 1));
			sample_period *= 16 * channels;
		}
		else
			sample_period = msched::attotime::from_hz(31250);
		m_sample_rate = 1.0 / sample_period.as_double();   // (dmadac: the frequency as_hz gives)
		set_dac_enabled(true);
		if (m_incs)
		{
			const msched::attotime period = (sample_period * m_size) / (2 * channels * m_incs);
			m_reg_timer->adjust(period, 0, period);
		}
		return;
	}
	constexpr int channels = 2;
	double frame_period;   // seconds per stereo frame
	if (m_control_regs[S1_CONTROL_REG] & 0x4000)
		frame_period = (1.0 / ADSP_CLOCK) * (2.0 * (m_control_regs[S1_SCLKDIV_REG] + 1)) * (16.0 * channels);
	else
		frame_period = 1.0 / 31250.0;   // external clock

	m_sample_rate = 1.0 / frame_period;
	set_dac_enabled(true);

	// a timer every half buffer (left as it was when there is no increment, as in MAME)
	if (m_incs)
	{
		const double period = (frame_period * m_size) / (2.0 * channels * m_incs);
		m_reg_period = period * ADSP_CLOCK;
		m_reg_next = double(total_cycles()) + m_reg_period;
		m_reg_active = m_reg_period > 0;
		if (m_reg_active)
			timer_adjusted(int64_t(std::ceil(m_reg_next)));
	}
}

void Dcs2::dcs_irq()
{
	int reg = int(m_cpu->ireg(m_ireg));
	const int count = std::min(m_size / (2 * (m_incs ? m_incs : 1)), 0x800);
	int16_t buffer[0x800];
	for (int i = 0; i < count; i++)
	{
		buffer[i] = int16_t(space_read(uint32_t(reg)));
		reg += m_incs;
	}
	const int frames = count / 2;
	if (on_audio && frames > 0)
	{
		// DCS channel 0 is the right speaker, channel 1 the left one (midvplus' add_route)
		int16_t lr[0x800];
		for (int f = 0; f < frames; f++)
		{
			lr[f * 2 + 0] = buffer[f * 2 + 1];
			lr[f * 2 + 1] = buffer[f * 2 + 0];
		}
		on_audio(lr, frames, m_sample_rate);
	}

	m_ireg_base = uint16_t(m_cpu->get_ibase(m_ireg));
	if (reg >= int(m_ireg_base) + m_size)
	{
		reg = m_ireg_base;
		// the (internal) IRQ1 for one cycle
		if (m_exec)
			m_exec->pulse_input_line(ADSP2115_IRQ1, m_exec->minimum_quantum_time());
		else
		{
			m_cpu->set_input(ADSP2115_IRQ1, ASSERT_LINE);
			m_irq1_clear = int64_t(m_cyc) + 1;
		}
	}
	m_cpu->set_ireg_state(m_ireg, uint32_t(reg));
}

void Dcs2::sport0_irq()
{
	// The program reads, changes and writes the output control register outside the interrupt; a tick right after such a
	// read is skipped, as MAME does (else sound is lost in time, see CarnEvil)
	const uint64_t diff = total_cycles() - m_output_control_cycles;
	if (diff > 5)
	{
		set_line(ADSP2115_SPORT0_RX, ASSERT_LINE);
		set_line(ADSP2115_SPORT0_RX, CLEAR_LINE);
	}
}
