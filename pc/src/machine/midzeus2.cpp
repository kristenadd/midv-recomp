// Midway Zeus 2 board (Cruis'n Exotica) -- see midzeus2.h
#include "midzeus2.h"

#include "../audio/dcs2.h"
#include "../video/zeus2.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <chrono>
#include <thread>

#include "../../third_party/miniz/miniz.h"

namespace {

// the I/O ASIC's registers (midwayic.cpp); Exotica's shuffle map is the standard one, the identity
enum
{
	IOASIC_PORT0, IOASIC_PORT1, IOASIC_PORT2, IOASIC_PORT3, IOASIC_UARTCONTROL, IOASIC_UARTOUT, IOASIC_UARTIN, IOASIC_COIN,
	IOASIC_SOUNDCTL, IOASIC_SOUNDOUT, IOASIC_SOUNDSTAT, IOASIC_SOUNDIN, IOASIC_PICOUT, IOASIC_PICIN, IOASIC_INTSTAT, IOASIC_INTCTL
};

// MAME's revisions of the set: the program ROMs (u10, u11; crusnexoe also u12, u13) that differ from the parent's
struct ExoticaSet { const char *version, *u10, *u11, *u12, *u13; };
const ExoticaSet kSets[] = {
	{"exotica-2.4", "cruisn_exotica_u10_rev_2.4.u10", "cruisn_exotica_u11_rev_2.4.u11", nullptr, nullptr},
	{"exotica-2.0", "crusnexoa/cruisn_exotica_u10_rev_2.0.u10", "crusnexoa/cruisn_exotica_u11_rev_2.0.u11", nullptr, nullptr},
	{"exotica-1.6", "crusnexob/cruisn_exotica_u10_rev_1.6.u10", "crusnexob/cruisn_exotica_u11_rev_1.6.u11", nullptr, nullptr},
	{"exotica-1.3", "crusnexoc/cruisn_exotica_u10_rev_1.3.u10", "crusnexoc/cruisn_exotica_u11_rev_1.3.u11", nullptr, nullptr},
	{"exotica-1.0b8764", "crusnexod/cruisn_exotica_u10_rev.1.0.u10", "crusnexod/cruisn_exotica_u11_rev.1.0.u11", nullptr, nullptr},
	{"exotica-1.0b8643", "crusnexoe/cruisin_exotica_u10_98bf_1-31-00_rev_1.0.u10", "crusnexoe/cruisin_exotica_u11_db5a_1-31-00_rev_1.0.u11",
	 "crusnexoe/cruisin_exotica_u12_8e33_1-31-00_rev_1.0.u12", "crusnexoe/cruisin_exotica_u13_2c9c_1-31-00_rev_1.0.u13"},
};

bool zip_entry(mz_zip_archive &z, const char *name, std::vector<uint8_t> &out)
{
	const int i = mz_zip_reader_locate_file(&z, name, nullptr, 0);
	if (i < 0) return false;
	size_t n = 0;
	void *p = mz_zip_reader_extract_to_heap(&z, uint32_t(i), &n, 0);
	if (!p) return false;
	out.assign(static_cast<uint8_t *>(p), static_cast<uint8_t *>(p) + n);
	mz_free(p);
	return true;
}

// ROM_LOAD32_WORD into a 32-bit LE region: the file's 16-bit words go to the low (hi = false) or high halves of the words
void load32_word(std::vector<uint32_t> &region, size_t first_word, const std::vector<uint8_t> &rom, bool hi)
{
	const size_t n = rom.size() / 2;
	for (size_t i = 0; i < n && first_word + i < region.size(); i++)
	{
		const uint32_t w = uint32_t(rom[2 * i]) | (uint32_t(rom[2 * i + 1]) << 8);
		uint32_t &d = region[first_word + i];
		d = hi ? (d & 0x0000ffffu) | (w << 16) : (d & 0xffff0000u) | w;
	}
}

uint8_t make_bcd(int v) { return uint8_t(((v / 10) << 4) | (v % 10)); }
uint8_t from_bcd(uint8_t v) { return uint8_t((v >> 4) * 10 + (v & 15)); }
int inc_bcd(uint8_t *data, int mask, int min, int max)
{
	int bcd = (*data + 1) & mask;
	int carry = 0;
	if ((bcd & 0x0f) > 9) { bcd &= 0xf0; bcd += 0x10; }
	if (bcd > max) { bcd = min; carry = 1; }
	*data = uint8_t((*data & ~mask) | (bcd & mask));
	return carry;
}

// the timekeeper's registers in its 32 KB (m48t35_device)
constexpr uint32_t TK_CONTROL = 0x7ff8, TK_SECONDS = 0x7ff9, TK_MINUTES = 0x7ffa, TK_HOURS = 0x7ffb, TK_DAY = 0x7ffc,
                   TK_DATE = 0x7ffd, TK_MONTH = 0x7ffe, TK_YEAR = 0x7fff;
constexpr uint8_t TK_CONTROL_W = 0x80, TK_CONTROL_R = 0x40, TK_SECONDS_ST = 0x80, TK_DAY_CEB = 0x20, TK_DAY_CB = 0x10;

// the FireWire link's bits (tsb12lv01a.h)
constexpr uint32_t FW_CTRL_RSTTX = 0x00200000, FW_CTRL_RSTRX = 0x00100000;
constexpr uint32_t FW_INT_INT = 0x80000000, FW_INT_PHYRRX = 0x20000000, FW_INT_TXRDY = 0x04000000;
constexpr uint32_t FW_FIFO_CLRATF = 0x80000000, FW_FIFO_CLRITF = 0x40000000, FW_FIFO_CLRGRF = 0x20000000;
constexpr uint32_t FW_FIFO_ATF_SIZE_SHIFT = 9, FW_FIFO_ATF_SIZE_MASK = 0x0003fe00, FW_FIFO_ITF_SIZE_MASK = 0x000001ff;
constexpr uint32_t FW_FIFO_RW_BITS = 0x07fc0000 | FW_FIFO_ATF_SIZE_MASK | FW_FIFO_ITF_SIZE_MASK;
constexpr uint32_t FW_PHY_RDPHY = 0x80000000, FW_PHY_WRPHY = 0x40000000, FW_PHY_RGAD_MASK = 0x0f000000, FW_PHY_RGDATA_MASK = 0x00ff0000;
constexpr uint32_t FW_PHY_RXAD_MASK = 0x00000f00, FW_PHY_RXDATA_MASK = 0x000000ff;

} // namespace

MidZeus2::MidZeus2()
	: m_ram0(0x40000, 0), m_ram1(0x40000, 0), m_iram(tms320c3x_device::PAGE_WORDS, 0xffffffffu), m_nvram(0x20000, 0xffffffffu),
	  m_frame(size_t(FRAME_STRIDE) * 1024, 0), m_tk(0x8000, 0xff)
{
	std::fill(std::begin(m_unmapped_page), std::end(m_unmapped_page), 0xffffffffu);
	std::memset(m_pic_nvram, 0xff, sizeof(m_pic_nvram));   // (midway_serial_pic2_device's default)
	m_bus = std::make_unique<tms320c3x_device::bus_t>();
	m_bus->ctx = this;
	m_bus->slow_read = &MidZeus2::bus_read_thunk;
	m_bus->slow_write = &MidZeus2::bus_write_thunk;
	m_cpu = std::make_unique<tms320c3x_device>(m_bus.get(), tms320c3x_device::CHIP_TYPE_TMS320C32, 2);
	m_cpu->native_kinds = 3u << 14;   // (the hand-written routines: Exotica's own; the others are the V-Unit games')
	m_cpu->recomp_enabled = false;   // (the recompiled programs are the V-Unit games' too: Exotica runs on the interpreter for now)

	// MAME's machine, in its order: the sound manager's update timer (made with the machine), then the devices' starts
	m_sched = std::make_unique<msched::scheduler>();
	m_sound_update_timer = m_sched->timer_alloc([](int32_t) {});
	m_sound_update_timer->adjust(msched::attotime::from_hz(50), 0, msched::attotime::from_hz(50));

	// maincpu: TMS320C32, XTAL(60'000'000)
	m_exec = &m_sched->add_device(CPU_CLOCK, 2);
	m_exec->icountptr = m_cpu->icount_ptr();
	m_exec->run = [this](int cycles) { m_cpu->run(cycles); };
	m_exec->set_input = [this](int line, int state) { m_cpu->set_input(line, state); };
	m_exec->device_reset = [this]() { m_cpu->reset(); };

	// screen: set_raw(ZEUS2_VIDEO_CLOCK / 4, 666, 0, 512, 438, 0, 400), until the game programs the CRTC
	m_screen = std::make_unique<msched::screen>(*m_sched);
	m_screen->set_raw((ZEUS2_VIDEO_CLOCK / 4).value(), 666, 0, 512, 438, 0, 400);
	m_screen->draw = [this](int y0, int y1) {
		const msched::rect &v = m_screen->visible_area();
		const int x1 = std::min(v.right(), FRAME_STRIDE - 1);
		const int last = std::min(y1, 1023);
		if (m_zeus->split())
		{
			if (m_zeus->set_up()) m_shown = true;
			m_zeus->split_rows(y0, last, v.left(), x1);
			return;
		}
		if (m_zeus->screen_update(m_frame.data(), FRAME_STRIDE, y0, last, v.left(), x1))
			m_shown = true;
		else
			for (int y = y0; y <= last; y++) std::fill_n(&m_frame[size_t(y) * FRAME_STRIDE], FRAME_STRIDE, 0u);
		if (m_zeus->hd_on() && size_t(last + 1) * m_zeus->m_hd_scale * m_hd_stride <= m_hd_frame.size())
			m_zeus->screen_update_hd(m_hd_frame.data(), m_hd_stride, y0, last);
	};
	m_screen->on_frame = [this]() { m_frame_done = true; };
	m_screen->start();

	// zeus
	m_zeus = std::make_unique<zeus2_device>();
	m_zeus->m_sched = m_sched.get();
	m_zeus->m_screen.s = m_screen.get();
	m_zeus->set_system_type(zeus2_device::CRUSNEXO);
	m_zeus->m_vsync = [this](int s) { vsync_changed(s); };
	m_zeus->m_irq = [this](int) { m_exec->set_input_line(TMS320C3X_IRQ2, ASSERT_LINE); };   // (midzeus2_state::zeus_irq)
	m_zeus->device_start();
	m_zeus->on_rows = [this](int y0, int y1, int x0, int x1) {
		if (!m_zeus->screen_update(m_frame.data(), FRAME_STRIDE, y0, y1, x0, x1))
			for (int y = y0; y <= y1; y++) std::fill_n(&m_frame[size_t(y) * FRAME_STRIDE], FRAME_STRIDE, 0u);
		if (m_zeus->hd_on() && size_t(y1 + 1) * m_zeus->m_hd_scale * m_hd_stride <= m_hd_frame.size())
			m_zeus->screen_update_hd(m_hd_frame.data(), m_hd_stride, y0, y1);
	};
	m_zeus->on_frame_end = [this]() { if (on_picture) on_picture(); };
	// (dcs: in load_roms, which makes the board)

	// m48t35: the second, and the watchdog (never)
	m_tk_timer = m_sched->timer_alloc([this](int32_t) { tk_tick(); });
	m_tk_timer->adjust(msched::attotime::from_seconds(1), 0, msched::attotime::from_seconds(1));
	m_tk_watchdog_timer = m_sched->timer_alloc([](int32_t) {});
	m_tk_watchdog_timer->adjust(msched::attotime::never);
	// ioasic: the PIC2's time-write window
	m_pic_time_timer = m_sched->timer_alloc([this](int32_t) { m_pic_time_just_written = false; });
	// fw_phy
	m_phy_reset_timer = m_sched->timer_alloc([this](int32_t p) { phy_reset_tick(p); });
	// midzeus_state::machine_start: the C32's two timers
	for (msched::timer *&t : m_c32_timer)
		t = m_sched->timer_alloc([](int32_t) {});
}

MidZeus2::~MidZeus2()
{
	m_zeus->split_stop();
	m_dcs_ring.reset();
}

// ---- the sound board's thread (threads) --------------------------------------------------------------------------------

// an item: the board runs up to its time, then what it says is done to it
void MidZeus2::dcs_run(const DcsItem &it)
{
	m_dcs_item = it;
	m_dcs_stopped = false;
	m_dcs_stop->adjust(it.at - m_dcs_sched->time());
	while (!m_dcs_stopped) m_dcs_sched->timeslice();
}

void MidZeus2::frame_sync()
{
	m_zeus->split_sync();
	if (m_dcs_ring) m_dcs_ring->sync();
}

// The main loop waits for the vertical blank on a word of RAM that its interrupt clears (2.4: 82A0): LDI 1,R1 /
// STI R1,(w) / LDI (w),R0 / BNE back to the load.
void MidZeus2::find_wait()
{
	m_wait_at = ~0u;
	m_cpu->hook_pc[kWaitHook] = m_cpu->hook_pc[kWaitHook + 1] = m_cpu->hook_pc[kWaitHook + 2] = m_cpu->hook_pc[kWaitHook + 4] = ~0u;
	m_reply_at[0] = m_reply_at[1] = ~0u;
	m_reply_slice = msched::attotime::never;
	m_sort_at = ~0u;
	m_sort_done = false;
	if (!threads) return;
	// The sort (2.4: BDCB): passes over the list from the head's word until the timer's count passes R2:
	// LDI (timer),AR4 / LDI 14h,IR0 / LDI (limit),R2 / LDI 0,R4 / LDI (head),AR0 / ... / ADDI 1,R4 / BR to the last load
	for (uint32_t i = 0; i + 0x20 < 0x20000; i++)
		if ((m_ram0[i] >> 16) == 0x082C && m_ram0[i + 1] == 0x08710014 && (m_ram0[i + 2] >> 16) == 0x0822 && m_ram0[i + 3] == 0x08640000 &&
		    (m_ram0[i + 4] >> 16) == 0x0828 && m_ram0[i + 5] == 0x0840001B && m_ram0[i + 0xB] == 0x23E04140 && m_ram0[i + 0xC] == 0x6A0A000B &&
		    m_ram0[i + 0x18] == 0x04C2C400 && m_ram0[i + 0x19] == 0x6A070006 && m_ram0[i + 0x1E] == 0x02640001 && m_ram0[i + 0x1F] == 0x6A00FFE4)
		{
			m_sort_head = m_ram0[i + 4] & 0xffff;
			m_sort_at = i + 0x1E;
			m_cpu->hook_pc[kWaitHook + 1] = m_sort_at;
			break;
		}
	// (the replies': SUBI 1,R5 / BN <out of time> / LDI *AR0,R0 / TSTB 40h,R0 / BZ back)
	int replies = 0;
	for (uint32_t i = 0; i + 4 < 0x20000 && replies < 2; i++)
		if (m_ram0[i] == 0x18650001 && (m_ram0[i + 1] >> 16) == 0x6A08 && m_ram0[i + 2] == 0x0840C000 && m_ram0[i + 3] == 0x1A600040 && m_ram0[i + 4] == 0x6A05FFFB)
		{
			m_cpu->hook_pc[kWaitHook + 2 + 2 * replies] = i;
			m_reply_at[replies++] = i;
		}
	for (uint32_t i = 0; i + 3 < 0x20000; i++)
		if (m_ram0[i] == 0x08610001 && (m_ram0[i + 1] >> 16) == 0x1521 && (m_ram0[i + 2] >> 16) == 0x0820 && m_ram0[i + 3] == 0x6A06FFFE &&
		    (m_ram0[i + 1] & 0xffff) == (m_ram0[i + 2] & 0xffff))
		{
			m_wait_at = i + 2;
			m_wait_word = m_ram0[i + 2] & 0xffff;
			m_cpu->hook_pc[kWaitHook] = m_wait_at;
			return;
		}
}

bool MidZeus2::wait_hook()
{
	if (m_tests_at[0]) chip_tests_back();   // (the main loop: the power-up is over)
	if (m_ram0[m_wait_word] == 0) return false;
	waits_skipped++;
	wait_cycles_skipped += uint64_t(std::max(0, *m_cpu->icount_ptr()));
	m_cpu->skip_rest_of_slice();   // (nothing but an interrupt changes the word)
	return true;
}

// At the end of a pass (the hook runs before ADDI 1,R4). When the list is in order a pass changes nothing, and all take
// the same time, measured between two of them in one time slice: as many as fit the slice and the time up to the limit
// are left out, whole, and the program runs the last ones itself - it goes on at the same cycle as without this.
bool MidZeus2::sort_hook()
{
	bool sorted = true;
	int n = 0;
	uint32_t p = ram_word(ram_word(m_sort_head) + 0x1B);
	while (p && sorted && ++n < 4096)
	{
		const uint32_t next = ram_word(p + 0x1B);
		if (next && int32_t(ram_word(next + 0x14)) < int32_t(ram_word(p + 0x14))) sorted = false;
		p = next;
	}
	const uint32_t timer = m_cpu->reg(12) - 0x808000;   // (AR4)
	if (!sorted || n >= 4096 || (timer != 0x24 && timer != 0x34)) { m_sort_done = false; return false; }
	const int left = *m_cpu->icount_ptr();
	if (m_sort_done && m_sort_slice == m_sched->basetime() && m_sort_icount > left)
	{
		const int pass = m_sort_icount - left;
		const int64_t ticks = int64_t(int32_t(m_cpu->reg(2))) - int64_t(c32_control_r(timer));
		const bool fast = (m_c32_control[timer - 4] & 0x200) != 0;   // (c32_control_r: 15 or 10 million a second, 30 million cycles)
		const int64_t cycles = std::min<int64_t>(ticks * (fast ? 2 : 3), left);
		const int64_t passes = cycles / pass - 1;
		if (passes > 0)
		{
			*m_cpu->icount_ptr() -= int(passes) * pass;
			m_cpu->set_reg(4, m_cpu->reg(4) + uint32_t(passes));
			sort_cycles_skipped += uint64_t(passes) * uint64_t(pass);
		}
	}
	m_sort_done = true;
	m_sort_slice = m_sched->basetime();
	m_sort_icount = *m_cpu->icount_ptr();
	return false;
}

// The power-up's CPU BOARD TEST (2.4: 72CE; the V-Unit games' TEST_CHIPS, rom_patches.cpp skip_chip_tests): seven words a
// chip - what to add up, the box's corners, the name, 1 for a ROM. A first word -1 with a 0 for the ROM ends the list, so
// the first chip gets those, in both boards' lists; the words are put back when the game's main loop runs, for the TEST
// menu. Then the screen stands for 9001 x 10001 NOPs: LDI 2328h,AR5 / RPTS 2710h / NOP / DBU AR5: a hook at the RPTS ends it.
void MidZeus2::find_chip_tests()
{
	m_tests_at[0] = m_tests_at[1] = 0;
	m_tests_pause = m_cpu->hook_pc[kWaitHook + 3] = ~0u;
	if (!skip_chip_tests) return;
	int lists = 0;
	for (uint32_t i = 0; i + 14 * 7 < 0x20000 && lists < 2; i++)
	{
		if (m_ram0[i + 1] != 0x5F || m_ram0[i + 2] != 0x50 || m_ram0[i + 3] != 0x9B || m_ram0[i + 4] != 0x60) continue;   // U10
		bool all = true;
		for (uint32_t k = 0; k < 14 && all; k++)
		{
			const uint32_t *e = &m_ram0[i + k * 7];
			all = e[0] >= 0xA00000 && e[0] < 0xC00000 && e[1] < e[3] && e[3] < 512 && e[2] < e[4] && e[4] < 400 && e[6] == 1;
		}
		if (all) m_tests_at[lists++] = i;
	}
	uint32_t pause = 0;
	for (uint32_t i = 1; i + 3 < 0x20000 && !pause; i++)
		if (m_ram0[i - 1] == 0x086D2328 && m_ram0[i] == 0x13FB2710 && m_ram0[i + 1] == 0x0C800000 && m_ram0[i + 2] == 0x6F40FFFD) pause = i;
	if (lists != 2 || !pause) { m_tests_at[0] = m_tests_at[1] = 0; return; }
	for (int n = 0; n < 2; n++)
	{
		uint32_t *e = &m_ram0[m_tests_at[n]];
		m_tests_word[n][0] = e[0]; m_tests_word[n][1] = e[6];
		e[0] = 0xffffffff; e[6] = 0;
	}
	m_tests_pause = m_cpu->hook_pc[kWaitHook + 3] = pause;
}

void MidZeus2::chip_tests_back()
{
	for (int n = 0; n < 2; n++)
		if (m_tests_at[n]) { uint32_t *e = &m_ram0[m_tests_at[n]]; e[0] = m_tests_word[n][0]; e[6] = m_tests_word[n][1]; m_tests_at[n] = 0; }
	m_tests_pause = ~0u;   // (the hook stays, and does nothing)
}

// The waits for a word of the sound board (2.4: C64A, C663), looked for as often as the time allows:
// SUBI 1,R5 / BN <out of time> / LDI *AR0,R0 (SOUNDSTAT) / TSTB 40h,R0 / BZ back. With the board on a thread of its own
// every look costs a hand-over from core to core and back, 100,000 a picture: while the board starts up (490 pictures of
// the power-up) that was 130 ms a picture on the cabinet. Here the board runs on until it has a word or the slice ends
// (nothing but the wait happens on this side meanwhile), and the passes that would have found nothing are left out,
// whole: the program itself looks at the same cycle as it would have without this.
bool MidZeus2::reply_hook()
{
	int &icount = *m_cpu->icount_ptr();
	const int left = icount, pass = m_reply_icount - left, offset = m_reply_icount - m_reply_poll;
	if (m_dcs_ring && m_reply_slice == m_sched->basetime() && m_reply_pc == m_cpu->pc() && pass > 0 && offset > 0 && offset < pass)
	{
		const int most = std::min(int64_t(left - offset) / pass - 1, int64_t(int32_t(m_cpu->reg(5))) - 1);
		if (most > 0)
		{
			auto look = [&](int k) { icount = left - k * pass - offset; const msched::attotime t = now(); icount = left; return t; };   // (when the k-th look from here is)
			m_dcs_ring->push({look(most), 4, 0});
			m_dcs_ring->sync();
			const msched::attotime reached = m_dcs_sched->time();
			int lo = 0, hi = most;   // (the first look not before that time)
			while (lo < hi) { const int mid = (lo + hi) / 2; if (look(mid) < reached) lo = mid + 1; else hi = mid; }
			m_dcs_told = reached;
			icount -= lo * pass;
			m_cpu->set_reg(5, m_cpu->reg(5) - uint32_t(lo));
			reply_cycles_skipped += uint64_t(lo) * uint64_t(pass);
		}
	}
	m_reply_slice = m_sched->basetime();
	m_reply_pc = m_cpu->pc();
	m_reply_icount = icount;
	return false;
}

// ---- ROMs ------------------------------------------------------------------------------------------------------------

bool MidZeus2::load_roms(const std::string &zip_path, const std::string &version, std::string &err)
{
	const ExoticaSet *set = nullptr;
	for (const ExoticaSet &s : kSets)
		if (version == s.version) set = &s;
	if (!set) { err = "unknown Cruis'n Exotica version " + version; return false; }

	mz_zip_archive z{};
	if (!mz_zip_reader_init_file(&z, zip_path.c_str(), 0)) { err = "cannot open " + zip_path; return false; }
	std::vector<uint8_t> rom;
	auto need = [&](const char *name) {
		if (zip_entry(z, name, rom)) return true;
		err = std::string("missing in the ROM set: ") + name;
		return false;
	};
	bool ok = true;

	// sound: u2 at 0 and again at 0x200000, u3 at 0x400000, u4 at 0x800000 (bytes; ROM_REGION16_LE, so words are byte pairs)
	m_dcs_rom.assign(0xc00000 / 2, 0xffff);
	auto put_dcs = [&](size_t byte_off) {
		for (size_t i = 0; i + 1 < rom.size() && byte_off + i + 1 < 0xc00000; i += 2)
			m_dcs_rom[(byte_off + i) / 2] = uint16_t(rom[i] | (rom[i + 1] << 8));
	};
	ok = ok && need("cruisn_exotica_u2_rev.1.0.u2"); if (ok) { put_dcs(0); put_dcs(0x200000); }
	ok = ok && need("cruisn_exotica_u3_rev.1.0.u3"); if (ok) put_dcs(0x400000);
	ok = ok && need("cruisn_exotica_u4_rev.1.0.u4"); if (ok) put_dcs(0x800000);

	// program and data: maindata 0x800000 bytes, bankeddata 0x3000000 bytes
	m_maindata.assign(0x800000 / 4, 0);
	ok = ok && need(set->u10); if (ok) load32_word(m_maindata, 0, rom, false);
	ok = ok && need(set->u11); if (ok) load32_word(m_maindata, 0, rom, true);
	ok = ok && need(set->u12 ? set->u12 : "cruisn_exotica_u12_rev.1.0.u12"); if (ok) load32_word(m_maindata, 0x400000 / 4, rom, false);
	ok = ok && need(set->u13 ? set->u13 : "cruisn_exotica_u13_rev.1.0.u13"); if (ok) load32_word(m_maindata, 0x400000 / 4, rom, true);
	m_banked.assign(0x3000000 / 4, 0);
	const struct { const char *lo, *hi; size_t at; } banks[] = {
		{"cruisn_exotica_u14_rev.1.0.u14", "cruisn_exotica_u15_rev.1.0.u15", 0x0000000},
		{"cruisn_exotica_u16_rev.1.0.u16", "cruisn_exotica_u17_rev.1.0.u17", 0x0800000},
		{"cruisn_exotica_u22_rev.1.0.u22", "cruisn_exotica_u23_rev.1.0.u23", 0x1000000},
		{"cruisn_exotica_u24_rev.1.0.u24", "cruisn_exotica_u25_rev.1.0.u25", 0x1800000},
		{"cruisn_exotica_u18_rev.1.0.u18", "cruisn_exotica_u19_rev.1.0.u19", 0x2000000},
	};
	for (const auto &b : banks)
	{
		ok = ok && need(b.lo); if (ok) load32_word(m_banked, b.at / 4, rom, false);
		ok = ok && need(b.hi); if (ok) load32_word(m_banked, b.at / 4, rom, true);
	}
	mz_zip_reader_end(&z);
	if (!ok) return false;
	m_version = version;

	// the sound board: MAME's dcs2_audio_2104_device on this region, its ADSP the scheduler's second device
	m_dcs = std::make_unique<Dcs2>(m_dcs_rom.data(), m_dcs_rom.size(), Dcs2::Variant::Rom2104);
	if (threads) m_dcs_sched = std::make_unique<msched::scheduler>();
	m_dcs->attach(threads ? *m_dcs_sched : *m_sched, *m_exec);
	if (threads)
		m_dcs_stop = m_dcs_sched->timer_alloc([this](int32_t) {
			if (m_dcs_item.kind == 1) m_dcs->reset_w(m_dcs_item.data);
			else if (m_dcs_item.kind == 2) m_dcs->data_w(uint16_t(m_dcs_item.data));
			else if (m_dcs_item.kind == 3) m_dcs->ack_w();
			m_dcs_stopped = true;
		});
	m_dcs->on_audio = [this](const int16_t *s, int n, double rate) { if (on_audio) on_audio(s, n, rate); };
	m_dcs->on_output_full = [this](int s) { if (s) m_io_sound_irq |= 0x0040; else m_io_sound_irq &= ~0x0040; if (!m_dcs_ring) ioasic_update_irq(); };
	m_dcs->on_input_empty = [this](int s) { if (s) m_io_sound_irq |= 0x0080; else m_io_sound_irq &= ~0x0080; if (!m_dcs_ring) ioasic_update_irq(); };   // (threads: when the main CPU reads the register)
	m_dcs->on_output = [this]() { if (m_dcs_ring && m_dcs_item.kind == 4) m_dcs_stopped = true; };   // (the board's thread: dcs_run)
	m_dcs->fifo_status_r = [this]() { return ioasic_fifo_status(); };
	m_dcs->fifo_data_r = []() { return uint16_t(0); };

	// the bus: RAM and ROM straight to the core, the rest through bus_read / bus_write
	for (int p = 0; p < tms320c3x_device::PAGE_COUNT; p++) { m_bus->rpage[p] = nullptr; m_bus->wpage[p] = nullptr; }
	const int pw = tms320c3x_device::PAGE_WORDS;
	for (int p = 0; p < 0x40000 / pw; p++)
	{
		m_bus->rpage[p] = m_bus->wpage[p] = &m_ram0[size_t(p) * pw];
		m_bus->rpage[(0x400000 / pw) + p] = m_bus->wpage[(0x400000 / pw) + p] = &m_ram1[size_t(p) * pw];
	}
	m_bus->rpage[0x87f000 / pw] = m_bus->wpage[0x87f000 / pw] = m_iram.data();
	for (int p = 0; p < 0x200000 / pw; p++)
		m_bus->rpage[(0xa00000 / pw) + p] = &m_maindata[size_t(p) * pw];
	map_bank();
	return true;
}

void MidZeus2::map_bank()
{
	const int pw = tms320c3x_device::PAGE_WORDS;
	const size_t base = size_t(m_bank % 3) * 0x400000;
	for (int p = 0; p < 0x400000 / pw; p++)
		m_bus->rpage[(0xc00000 / pw) + p] = &m_banked[base + size_t(p) * pw];
}

// ---- reset ------------------------------------------------------------------------------------------------------------

void MidZeus2::reset()
{
	m_zeus->split_stop();
	if (m_dcs_ring) m_dcs_ring->sync();
	// midzeus_state::machine_reset: the first 0x40000 words of the program ROM are the RAM's image
	std::copy(m_maindata.begin(), m_maindata.begin() + 0x40000, m_ram0.begin());
	m_ram0[0] <<= 1;
	// (the static program's check of its module: which words a setting's patch wrote - the LOD switch, the draw distance's
	// limits inside the code - against those that have no block)
	m_code_orig.assign(m_ram0.begin(), m_ram0.begin() + 0x20000);
	m_cpu->recomp_pristine = m_code_orig.data();
	if (no_lod)
	{
		std::string log;
		apply_no_lod(m_ram0.data(), 0x20000, &log);
		if (std::getenv("ROMPATCH_LOG")) std::fprintf(stderr, "%s", log.c_str());
	}
	find_menu_blink();
	find_link_places();
	find_draw_distance();
	find_ring();
	find_wait();
	find_chip_tests();
	m_cpu->on_hook = [this]() {
		const uint32_t pc = m_cpu->pc();
		if (pc == m_wait_at) return wait_hook();
		if (pc == m_sort_at) return sort_hook();
		if (pc == m_reply_at[0] || pc == m_reply_at[1]) return reply_hook();
		if (pc == m_tests_pause) { m_cpu->set_reg(13, 0); return false; }
		if (pc == m_cpu->hook_pc[kWaitHook + 3]) return false;
		if (pc == m_ring_at) return ring_hook();
		if (pc == m_dd_kz_at) return dd_kz_hook();
		if (pc == m_dd_pool_at) return dd_pool_hook();
		if (pc == m_df_at) return df_hook();
		if (pc == m_fx_at || pc == m_fx_setup_at || std::find(m_fx_env_at.begin(), m_fx_env_at.end(), pc) != m_fx_env_at.end()) return fx_hook();
		return pc == m_lp_overall_at || pc == m_lp_linked_at ? link_places_hook() : menu_blink_hook(); };
	find_wide_cull();
	m_cpu->fifo_addr = 0x880008;
	m_cpu->on_fifo_words = [this](const uint32_t *w, uint32_t n) { return m_zeus->front_words(w, n); };
	m_cpu->on_fifo_last = [this] { m_zeus->front_words_last(); };
	m_cpu->native_install();
	m_cpu->refresh_hooks();   // (the program is in memory: the translator's search ahead, the module's check)
	m_cmos_protected = true;
	std::memset(m_disk_asic_jr, 0, sizeof(m_disk_asic_jr));
	m_disk_asic_jr[6] = 0xa0;   // Rev3 Athens
	// midzeus2_state::machine_reset
	std::memset(m_disk_asic, 0, sizeof(m_disk_asic));
	m_fw_int_enable = 0;
	m_fw_int = 0;
	m_bank = 0;
	map_bank();
	std::memset(m_c32_control, 0, sizeof(m_c32_control));

	m_zeus->device_reset();
	m_screen->draw(0, 0);

	// I/O ASIC: device_start, then ioasic_reset (the serial PIC's reset generates its serial number)
	std::memset(m_io_reg, 0, sizeof(m_io_reg));
	m_io_reg[IOASIC_SOUNDCTL] = 0x0001;
	m_io_shuffle_active = false;
	m_io_sound_irq = 0x0080;
	m_io_reg[IOASIC_INTCTL] = 0;
	ioasic_update_irq();
	m_pic_latch = 0; m_pic_state = 0; m_pic_index = 0; m_pic_total = 0;
	m_pic_time_just_written = false;
	pic_generate_serial();

	// the FireWire link and PHY (device_reset; the PHY's power-on reset raises the link's PHRST, which is set already)
	m_fw_version = 0x30313042; m_fw_node_address = 0xffff0000; m_fw_ctrl = 0; m_fw_int_status = 0x10000000; m_fw_int_mask = 0;
	m_fw_cycle_timer = 0; m_fw_isoch_port_num = 0; m_fw_fifo_ctrl = 0; m_fw_diag_ctrl = 0; m_fw_phy_access = 0;
	m_fw_atf_status = 0; m_fw_itf_status = 0; m_fw_grf_status = 0;
	std::memset(m_phy_regs, 0, sizeof(m_phy_regs));
	m_phy_regs[0] |= 0x02 | 0x01;          // root node, cable powered
	m_phy_regs[1] |= 0x3f;                 // gap count
	m_phy_regs[2] |= (2 << 6) | 0x20 | 3;  // 400 Mbit/s, enhanced registers, 3 ports (21S851)
	m_phy_regs[3] |= 0x04;                 // port 1 connected
	m_phy_regs[6] |= (1 << 6) | 0x0b;      // cable environment, 11 more registers
	m_phy_reset_timer->adjust(msched::attotime::zero, 0);   // power_on_reset
	m_atf.clear(); m_grf.clear(); m_fw_out.clear(); m_fw_rx.clear(); for (auto &b : m_fw_blocks) b.clear(); for (auto &st : m_fw_state) st.clear();
	m_lp_have = false;
	m_lp_wait.clear();
	m_lp_shift = {};
	for (auto &r : m_lp_rtt) r = {};
	m_fw_members = 0;
	fw_poll();
	fw_bus_reset();

	// the timekeeper's clock from the host's (device_rtc_interface)
	struct tm t;
	host_time(t);
	m_tk_seconds = make_bcd(t.tm_sec); m_tk_minutes = make_bcd(t.tm_min); m_tk_hours = make_bcd(t.tm_hour);
	m_tk_day = make_bcd(t.tm_wday + 1); m_tk_date = make_bcd(t.tm_mday); m_tk_month = make_bcd(t.tm_mon + 1);
	m_tk_year = make_bcd(t.tm_year % 100);
	tk_counters_to_ram();

	// (the sound board was reset when it was made, as MAME's device_reset does; the I/O ASIC does not hold it in reset)
	// midzeus_state::machine_reset resets the CPU again, after every device
	m_exec->reset();
	if (threads)
	{
		m_zeus->split_start(zeus_core);
		if (!m_dcs_ring) m_dcs_ring = std::make_unique<RingWorker<DcsItem>>(1u << 10, dcs_core, [this](const DcsItem &it) { dcs_run(it); });
	}
}

// No level of detail (no_lod). The game decides by an object's depth (its word 14h, the distance ahead of the camera
// as an integer) in four places; each is found by its words (addresses masked), so in every version. In 2.4:
//  * the object loop (6961..6969): an object whose model has a cruder one (the model's word 0) is drawn from that beyond
//    25,000:  LDI *+AR7(14h),R2 / CMPI 25000,R2 / LDIGT R1,AR0. The load becomes a NOP.
//  * the cars (6A5A..6A61, objects with flag 80h): beyond 9,000 the car's second model, beyond 12,000 its third
//    (the table at the car's word 1Dh, -3 and -4), each only if there is one:  CMPI 9000,R0 / LDIGE *-AR0(3),AR1 /
//    LDILT *+AR7(11h),AR1 / CMPI 12000,R0 / LDIGE *-AR0(4),AR1. Always the own model: NOP / LDI / NOP.
//  * the car's parts (6A7C, 6AE0): wheels, driver and the rest are left out beyond 9,000:  LDI *+AR7(14h),R0 /
//    CMPI 9000,R0 / BGE <after them>. The branch becomes a NOP (twice).
//  * the car's shadow (6BD8, 6BF8): none beyond 12,000 (RETSGT, a NOP now) and a flag 4 for the cruder one beyond 9,000
//    (LDIGT 4,R1 becomes LDI 0,R1).
//  * where the parts are placed (1BB0, the cars' process): only up to 9,000 are the wheels turned, steered and sprung
//    and the body set on them; beyond, the parts keep the place they had (a far car drawn with its full model then
//    showed its body beside its shadow). LDI *+AR4(14h),R0 / CMPI 9000,R0 / BGT: the branch becomes a NOP.
// The game's course is not changed: pictures of a race are the same except at the cars and objects far away.
int MidZeus2::apply_no_lod(uint32_t *ram, size_t n, std::string *log)
{
	constexpr uint32_t NOP = 0x0C800000u;
	int object = 0, cars = 0, parts = 0, shadow = 0, place = 0;
	for (size_t a = 0; a + 5 <= n; a++)
	{
		uint32_t *w = ram + a;
		if (w[0] == 0x04E261A8u && w[1] == 0x54880001u && a >= 2 && ram[a - 1] == 0x08420714u)
		{ w[1] = NOP; object++; }
		else if (w[0] == 0x04E02328u && w[1] == 0x55490803u && w[2] == 0x53C90711u && w[3] == 0x04E02EE0u && w[4] == 0x55490804u)
		{ w[1] = NOP; w[2] = 0x08490711u; w[4] = NOP; cars++; }
		else if (w[0] == 0x08400714u && w[1] == 0x04E02328u && (w[2] & 0xffff0000u) == 0x6A0A0000u)
		{ w[2] = NOP; parts++; }
		else if (w[0] == 0x08400714u && w[1] == 0x04E02EE0u && w[2] == 0x78890000u)
		{ w[2] = NOP; shadow++; }
		else if (w[0] == 0x08410714u && w[1] == 0x04E12328u && w[2] == 0x54E10004u && w[3] == 0x54610000u)
		{ w[2] = 0x08610000u; shadow++; }
		else if (w[0] == 0x08400414u && w[1] == 0x04E02328u && (w[2] & 0xffff0000u) == 0x6A090000u)
		{ w[2] = NOP; place++; }
	}
	if (log)
	{
		char line[200];
		std::snprintf(line, sizeof(line), "  level of detail off: objects %d, cars %d, car parts %d (of 2), shadows %d (of 2), parts placed %d\n",
		              object, cars, parts, shadow, place);
		*log += line;
	}
	return object + cars + parts + shadow + place;
}

std::vector<std::vector<uint32_t>> MidZeus2::patch_images() const
{
	std::vector<std::vector<uint32_t>> images;
	for (bool lod : {no_lod, !no_lod})
	{
		std::vector<uint32_t> r(m_maindata.begin(), m_maindata.begin() + 0x20000);
		r[0] <<= 1;
		if (lod) apply_no_lod(r.data(), r.size());
		images.push_back(std::move(r));
	}
	return images;
}

std::vector<std::pair<uint32_t, uint32_t>> MidZeus2::patch_sites() const
{
	std::vector<std::pair<uint32_t, uint32_t>> site;
	const auto img = patch_images();
	for (size_t i = 0; i < img[0].size(); i++)
		if (img[0][i] != img[1][i]) { site.emplace_back(uint32_t(i), img[0][i]); site.emplace_back(uint32_t(i), img[1][i]); }
	std::sort(site.begin(), site.end());
	return site;
}

// The menu blink (fix_menu_blink). In 2.4 at D24C:
//   LDI (1160),AR4          the chosen item's object
//   LDI 7,AR5               8 times:
//   LDI 14h,R0 / CALL pal / STI R0,*+AR4(12h)     the first palette into the object
//   LDI 6,AR2 / CALL wait                          6 pictures
//   LDI 13h,R0 / CALL pal / STI R0,*+AR4(12h)     the second
//   LDI 6,AR2 / CALL wait
//   DBU AR5,head
//   BR end                                         the process ends
// Found by these words (the addresses in them masked), so in every version. The object holds its texture at 13h and its
// model at 11h: at the head of the first pass the hook notes both; before each store, if either has changed the object
// belongs to another screen now and the hook sends the process to its end, as after the eighth pass.
// The object loop's screen test (2.4: 6880-689C). With x, y the object's position seen from the camera, r its radius and
// k the 1/z table's entry: culled when k*y + k*r + c_y < 0, k*y - k*r > c_y, k*x + k*r + c_x < 0 or k*x - k*r + c_x > right
// (c_x = 256 at 67D0, c_y = 200 at 67D1, right = 511 at 67CE). So an object reaching into the 4:3 picture by one column is
// drawn, one beside it is not - with widescreen the margins showed the sky where hills and ground should be. Found by
// the words ADDF (c_x),R2 / BLTD / SUBF R4,R2 / SUBF R4,R2 / CMPF (right),R2. apply_wide_cull() moves both edges out each
// frame: c_x by the margin, right by twice it. (c_x is also the centre of the 2D markers at C372, which a race draws only
// over flagged cars.)
void MidZeus2::find_wide_cull()
{
	m_cull_centre = m_cull_right = 0;
	int hits = 0;
	for (uint32_t a = 0; a + 5 < 0x40000; a++)
	{
		const uint32_t *w = &m_ram0[a];
		if ((w[0] & 0xffff0000u) == 0x01a20000u && (w[1] & 0xffff0000u) == 0x6a270000u && w[2] == 0x17820004u &&
		    w[3] == 0x17820004u && (w[4] & 0xffff0000u) == 0x04220000u)
		{
			m_cull_centre = w[0] & 0xffff;
			m_cull_right = w[4] & 0xffff;
			hits++;
		}
	}
	if (hits != 1) m_cull_centre = m_cull_right = 0;
	m_cull_centre_word = m_cull_right_word = 0;
}

namespace {
// a positive value in the TMS320C3x's 32-bit float format (exponent, sign, 23-bit fraction)
uint32_t c3x_word(float v)
{
	int e = 0;
	const float m = std::frexp(v, &e);   // v = m * 2^e, m in [0.5, 1)
	return (uint32_t(uint8_t(e - 1)) << 24) | (uint32_t((m * 2.0f - 1.0f) * 8388608.0f) & 0x7fffffu);
}
}

void MidZeus2::apply_wide_cull()
{
	if (!m_cull_centre) return;
	uint32_t &c = m_ram0[m_cull_centre], &r = m_ram0[m_cull_right];
	// (the game's own words: the first seen, and again whenever the game writes others)
	const uint32_t wc = m_wide_cull ? c3x_word(256.0f + float(m_wide_cull)) : 0, wr = m_wide_cull ? c3x_word(511.0f + 2.0f * float(m_wide_cull)) : 0;
	if (c != wc) m_cull_centre_word = c;
	if (r != wr) m_cull_right_word = r;
	if (!m_cull_centre_word || !m_cull_right_word) return;
	const bool on = m_wide_cull > 0 && m_cull_centre_word == c3x_word(256.0f) && m_cull_right_word == c3x_word(511.0f);
	c = on ? wc : m_cull_centre_word;
	r = on ? wr : m_cull_right_word;
}

// The draw distance (draw_distance). What the game draws ahead is limited in three places (2.4):
//  * the sections of the track: the loader at B714 keeps loaded the sections from the player's (10C0) back to 0592 behind
//    and loads one a picture while the next to load (0598) is no more than 0591 + 12 ahead of the player's; 0591 is set by
//    each track's script (20 to 42; B0AB..B0DF, B6FD). It is scaled here, each picture, from the value the game last wrote.
//  * a loaded section's objects wait in a list (BBBB) until they come nearer than the depth at 0589 (90,000, set by each
//    track's start, B710); only then are they brought in and drawn (B771..B777). This is where scenery appeared at once.
//    Scaled the same way.
//  * the object test (6887): an object whose depth + radius is beyond the word at 67DA (204,800) is not drawn. Scaled the
//    same way.
//  * the object test's 1/z table: 5000 entries of 512/z for z in steps of 16 (to 80,000), the index clamped (6885); the
//    screen test of an object farther away took the entry at 80,000, too large, and an object off the middle was dropped
//    although it lay in the picture (in the original too, between 80,000 and the far limit). Above 100 % a hook after the
//    table's load (688C) puts the true value in R0 for an index past the table's end: the last entry times 4999 / index.
//  * the object pool: 1200 objects of 31 words (BBC7: the free list built, its count at 10A9). Twice the sections need about
//    as many objects as the pool has; the pool is made larger by objects in the upper half of the second RAM bank
//    (0x424000.., which the game never uses), chained to the end of the free list when the game builds it (a hook at its
//    end, BBD3), and the count raised by as many. Should the pool still run low, the loading waits (0591 is held where the
//    loaded sections end) until the sections behind are given back.
// Each place is found by its words (addresses masked). The hooks are set at any distance (a module made from one run must
// have its blocks end there); at 100 % they and the words are left alone.
static float c3x_float(uint32_t w);
namespace { constexpr uint32_t kDdPoolBase = 0x424000, kDdPoolMax = 3600, kDdReserve = 200; }

void MidZeus2::find_draw_distance()
{
	m_dd_ahead = m_dd_player = m_dd_next = m_dd_far = m_dd_near = m_dd_free = m_dd_clamp = m_dd_objsize = m_dd_list = 0;
	m_dd_kz_at = m_dd_pool_at = m_df_at = m_fx_at = m_fx_setup_at = ~0u;
	m_fx_env_at.clear();
	m_fx_ready = false;
	for (int h = kFxHook; h < kFxHook + 2 + kFxStores; h++) m_cpu->hook_pc[h] = ~0u;
	for (uint32_t &l : m_df_lists) l = 0;
	m_df.clear();
	m_dd_ahead_written = m_dd_far_written = m_dd_near_written = ~0u;
	m_dd_ahead_game = m_dd_far_game = m_dd_near_game = 0;
	dd_state = {};
	m_cpu->hook_pc[4] = m_cpu->hook_pc[5] = m_cpu->hook_pc[6] = ~0u;
	auto match = [&](uint32_t a, const uint32_t (*w)[2], int n) {
		for (int i = 0; i < n; i++) if ((m_ram0[a + i] & w[i][1]) != w[i][0]) return false;
		return true; };
	static const uint32_t kLoader[14][2] = {
		{0x086A0001, 0xffffffff}, {0x62000000, 0xff000000}, {0x08200000, 0xffff0000}, {0x53200000, 0xffff0000},
		{0x52E00000, 0xffffffff}, {0x08010000, 0xffffffff}, {0x18200000, 0xffff0000}, {0x53E00000, 0xffffffff},
		{0x15200000, 0xffff0000}, {0x18200000, 0xffff0000}, {0x53E00000, 0xffffffff}, {0x15200000, 0xffff0000},
		{0x02210000, 0xffff0000}, {0x15210000, 0xffff0000}};
	static const uint32_t kNear[6][2] = {{0x15400014, 0xffffffff}, {0x04A00000, 0xffff0000}, {0x6A0A0000, 0xffff0000}, {0x08400014, 0xffffffff},
		{0x04A00000, 0xffff0000}, {0x6A090000, 0xffff0000}};
	// the section loader's start (2.4: B7E8): LDI ($0597),AR6 / LDI *+AR6(3),R6 / LDI *AR6++(1),AR5
	static const uint32_t kList[3][2] = {{0x082E0000, 0xffff0000}, {0x08460603, 0xffffffff}, {0x084D2601, 0xffffffff}};
	static const uint32_t kNext[4][2] = {{0x08200000, 0xffff0000}, {0x0260000C, 0xffffffff}, {0x04A00000, 0xffff0000}, {0x6A070000, 0xffff0000}};
	static const uint32_t kTest[9][2] = {
		{0x09E3FFFC, 0xffffffff}, {0x04E30000, 0xffff0000}, {0x54E30000, 0xffff0000}, {0x04A20000, 0xffff0000},
		{0x6A290000, 0xffff0000}, {0x08110003, 0xffffffff}, {0x05C40715, 0xffffffff}, {0x07404300, 0xffffffff}, {0x0A040000, 0xffffffff}};
	static const uint32_t kPool[14][2] = {
		{0x08600000, 0xffff0000}, {0x15200000, 0xffff0000}, {0x08280000, 0xffff0000}, {0x08290000, 0xffff0000},
		{0x087B0000, 0xffff0000}, {0x1549C000, 0xffffffff}, {0x08080009, 0xffffffff}, {0x02690000, 0xffff0000},
		{0x64000000, 0xffff0000}, {0x1549C000, 0xffffffff}, {0x08080009, 0xffffffff}, {0x02690000, 0xffff0000},
		{0x08600000, 0xffffffff}, {0x1540C000, 0xffffffff}};
	int nl = 0, nn = 0, nt = 0, np = 0, nr = 0, ns = 0;
	uint32_t at_l = 0, at_t = 0, at_p = 0;
	for (uint32_t a = 0; a + 14 <= 0x20000; a++)
	{
		if (match(a, kLoader, 14)) { nl++; at_l = a; }
		if (match(a, kList, 3)) { ns++; m_dd_list = m_ram0[a] & 0xffff; }
		if (match(a, kTest, 9) && (m_ram0[a + 1] & 0xffff) == (m_ram0[a + 2] & 0xffff)) { nt++; at_t = a; }
		if (match(a, kNear, 6) && (m_ram0[a + 1] & 0xffff) == (m_ram0[a + 4] & 0xffff) && m_ram0[a + 0x16] == 0x08080009u)
		{ nr++; m_dd_near = m_ram0[a + 1] & 0xffff; m_df_at = a + 0x16; }
		if (match(a, kPool, 14) && (m_ram0[a + 7] & 0xffff) == (m_ram0[a + 11] & 0xffff) && (m_ram0[a + 4] & 0xffff) + 1 == (m_ram0[a] & 0xffff)) { np++; at_p = a; }
	}
	if (nl != 1 || nt != 1 || np != 1 || nr != 1 || ns != 1) { m_dd_near = 0; m_df_at = ~0u; return; }
	const uint32_t limit = m_ram0[at_l + 13] & 0xffff;
	for (uint32_t a = 0; a + 4 <= 0x20000; a++)
		if (match(a, kNext, 4) && (m_ram0[a] & 0xffff) == limit) { nn++; m_dd_next = m_ram0[a + 2] & 0xffff; }
	if (nn != 1) { m_dd_next = 0; return; }
	m_dd_player = m_ram0[at_l + 3] & 0xffff;
	m_dd_ahead = m_ram0[at_l + 12] & 0xffff;
	m_dd_far = m_ram0[at_t + 3] & 0xffff;
	m_dd_clamp = m_ram0[at_t + 1] & 0xffff;
	m_dd_kz_at = at_t + 8;
	m_dd_free = m_ram0[at_p + 1] & 0xffff;
	m_dd_objsize = m_ram0[at_p + 7] & 0xffff;
	m_dd_pool_at = at_p + 12;
	// the lists the object loop is called for (LDI (x),AR7 / CALL loop: x holds the list's head), the loop being the
	// routine the object test is in
	int lists = 0;
	for (uint32_t a = 1; a < 0x20000 && lists < 4; a++)
		if ((m_ram0[a] & 0xffff0000u) == 0x62000000u && (m_ram0[a - 1] & 0xffff0000u) == 0x082F0000u &&
		    (m_ram0[a] & 0xffff) < at_t && (m_ram0[a] & 0xffff) + 0x80 > at_t)
			m_df_lists[lists++] = m_ram0[a - 1] & 0xffff;
	if (lists != 4) for (uint32_t &l : m_df_lists) l = 0;
	m_cpu->hook_pc[4] = m_dd_kz_at;
	m_cpu->hook_pc[5] = m_dd_pool_at;
	m_cpu->hook_pc[6] = m_df_at;

	// The track effect's maker (2.4 DE91: LDI (count),R0 / CMPI 50,R0 / RETSGE / PUSH AR0 AR1 AR2 R7 / LDI (free),AR2 /
	// LDI (used),R2 / CALL take), the table's setup (2.4 DE55: ... LDI (base),AR2 / LDI (free),R2 / LDI (used),R3 /
	// LDI n,RC / LDI size,RS / CALL make, the routine beginning after a RETSU) and the environments it is set up for
	// (the routines calling the setup: LDI value,R0 / STI R0,(environment) a few words before the call, the same word
	// for all of them)
	static const uint32_t kFx[10][2] = {
		{0x08200000, 0xffff0000}, {0x04E00032, 0xffffffff}, {0x788A0000, 0xffffffff}, {0x0F280000, 0xffffffff},
		{0x0F290000, 0xffffffff}, {0x0F2A0000, 0xffffffff}, {0x0F270000, 0xffffffff}, {0x082A0000, 0xffff0000},
		{0x08220000, 0xffff0000}, {0x62000000, 0xff000000}};
	int nf = 0;
	uint32_t at_f = 0;
	for (uint32_t a = 0; a + 10 <= 0x20000; a++)
		if (match(a, kFx, 10)) { nf++; at_f = a; }
	if (nf != 1) return;
	const uint32_t fx_free = m_ram0[at_f + 7] & 0xffff, fx_used = m_ram0[at_f + 8] & 0xffff;
	int ni = 0;
	uint32_t setup = 0;
	for (uint32_t a = 0; a + 6 <= 0x20000; a++)
		if ((m_ram0[a] & 0xffff0000u) == 0x082A0000u && m_ram0[a + 1] == (0x08220000u | fx_free) && m_ram0[a + 2] == (0x08230000u | fx_used) &&
		    (m_ram0[a + 3] & 0xffff0000u) == 0x087B0000u && (m_ram0[a + 4] & 0xffff0000u) == 0x08790000u && (m_ram0[a + 5] >> 24) == 0x62)
		{
			ni++;
			setup = a;
			while (setup > 0 && m_ram0[setup - 1] != 0x78800000u && a - setup < 16) setup--;
		}
	if (ni != 1 || m_ram0[setup - 1] != 0x78800000u) return;
	// each caller's stores (word -> value); the environment word is the one every caller stores
	std::vector<std::vector<std::pair<uint32_t, uint32_t>>> stores;
	for (uint32_t c = 16; c < 0x20000; c++)
	{
		if (m_ram0[c] != (0x62000000u | setup)) continue;
		stores.emplace_back();
		for (uint32_t k = c - 16; k + 1 < c; k++)
			if ((m_ram0[k] & 0xffff0000u) == 0x08600000u && (m_ram0[k + 1] & 0xffff0000u) == 0x15200000u)
				stores.back().emplace_back(m_ram0[k + 1] & 0xffff, m_ram0[k] & 0xffff);
	}
	if (stores.empty()) return;
	uint32_t env = 0;
	int common = 0;
	for (const auto &s0 : stores[0])
	{
		bool all = true;
		for (const auto &s : stores) all &= std::any_of(s.begin(), s.end(), [&](const auto &p) { return p.first == s0.first; });
		if (all && s0.first != env) { env = s0.first; common++; }
	}
	if (common != 1) return;
	// every store into it (STI Rn,(environment))
	std::vector<uint32_t> at_env;
	for (uint32_t a = 0; a < 0x20000; a++)
		if ((m_ram0[a] & 0xffe0ffffu) == (0x15200000u | env)) at_env.push_back(a);
	if (at_env.empty() || at_env.size() > size_t(kFxStores)) return;
	m_fx_at = at_f + 1;
	m_fx_setup_at = setup;
	m_fx_env_at = at_env;
	m_cpu->hook_pc[kFxHook] = m_fx_at;
	m_cpu->hook_pc[kFxHook + 1] = m_fx_setup_at;
	for (size_t i = 0; i < at_env.size(); i++) m_cpu->hook_pc[kFxHook + 2 + int(i)] = at_env[i];
}

// The Zeus's ring (m_ring_at): the object loop's head, LDI (w),AR5 / LDI 2000h,BK / LDI (x),AR3 / LDI (y),AR0 /
// LDI *+AR7(F),R6 (the hook at the last), and the interrupt sending from it, LDI (w),R0 / SUBI (r),R0 / BEQD.
void MidZeus2::find_ring()
{
	m_ring_at = ~0u; m_ring_w = m_ring_r = 0;
	m_cpu->hook_pc[kRingHook] = ~0u;
	int n = 0, m = 0;
	uint32_t at = 0, w = 0, r = 0;
	for (uint32_t a = 0; a + 5 <= 0x20000; a++)
	{
		const uint32_t *x = &m_ram0[a];
		if ((x[0] & 0xffff0000u) == 0x082D0000u && x[1] == 0x08732000u && (x[2] & 0xffff0000u) == 0x082B0000u &&
		    (x[3] & 0xffff0000u) == 0x08280000u && x[4] == 0x0846070Fu)
		{ n++; at = a + 4; w = x[0] & 0xffff; }
	}
	if (n != 1) return;
	for (uint32_t a = 0; a + 3 <= 0x20000; a++)
		if (m_ram0[a] == (0x08200000u | w) && (m_ram0[a + 1] & 0xffff0000u) == 0x18200000u && (m_ram0[a + 2] & 0xffff0000u) == 0x6A250000u)
		{ m++; r = m_ram0[a + 1] & 0xffff; }
	if (m != 1) return;
	m_ring_at = at; m_ring_w = w; m_ring_r = r;
	m_cpu->hook_pc[kRingHook] = at;
}

bool MidZeus2::ring_hook()
{
	if (draw_distance <= 100 && !no_lod && m_wide_cull <= 0) return false;
	constexpr uint32_t size = 0x2000;
	// (the ring lies on a boundary of 4000h words, as the processor's circular addressing has it; AR5 is the loop's
	// next free word, all written before it)
	const uint32_t w = m_cpu->reg(13), base = w & ~(2 * size - 1);
	uint32_t r = m_ram0[m_ring_r];
	// (both inside the ring, or this is not the ring's writing - the loop is not only run for it)
	if (w - base >= size || r - base >= size || ((w - r) & (size - 1)) <= size / 2) return false;
	m_ram0[m_ring_w] = w;
	for (; r != w; r = base + ((r - base + 1) & (size - 1)))
		m_zeus->zeus2_w(8, peek(r));
	m_ram0[m_ring_r] = r;
	dd_state.ring_sent++;
	return false;
}

bool MidZeus2::fx_hook()
{
	const uint32_t pc = m_cpu->pc();
	if (pc == m_fx_setup_at) { m_fx_ready = true; return false; }
	if (pc != m_fx_at) { m_fx_ready = false; return false; }   // (a store into the environment word)
	// R0 holds the number of effects made: 50 (full) when the track has no table
	if (draw_distance <= 100) return false;
	if (!m_fx_ready) { m_cpu->set_reg(0, 0x32); dd_state.fx_skipped++; }
	return false;
}

void MidZeus2::apply_draw_distance()
{
	if (!m_dd_ahead) return;
	const int pct = std::clamp(draw_distance, 10, 1000);
	uint32_t &ahead = m_ram0[m_dd_ahead], &far = m_ram0[m_dd_far], &near = m_ram0[m_dd_near];
	if (ahead != m_dd_ahead_written) m_dd_ahead_game = ahead;
	if (far != m_dd_far_written) m_dd_far_game = far;
	if (near != m_dd_near_written) m_dd_near_game = near;
	dd_state.game_ahead = int(m_dd_ahead_game);
	dd_state.free = int(m_ram0[m_dd_free]);
	if (m_ram0[0x78] == 1) dd_state.free_min = std::min(dd_state.free_min, dd_state.free);   // (in a race)
	if (pct == 100) { dd_state.ahead = int(ahead); apply_distance_fade(); return; }
	// sections ahead: scaled, at least one; while the pool is low, no farther than what is loaded (the loader then waits).
	// And never to the end of the track's list of sections (four words each, the end a word FFFFFFFFh, then the next
	// track's list): the loader does not look for it - with the game's own number it never gets there, with more it would
	// load the words beyond as sections (objects without end, the pool used up, the program lost). The list's last entry
	// (the piece behind the race's end) is not loaded either: once it is, the place in the list is the end, and the
	// loader's run when the race ends (Cruis'n Exotica 2.4, India, 600 %) took the end for a piece.
	int32_t want = std::max<int32_t>(1, int32_t((int64_t(int32_t(m_dd_ahead_game)) * pct + 50) / 100));
	const int32_t loaded = int32_t(m_ram0[m_dd_next]) - 13 - int32_t(m_ram0[m_dd_player]);
	if (pct > 100 && (peek(m_ram0[m_dd_list]) == 0xffffffffu || peek(m_ram0[m_dd_list] + 4) == 0xffffffffu) && want > loaded - 4)
	{
		// (a few short: the player moves on within the picture, after this, and the loader looks again)
		want = std::max(int32_t(m_dd_ahead_game), loaded - 4);
		dd_state.at_end++;
	}
	if (pct > 100 && dd_state.free < int(kDdReserve))
	{
		const int32_t held = std::max(int32_t(m_dd_ahead_game), std::min(want, loaded));
		if (held < want && m_ram0[0x78] == 1) dd_state.held++;
		want = held;
	}
	ahead = m_dd_ahead_written = uint32_t(want);
	far = m_dd_far_written = uint32_t(std::min<int64_t>(int64_t(int32_t(m_dd_far_game)) * pct / 100, 0x7fffffff));
	near = m_dd_near_written = uint32_t(std::min<int64_t>(int64_t(int32_t(m_dd_near_game)) * pct / 100, 0x7fffffff));
	dd_state.ahead = want;
	apply_distance_fade();
}

uint32_t MidZeus2::ram_word(uint32_t a) const
{
	a &= 0xffffff;
	return a < 0x40000 ? m_ram0[a] : a >= 0x400000 && a < 0x440000 ? m_ram1[a - 0x400000] : 0;
}

void MidZeus2::ram_store(uint32_t a, uint32_t v)
{
	a &= 0xffffff;
	if (a < 0x40000) m_ram0[a] = v;
	else if (a >= 0x400000 && a < 0x440000) m_ram1[a - 0x400000] = v;
}

// The fade at the draw distance (distance_fade). The game brings an object in (B771..B786: from the list of those waiting,
// into one it draws) when it comes nearer than the depth limit, and draws it whole at once; a hook where that ends (B787,
// AR0 the object) takes one that is not see-through already. It is drawn see-through the game's own way (its word Fh flag
// 100h, the source / destination weights in the upper half of word 10h), from 8 a picture 8 more up to F7h - the game's
// own fade of new sections (B899, B735), half a second. Then the object is given back its flag and its word as they were.
// (Not one brought in nearer than half the limit: at a race's start everything near is brought in at once.)
// Each picture the four lists the game draws are walked; an object no longer in them (or whose place another model took)
// is forgotten.
bool MidZeus2::df_hook()
{
	if (!distance_fade || !m_df_lists[0]) return false;
	const uint32_t o = m_cpu->reg(8);   // (AR0)
	const uint32_t f = ram_word(o + 0xF);
	if (!f || (f & 0x4100) || m_df.count(o)) return false;
	if (int64_t(int32_t(ram_word(o + 0x14))) * 2 < int64_t(int32_t(m_ram0[m_dd_near]))) return false;   // (brought in near: at a race's start)
	m_df[o] = {ram_word(o + 0x11), ram_word(o + 0x10) >> 16, 8};
	dd_state.faded++;
	const uint32_t w10 = ram_word(o + 0x10);
	ram_store(o + 0xF, f | 0x100u);
	ram_store(o + 0x10, ((((0x100u - 8u) >> 1) << 8 | 8u) << 16) | (w10 & 0xffff));
	return false;
}

void MidZeus2::apply_distance_fade()
{
	if (!distance_fade || !m_df_lists[0]) { m_df.clear(); return; }
	if (m_df.empty()) return;
	m_df_now.clear();
	for (uint32_t head : m_df_lists)
		for (uint32_t o = ram_word(ram_word(head)), n = 0; o && n < 8192; n++, o = ram_word(o)) m_df_now.insert(o);
	for (auto it = m_df.begin(); it != m_df.end();)
	{
		const uint32_t o = it->first;
		if (!m_df_now.count(o) || ram_word(o + 0x11) != it->second.model) { it = m_df.erase(it); continue; }
		const uint32_t w10 = ram_word(o + 0x10), f = ram_word(o + 0xF);
		const uint32_t a = it->second.alpha = it->second.alpha + 8;
		if (a >= 0xF7)
		{
			ram_store(o + 0xF, f & ~0x100u);
			ram_store(o + 0x10, (it->second.upper << 16) | (w10 & 0xffff));
			it = m_df.erase(it);
			continue;
		}
		ram_store(o + 0xF, f | 0x100u);
		ram_store(o + 0x10, ((((0x100u - a) >> 1) << 8 | a) << 16) | (w10 & 0xffff));
		++it;
	}
}

bool MidZeus2::dd_kz_hook()
{
	// R0 holds the 1/z table's entry at the clamped index: past the table's end, the true value
	if (draw_distance <= 100) return false;
	const int32_t z = int32_t(peek(m_cpu->reg(15) + 0x14));   // (AR7: the object; its word 14h the depth)
	const uint32_t i = uint32_t(std::max(z, 0)) >> 4;
	if (i <= m_dd_clamp) return false;
	dd_state.past_table++;
	if (z > int32_t(m_dd_far_game)) dd_state.past_far++;
	dd_state.depth_max = std::max(dd_state.depth_max, z);
	const uint32_t table = m_cpu->reg(11);                    // (AR3)
	m_cpu->set_reg_float(0, double(c3x_float(peek(table + m_dd_clamp))) * double(m_dd_clamp) / double(i));
	return false;
}

bool MidZeus2::dd_pool_hook()
{
	// the free list is built (AR0 its last object, which the next instruction ends the list at): the extra objects after it.
	// The game links one object more than it counts (1201, the count 1200): the last one is the first words of what
	// follows the pool, which the game writes at the race's start. The extra objects follow the one before it, which
	// leaves that one out of the list; behind it they would be cut off at the race's start and the list run dry.
	const int extra = draw_distance <= 100 ? 0 : int(std::min<int64_t>(kDdPoolMax, int64_t(draw_distance - 100) * 12));
	dd_state.pool_extra = extra;
	if (extra <= 0 || !m_dd_objsize) return false;
	const uint32_t last = m_cpu->reg(8) - m_dd_objsize;
	for (int i = 0; i < extra; i++)
	{
		const uint32_t o = kDdPoolBase + uint32_t(i) * m_dd_objsize;
		for (uint32_t w = 0; w < m_dd_objsize; w++) m_ram1[o - 0x400000 + w] = 0;
		m_ram1[o - 0x400000] = i + 1 < extra ? o + m_dd_objsize : 0;
	}
	m_ram0[last & 0x3ffff] = kDdPoolBase;
	m_ram0[(last + m_dd_objsize) & 0x3ffff] = 0;   // (what the game's next instruction writes there)
	m_cpu->set_reg(8, kDdPoolBase + uint32_t(extra - 1) * m_dd_objsize);
	m_ram0[m_dd_free] += uint32_t(extra);
	return false;
}

void MidZeus2::find_menu_blink()
{
	m_blink_head = m_blink_second = m_blink_end = ~0u;
	m_cpu->hook_pc[0] = m_cpu->hook_pc[1] = ~0u;
	if (!fix_menu_blink) return;
	static const uint32_t kWords[14][2] = {
		{0x082C0000, 0xffff0000}, {0x086D0007, 0xffffffff}, {0x08600000, 0xffff0000}, {0x62000000, 0xff000000},
		{0x15400412, 0xffffffff}, {0x086A0006, 0xffffffff}, {0x62000000, 0xff000000}, {0x08600000, 0xffff0000},
		{0x62000000, 0xff000000}, {0x15400412, 0xffffffff}, {0x086A0006, 0xffffffff}, {0x62000000, 0xff000000},
		{0x6F40FFF5, 0xffffffff}, {0x60000000, 0xff000000}};
	int found = 0;
	uint32_t at = 0;
	for (uint32_t a = 0; a + 14 <= m_ram0.size(); a++)
	{
		bool ok = true;
		for (int i = 0; i < 14 && ok; i++) ok = (m_ram0[a + i] & kWords[i][1]) == kWords[i][0];
		// (the same routines called for both palettes and both waits)
		if (ok && m_ram0[a + 3] == m_ram0[a + 8] && m_ram0[a + 6] == m_ram0[a + 11]) { found++; at = a; }
	}
	if (found != 1) return;
	m_blink_head = at + 2;
	m_blink_second = at + 7;
	m_blink_end = at + 13;
	m_cpu->hook_pc[0] = m_blink_head;
	m_cpu->hook_pc[1] = m_blink_second;
}

bool MidZeus2::menu_blink_hook()
{
	const uint32_t obj = m_cpu->reg(12);   // AR4 (AR0 is register 8)
	if (m_cpu->pc() == m_blink_head && m_cpu->reg(13) == 7)   // AR5: the first pass
	{
		m_blink_obj = obj;
		m_blink_tex = peek(obj + 0x13);
		m_blink_model = peek(obj + 0x11);
		return false;
	}
	if (obj == m_blink_obj && peek(obj + 0x13) == m_blink_tex && peek(obj + 0x11) == m_blink_model) return false;
	m_cpu->set_pc(m_blink_end);
	return true;
}

// Places in a linked race. Every 10 pictures the game counts the cars ahead of its own (2.4: BB1D, its place among all
// ten, at 1077) and from the linked players' places their order (BB7E, "x/4", at 5B6). A car is ahead by its track
// segment's number (+80 for a car another cabinet drives, else that of its segment +61, +18) and in the same segment by
// its distance to the point two segments on (+1 and +3, the segment's +1B). Each cabinet sees the others' cars where
// they were a moment ago and its own where it is: two players close together both counted themselves ahead, and two
// cabinets showed 1/4 at once (the more so the slower the connection). Here the master orders all cars by what it sees
// and sends every player's two places (transport kind 4); each game takes its own in place of what it counted, so no
// two show the same. All cabinets take a new order at the same moment (link_places_tick), or two would show the same
// place while it travels: the master measures the way to each slave (kind 5 answers), and each slave converts the
// master's moment into its own clock by the smallest shift seen (host clocks: the pictures' numbers drift apart by a
// percent). The order is one sort: a car's state (+17, +1F: above zero always ahead, below always behind), its
// segment, its distance to the point two on from that segment (one point for all cars in a segment, so the order is
// whole: taken from the chain of segments ahead of the master's car, or two on from the master's own segment).
// Without a link, or before the master's places have come, the game's own count stands.
static float c3x_float(uint32_t w)
{
	const int e = int8_t(w >> 24);
	if (e == -128) return 0.0f;
	const double f = double(w & 0x7fffff) / 8388608.0;
	return float(std::ldexp((w >> 23) & 1 ? (-2.0 + f) : (1.0 + f), e));
}

void MidZeus2::find_link_places()
{
	m_lp_overall_at = m_lp_linked_at = ~0u;
	m_cpu->hook_pc[2] = m_cpu->hook_pc[3] = ~0u;
	static const uint32_t kOverall[12][2] = {
		{0x08670001, 0xffffffff}, {0x1A860006, 0xffffffff}, {0x6A200030, 0xffffffff}, {0x084E0461, 0xffffffff},
		{0x08410618, 0xffffffff}, {0x08280000, 0xffff0000},   // the car list (10A7)
		{0x0848001B, 0xffffffff}, {0x04E80000, 0xffffffff}, {0x6A06FFCE, 0xffffffff},   // (at +35h: the loop's end)
		{0x15270000, 0xffff0000}, {0x15260000, 0xffff0000}, {0x78800000, 0xffffffff}};
	static const uint32_t kLinked[7][2] = {
		{0x02630001, 0xffffffff}, {0x0269000E, 0xffffffff}, {0x04E30003, 0xffffffff}, {0x6A08FFE8, 0xffffffff},
		{0x15240000, 0xffff0000}, {0x15250000, 0xffff0000}, {0x78800000, 0xffffffff}};
	int n1 = 0, n2 = 0;
	uint32_t at1 = 0, at2 = 0;
	for (uint32_t a = 0; a + 0x3B <= 0x20000 && a + 0x3B <= m_ram0.size(); a++)
	{
		bool ok = true;
		for (int i = 0; i < 12 && ok; i++) ok = (m_ram0[a + (i < 6 ? i : 0x35 + i - 6)] & kOverall[i][1]) == kOverall[i][0];
		if (ok) { n1++; at1 = a; }
		ok = true;
		for (int i = 0; i < 7 && ok; i++) ok = (m_ram0[a + i] & kLinked[i][1]) == kLinked[i][0];
		if (ok) { n2++; at2 = a; }
	}
	if (n1 != 1 || n2 != 1) return;
	m_lp_list = m_ram0[at1 + 5] & 0xffff;
	m_lp_overall_word = m_ram0[at1 + 0x38] & 0xffff;   // (1077)
	m_lp_linked_word = m_ram0[at2 + 4] & 0xffff;       // (5B6)
	m_lp_overall_at = at1 + 0x38;
	m_lp_linked_at = at2 + 4;
	m_cpu->hook_pc[2] = m_lp_overall_at;
	m_cpu->hook_pc[3] = m_lp_linked_at;
}

static uint32_t lp_ms()   // (the host's clock, ms; differences taken as int32_t)
{
	return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void MidZeus2::link_places_rank(uint32_t own)
{
	struct Car { uint32_t at; int state, seg, cab; uint32_t segp; float x, z; double d; };
	std::vector<Car> cars;
	auto add = [&](uint32_t c) {
		Car k{c, 0, 0, 0, 0, c3x_float(peek(c + 1)), c3x_float(peek(c + 3)), 0};
		const uint32_t f81 = peek(c + 0x81);
		if (c == own) { k.segp = peek(c + 0x61); k.seg = int32_t(peek(k.segp + 0x18)); k.cab = 1; }
		else if (f81)
		{
			k.seg = int32_t(peek(c + 0x80));
			if ((f81 & 0xf) == 0 && (f81 >> 4) >= 2 && (f81 >> 4) <= 4) k.cab = int(f81 >> 4);   // (a linked player's car: its cabinet)
		}
		else
		{
			const int32_t st = int32_t(peek(peek(c + 0x17) + 0x1f));
			k.state = st > 0 ? 1 : st < 0 ? -1 : 0;
			k.segp = peek(c + 0x61);
			k.seg = int32_t(peek(k.segp + 0x18));
		}
		cars.push_back(k);
	};
	add(own);
	uint32_t c = peek(m_lp_list);
	for (int i = 0; i < 64 && c && (c = peek(c + 0x1b)) != 0; i++)
		if (c != own && peek(c + 0xe) == 0x206) add(c);
	// the segments ahead of the master's car, by number
	std::vector<std::pair<int, uint32_t>> segs;
	for (uint32_t p = cars[0].segp; p && segs.size() < 256; p = peek(p + 0x1b)) segs.emplace_back(int32_t(peek(p + 0x18)), p);
	auto two_on = [&](uint32_t p) { return p ? peek(peek(p + 0x1b) + 0x1b) : 0; };
	const uint32_t fallback = two_on(cars[0].segp);
	for (Car &k : cars)
	{
		uint32_t p = 0;
		for (const auto &[n, sp] : segs) if (n == k.seg) { p = sp; break; }
		if (!p) for (const Car &o : cars) if (o.segp && o.seg == k.seg) { p = o.segp; break; }
		uint32_t pt = two_on(p);
		if (!pt) pt = fallback;
		const double dx = k.x - c3x_float(peek(pt + 1)), dz = k.z - c3x_float(peek(pt + 3));
		k.d = dx * dx + dz * dz;
	}
	std::sort(cars.begin(), cars.end(), [](const Car &a, const Car &b) {
		if (a.state != b.state) return a.state > b.state;
		if (a.seg != b.seg) return a.seg > b.seg;
		if (a.d != b.d) return a.d < b.d;
		return a.at < b.at; });
	LpWait w{0, {}, {}};
	int players = 0;
	for (size_t i = 0; i < cars.size(); i++)
		if (cars[i].cab)
		{
			w.overall[cars[i].cab - 1] = uint8_t(i + 1);
			w.linked[cars[i].cab - 1] = uint8_t(++players);
		}
	// all take them at once: the master after the longest way to a slave (half its time there and back) and 100 ms more
	// (a packet held up a little); each slave as long after the master's moment as that is, by its own clock
	uint32_t q[14];
	int longest = 0;
	for (int c = 2; c <= 4; c++)
	{
		const int64_t rtt = m_lp_rtt[c].get();
		q[2 + c - 1] = rtt == INT64_MAX ? 0 : uint32_t((rtt + 1) / 2);
		if ((m_fw_members & (1u << (c - 1))) && rtt != INT64_MAX) longest = std::max(longest, int((rtt + 1) / 2));
	}
	q[0] = lp_ms();
	q[1] = uint32_t(longest + 100);
	q[2] = 0;
	w.at = q[0] + q[1];
	for (int i = 0; i < 4; i++) { q[6 + i] = w.overall[i]; q[10 + i] = w.linked[i]; }
	m_lp_wait.push_back(w);
	fw_send_raw(4, q, 14);
	link_places_sent++;
}

void MidZeus2::LpMin::add(int64_t v, uint64_t now)
{
	if (now - start > 3000) { prev = cur; cur = INT64_MAX; start = now; }
	cur = std::min(cur, v);
}

void MidZeus2::link_places_tick()
{
	// the places whose picture has come: from now on the game's count is replaced by them, and they are in its RAM at once
	// (the game counts every 10 pictures, each cabinet at another moment)
	bool took = false;
	const uint32_t now = lp_ms();
	while (!m_lp_wait.empty() && int32_t(now - m_lp_wait.front().at) >= 0)
	{
		std::memcpy(m_lp_overall, m_lp_wait.front().overall, 4);
		std::memcpy(m_lp_linked, m_lp_wait.front().linked, 4);
		m_lp_wait.pop_front();
		took = true;
	}
	if (m_lp_wait.size() > 64) m_lp_wait.pop_front();
	const int cab = link_cabinet();
	if (!took || !cab) return;
	m_lp_have = true;
	m_lp_frame = m_frames;
	if (m_frames - m_lp_ran > 30) return;   // (only while the game counts: a race)
	if (m_lp_overall[cab - 1] && m_lp_overall_word < m_ram0.size()) m_ram0[m_lp_overall_word] = m_lp_overall[cab - 1];
	if (m_lp_linked[cab - 1] && m_lp_linked_word < m_ram0.size()) m_ram0[m_lp_linked_word] = m_lp_linked[cab - 1];
}

bool MidZeus2::link_places_hook()
{
	const int cab = link_cabinet();
	if (!cab || !link.active() || !m_fw_members) return false;
	const bool overall = m_cpu->pc() == m_lp_overall_at;
	m_lp_ran = m_frames;
	if (cab == 1 && overall) link_places_rank(m_cpu->reg(12));   // (AR4: the game's own car)
	if (!m_lp_have || m_frames - m_lp_frame > 60) return false;   // (none for two seconds: the game's own count)
	const uint8_t v = overall ? m_lp_overall[cab - 1] : m_lp_linked[cab - 1];
	if (!v) return false;
	m_cpu->set_reg(overall ? 7 : 4, v);   // (R7 is stored at 1077, R4 at 5B6)
	if (overall) link_places_used++;
	return false;
}

void MidZeus2::host_time(struct tm &t) const
{
	if (fixed_clock)
	{
		std::memset(&t, 0, sizeof(t));
		t.tm_year = 100; t.tm_mon = 0; t.tm_mday = 1; t.tm_wday = 6; t.tm_hour = 12;
		return;
	}
	const time_t now = std::time(nullptr);
#if defined(_WIN32)
	localtime_s(&t, &now);
#else
	localtime_r(&now, &t);
#endif
}

// ---- time ------------------------------------------------------------------------------------------------------------

void MidZeus2::vsync_changed(int state)
{
	// midzeus_state::vsync_changed: IRQ0 for two clocks
	if (state)
		m_exec->pulse_input_line(TMS320C3X_IRQ0, m_exec->clocks_to_attotime(2));
}

void MidZeus2::set_display(int scale, int margin)
{
	m_zeus->set_display(scale, margin);
	m_hd_stride = m_zeus->m_hd_w;
	m_hd_frame.assign(m_zeus->hd_on() ? size_t(m_hd_stride) * 1024 * m_zeus->m_hd_scale : 0, 0u);
}
const uint32_t *MidZeus2::display_rgb() const { return m_zeus->hd_on() ? m_hd_frame.data() : m_frame.data(); }
int MidZeus2::display_stride() const { return m_zeus->hd_on() ? m_hd_stride : FRAME_STRIDE; }
int MidZeus2::display_w() const { return m_zeus->hd_on() ? m_hd_stride : m_vis_w; }
int MidZeus2::display_h() const { return m_vis_h * m_zeus->m_hd_scale; }
void MidZeus2::set_hud_spread(float f) { m_zeus->m_hud_spread = f; }
void MidZeus2::set_gpu(zeus2_gpu_sink *g) { m_zeus->m_gpu = g; }

double MidZeus2::refresh_hz() const { return 1e18 / double(m_screen->frame_period()); }

bool MidZeus2::run_frame()
{
	// MAME's run loop: timeslices until the screen's VBLANK begins (the video manager's frame update)
	m_frame_done = false;
	if (m_zeus->split()) m_zeus->split_hud(peek(0x78) == 1); else
	m_zeus->m_hud_shown = peek(0x78) == 1;   // (RAM 0x78: a race is on, machine/zeus2_telemetry.cpp)
	apply_wide_cull();
	apply_draw_distance();
	m_fw_wall0 = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	m_fw_emu0 = emu_seconds();
	fw_poll();
	link_places_tick();
	for (int guard = 0; guard < 10000000 && !m_frame_done; guard++)
	{
		m_sched->timeslice();
		// (the sound board is told the time every quarter of a millisecond, so that it runs along)
		if (m_dcs_ring && m_sched->basetime() - m_dcs_told >= msched::attotime::from_usec(250)) dcs_post(0, 0);
	}
	if (m_zeus->split())
	{
		m_zeus->split_frame_end();
		m_dcs_ring->wait(m_dcs_mark);   // (a picture behind at most, too)
		m_dcs_mark = m_dcs_ring->mark();
	}
	fw_flush();   // (what the picture's frame sent)
	m_vis_w = std::min(m_screen->visible_area().width(), FRAME_STRIDE);
	m_vis_h = std::min(m_screen->visible_area().height(), 1024);
	m_frames++;
	return m_shown;
}

// ---- the bus ------------------------------------------------------------------------------------------------------------

uint32_t MidZeus2::adjustment(int n) const
{
	if (n < 0 || size_t(4 * n + 3) >= m_tk.size()) return 0;
	return uint32_t(m_tk[4 * n]) << 24 | uint32_t(m_tk[4 * n + 1]) << 16 | uint32_t(m_tk[4 * n + 2]) << 8 | m_tk[4 * n + 3];
}

void MidZeus2::set_adjustment(int n, uint32_t v)
{
	if (n < 0 || size_t(4 * n + 3) >= m_tk.size()) return;
	for (int i = 0; i < 4; i++) m_tk[4 * n + i] = uint8_t(v >> (24 - 8 * i));
}

uint32_t MidZeus2::peek(uint32_t a)
{
	const uint32_t *p = m_bus->rpage[(a & 0xffffff) >> tms320c3x_device::PAGE_SHIFT];
	return p ? p[a & (tms320c3x_device::PAGE_WORDS - 1)] : 0xdeadbeefu;
}

void MidZeus2::poke(uint32_t a, uint32_t v)
{
	if (m_bus->wpage[(a & 0xffffff) >> tms320c3x_device::PAGE_SHIFT]) m_cpu->poke_code(a & 0xffffff, v);
}

uint32_t MidZeus2::bus_read(offs_t a)
{
	a &= 0xffffff;
	if (a >= 0x808000 && a < 0x808080) return c32_control_r(a - 0x808000);
	if (a >= 0x880000 && a < 0x880080) return m_zeus->zeus2_r(a - 0x880000);
	if (a >= 0x8a0000 && a < 0x8a00d0) return fw_read(a - 0x8a0000);
	if (a >= 0x8d0000 && a < 0x8d000a) return disk_asic_jr_r(a - 0x8d0000);
	if (a >= 0x900000 && a < 0x940000) return m_nvram[a & 0x1ffff] | 0xffffff00u;   // zpram_r (mirror 0x020000)
	if (a >= 0x990000 && a < 0x990010) return ioasic_r(a - 0x990000);
	if (a >= 0x9b0004 && a < 0x9b0008) return ~0u;   // crusnexo_leds_r: reads are for synchronization
	if (a >= 0x9c0000 && a < 0x9c0010) return analog_r(a - 0x9c0000);
	if (a >= 0x9d0000 && a < 0x9d0010) return disk_asic_r(a - 0x9d0000);
	if (a >= 0x9f0000 && a < 0x9f8000) return tk_read(a - 0x9f0000) | 0xffffff00u;
	return 0xffffffffu;   // unmap_value_high
}

void MidZeus2::bus_write(offs_t a, uint32_t d)
{
	a &= 0xffffff;
	if (a >= 0x808000 && a < 0x808080) { c32_control_w(a - 0x808000, d); return; }
	if (a >= 0x880000 && a < 0x880080) { m_zeus->zeus2_w(a - 0x880000, d); return; }
	if (a >= 0x8a0000 && a < 0x8a00d0) { fw_write(a - 0x8a0000, d); return; }
	if (a == 0x8d0009 || a == 0x8d000a) { if (a == 0x8d000a) m_keypad_select = uint8_t(d); return; }   // (crusnexo: keypad_select_w over the ASIC's last word)
	if (a >= 0x8d0000 && a < 0x8d0009) { disk_asic_jr_w(a - 0x8d0000, d); return; }
	if (a >= 0x900000 && a < 0x940000) { if (m_disk_asic_jr[2]) m_nvram[a & 0x1ffff] = d; return; }   // zpram_w
	if (a >= 0x990000 && a < 0x990010) { ioasic_w(a - 0x990000, d); return; }
	if (a >= 0x9b0004 && a < 0x9b0008) { leds_w(a - 0x9b0004, d); return; }
	if (a >= 0x9c0000 && a < 0x9c0010) return;   // analog_w: 16 writes before a read
	if (a >= 0x9d0000 && a < 0x9d0010) { disk_asic_w(a - 0x9d0000, d); return; }
	if (a == 0x9e0000) return;   // watchdog
	if (a >= 0x9f0000 && a < 0x9f8000)
	{
		if (m_disk_asic_jr[2] && !m_cmos_protected) tk_write(a - 0x9f0000, uint8_t(d));
		m_cmos_protected = true;
		return;
	}
	if (a == 0x9f8000) { m_cmos_protected = false; return; }
}

// ---- TMS320C32 peripherals ------------------------------------------------------------------------------------------------

uint32_t MidZeus2::c32_control_r(uint32_t off)
{
	if (off == 0x24 || off == 0x34)
	{
		// the timers' counters: CLKSRC (bit 9 of the control word) picks CLKIN/4, otherwise MAME's 10 MHz
		const int which = (off >> 4) & 1;
		const uint32_t rate = (m_c32_control[off - 4] & 0x200) ? CPU_CLOCK / 4 : 10000000;
		return uint32_t(m_c32_timer[which]->elapsed().as_ticks(rate));
	}
	return m_c32_control[off];
}

void MidZeus2::c32_control_w(uint32_t off, uint32_t data)
{
	m_c32_control[off] = data;
	if (off == 0x20 || off == 0x30)
	{
		if (data & 0x40) m_c32_timer[(off >> 4) & 1]->adjust(msched::attotime::never);   // (restarts its elapsed time)
	}
}

// ---- disk ASICs ---------------------------------------------------------------------------------------------------------

uint32_t MidZeus2::disk_asic_jr_r(uint32_t off) { return m_disk_asic_jr[off]; }

void MidZeus2::disk_asic_jr_w(uint32_t off, uint32_t data)
{
	m_disk_asic_jr[off] = data;
	if (off == 5) { m_bank = int(data & 3); map_bank(); }   // the ROM bank
}

uint32_t MidZeus2::disk_asic_r(uint32_t off)
{
	uint32_t v = m_disk_asic[off];
	if (off == 0) v = (v & 0xffff00ffu) | 0x3300;   // system control: the version
	else if (off == 1) v = uint32_t(m_fw_int) << 9;
	return v;
}

void MidZeus2::disk_asic_w(uint32_t off, uint32_t data)
{
	m_disk_asic[off] = data;
	if (off == 1) { m_fw_int_enable = (data >> 9) & 1; fw_update_irq(); }
}

// ---- I/O ASIC ---------------------------------------------------------------------------------------------------------------

uint16_t MidZeus2::ioasic_fifo_status() const { return 0x08; }   // the FIFO is empty: Exotica does not use it

void MidZeus2::ioasic_update_irq()
{
	uint16_t bits = 0x2000;
	bits |= m_io_sound_irq & 0xff;
	bits |= m_io_reg[IOASIC_UARTIN] & 0x3f00;
	if (ioasic_fifo_status() & 8) bits |= 0x0008;
	if (bits) bits |= 0x0001;
	m_io_reg[IOASIC_INTSTAT] = bits;
	m_io_irq = (m_io_reg[IOASIC_INTCTL] & 1) && (m_io_reg[IOASIC_INTSTAT] & m_io_reg[IOASIC_INTCTL] & 0x3ffe);   // (connected nowhere on this board)
}

uint32_t MidZeus2::ioasic_r(uint32_t off)
{
	uint32_t result = m_io_reg[off];
	switch (off)
	{
	case IOASIC_PORT0: result = m_io_shuffle_active ? inputs.dips : 0x2001; break;
	case IOASIC_PORT1: result = inputs.system; break;
	case IOASIC_PORT2:
	{
		// the shifter's four switches active high, as MAME's crusnexo has them (hshift_helper_device::gears_r: the bit of the
		// gear engaged, neutral 0). Active low (an older MAME) the game sees all four gears at once with the polarity DIP
		// switch off, takes the shifter for wrongly wired and offers only AUTO on its transmission screen (14 Dec 2026).
		const int gear = std::clamp(inputs.gear, 0, 4);
		result = (inputs.in1 & 0xf0ffu) | (gear ? (0x100u << (gear - 1)) : 0u);
		break;
	}
	case IOASIC_PORT3:
	{
		// keypad_r: the selected row of four keys (active low), in bits 0-2
		uint32_t bits = inputs.keypad;
		uint8_t select = m_keypad_select;
		while (select & 1) { select >>= 1; bits >>= 4; }
		result = 0xfff8u | (bits & 7);
		break;
	}
	case IOASIC_UARTIN:
		m_io_reg[off] &= ~0x1000u;
		if ((result & 0xff) == 0x0d) m_io_reg[off] = 0x300a;
		ioasic_update_irq();
		break;
	case IOASIC_SOUNDSTAT:
		result = 0;
		if (m_dcs_ring) dcs_catch_up();
		m_reply_poll = *m_cpu->icount_ptr();
		if (m_dcs) result = m_dcs->ioasic_soundstat();
		else result = 0x48;
		break;
	case IOASIC_SOUNDIN:
		result = 0;
		if (m_dcs_ring) dcs_catch_up();
		if (m_dcs) result = m_dcs->data_r();   // (no auto-ack on DCS2)
		break;
	case IOASIC_INTSTAT: if (m_dcs_ring) { dcs_catch_up(); ioasic_update_irq(); result = m_io_reg[off]; } break;
	case IOASIC_PICIN: result = uint32_t(pic_read()) | (uint32_t(pic_status_r()) << 8); break;
	default: break;
	}
	return result;
}

void MidZeus2::ioasic_w(uint32_t off, uint32_t data)
{
	const uint32_t oldreg = m_io_reg[off];
	if (m_io_shuffle_active) m_io_reg[off] = data;
	const uint32_t newreg = m_io_reg[off];
	(void)oldreg;
	switch (off)
	{
	case IOASIC_PORT0:
		if (data == 0xe2)
		{
			m_io_shuffle_active = true;
			m_io_reg[IOASIC_INTCTL] = 0;
			m_io_reg[IOASIC_UARTCONTROL] = 0;
		}
		break;
	case IOASIC_UARTOUT:
		if (m_io_reg[IOASIC_UARTCONTROL] & 0x800) m_io_reg[IOASIC_UARTIN] = (newreg & 0xff) | 0x3000;
		else m_io_reg[IOASIC_UARTIN] |= 0x2000;
		ioasic_update_irq();
		break;
	case IOASIC_SOUNDCTL:
		if (m_dcs_ring) dcs_post(1, int(newreg & 1)); else if (m_dcs) m_dcs->reset_w(newreg & 1);
		ioasic_update_irq();   // (fifo_reset_w: the FIFO is empty either way)
		break;
	case IOASIC_SOUNDOUT: if (m_dcs_ring) dcs_post(2, int(newreg & 0xffff)); else if (m_dcs) m_dcs->data_w(uint16_t(newreg)); break;
	case IOASIC_SOUNDIN: if (m_dcs_ring) dcs_post(3, 0); else if (m_dcs) m_dcs->ack_w(); break;
	case IOASIC_PICOUT: pic_write(uint8_t(newreg)); break;
	case IOASIC_INTCTL: ioasic_update_irq(); break;
	default: break;
	}
}

// ---- the I/O ASIC's PIC (midway_serial_pic2_device) ---------------------------------------------------------------------

void MidZeus2::pic_generate_serial()
{
	// midway_serial_pic_device::generate_serial_data(upper = 472), the serial number's low digit 6 (MAME's default),
	// machine().rand() as 0 (the port's runs repeat)
	const int year = 1999, month = 12, day = 11;
	uint32_t serial_number = 123450 + PIC_UPPER * 1000000u + 6;
	uint8_t sd[9];
	for (int i = 0; i < 9; i++)
	{
		uint32_t div = 1;
		for (int k = 0; k < 8 - i; k++) div *= 10;
		sd[i] = uint8_t((serial_number / div) % 10);
	}
	uint8_t *d = m_pic_data;
	d[12] = 0; d[13] = 0; d[14] = 0; d[15] = 0;
	uint32_t temp = 0x174 * (year - 1980) + 0x1f * (month - 1) + day;
	d[10] = (temp >> 8) & 0xff; d[11] = temp & 0xff;
	temp = sd[4] + sd[7] * 10 + sd[1] * 100;
	temp = (temp + 5 * d[13]) * 0x1bcd + 0x1f3f0;
	d[7] = temp & 0xff; d[8] = (temp >> 8) & 0xff; d[9] = (temp >> 16) & 0xff;
	temp = sd[6] + sd[8] * 10 + sd[0] * 100 + sd[2] * 10000;
	temp = (temp + 2 * d[13] + d[12]) * 0x107f + 0x71e259;
	d[3] = temp & 0xff; d[4] = (temp >> 8) & 0xff; d[5] = (temp >> 16) & 0xff; d[6] = (temp >> 24) & 0xff;
	temp = sd[5] * 10 + sd[3] * 100;
	temp = (temp + d[12]) * 0x245 + 0x3d74;
	d[0] = temp & 0xff; d[1] = (temp >> 8) & 0xff; d[2] = (temp >> 16) & 0xff;
}

uint8_t MidZeus2::pic_status_r()
{
	uint8_t result = 0;
	if (m_pic_latch & 0xf00)
	{
		if (now() > m_pic_latch_expire) m_pic_latch &= 0xff;
		else m_pic_latch -= 0x100;
		result = 1;
	}
	return result;
}

uint8_t MidZeus2::pic_read()
{
	uint8_t result = 0;
	if (m_pic_latch & 0xf00) result = m_pic_latch & 0xff;
	else if (m_pic_index < m_pic_total) result = 0xff;
	return result;
}

void MidZeus2::pic_write(uint8_t data)
{
	m_pic_latch = (data & 0x00f) | 0x480;
	m_pic_latch_expire = now() + msched::attotime::from_msec(1);
	if (!(data & 0x10)) return;
	const int cmd = m_pic_state ? (m_pic_state & 0x0f) : (m_pic_latch & 0x0f);
	switch (cmd)
	{
	case 0:
		if (m_pic_index < m_pic_total) m_pic_latch = 0x400 | m_pic_buffer[m_pic_index++];
		break;
	case 1:
		if (m_pic_index < m_pic_total) m_pic_latch = 0x400 | m_pic_buffer[m_pic_index++];
		else { std::memcpy(m_pic_buffer, m_pic_data, 16); m_pic_total = 16; m_pic_index = 0; }
		break;
	case 3:
		m_pic_index = 0; m_pic_total = 0;
		if (!m_pic_time_just_written)
		{
			struct tm t;
			host_time(t);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_sec);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_min);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_hour);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_wday + 1);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_mday);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_mon + 1);
			m_pic_buffer[m_pic_total++] = make_bcd(t.tm_year - PIC_YEAROFFS);
		}
		else
			for (int i = 0; i < 7; i++) m_pic_buffer[m_pic_total++] = m_pic_time_buf[i];
		break;
	case 4:
		if (m_pic_state == 0) { m_pic_state = 0x14; m_pic_time_index = 0; }
		else if (m_pic_state == 0x14) { m_pic_time_buf[m_pic_time_index] = m_pic_latch & 0x0f; m_pic_state = 0x24; }
		else if (m_pic_state == 0x24)
		{
			m_pic_time_buf[m_pic_time_index++] |= uint8_t(m_pic_latch << 4);
			if (m_pic_time_index < 7) m_pic_state = 0x14;
			else { m_pic_time_timer->adjust(msched::attotime::from_msec(500)); m_pic_time_just_written = true; m_pic_state = 0; }
		}
		break;
	case 5:
		if (m_pic_state == 0) m_pic_state = 0x15;
		else if (m_pic_state == 0x15) { m_pic_nvram_addr = m_pic_latch & 0x0f; m_pic_state = 0x25; }
		else if (m_pic_state == 0x25) { m_pic_state = 0x35; m_pic_nvram_addr |= uint8_t(m_pic_latch << 4); }
		else if (m_pic_state == 0x35) { m_pic_state = 0x45; m_pic_nvram[m_pic_nvram_addr] = m_pic_latch & 0x0f; }
		else if (m_pic_state == 0x45) { m_pic_state = 0; m_pic_nvram[m_pic_nvram_addr] |= uint8_t(m_pic_latch << 4); }
		break;
	case 6:
		if (m_pic_state == 0) m_pic_state = 0x16;
		else if (m_pic_state == 0x16) { m_pic_nvram_addr = m_pic_latch & 0x0f; m_pic_state = 0x26; }
		else if (m_pic_state == 0x26)
		{
			m_pic_state = 0;
			m_pic_nvram_addr |= uint8_t(m_pic_latch << 4);
			m_pic_total = 0; m_pic_index = 0;
			m_pic_buffer[m_pic_total++] = m_pic_nvram[m_pic_nvram_addr];
		}
		break;
	case 8:   // reflect inverted (Cruis'n Exotica)
		m_pic_latch = 0x400 | (~cmd & 0xff);
		break;
	default: break;
	}
}

// ---- M48T35 timekeeper ------------------------------------------------------------------------------------------------------

void MidZeus2::tk_counters_to_ram()
{
	m_tk[TK_CONTROL] = m_tk_control; m_tk[TK_SECONDS] = m_tk_seconds; m_tk[TK_MINUTES] = m_tk_minutes; m_tk[TK_HOURS] = m_tk_hours;
	m_tk[TK_DAY] = m_tk_day; m_tk[TK_DATE] = m_tk_date; m_tk[TK_MONTH] = m_tk_month; m_tk[TK_YEAR] = m_tk_year;
}

void MidZeus2::tk_counters_from_ram()
{
	m_tk_control = m_tk[TK_CONTROL]; m_tk_seconds = m_tk[TK_SECONDS]; m_tk_minutes = m_tk[TK_MINUTES]; m_tk_hours = m_tk[TK_HOURS];
	m_tk_day = m_tk[TK_DAY]; m_tk_date = m_tk[TK_DATE]; m_tk_month = m_tk[TK_MONTH]; m_tk_year = m_tk[TK_YEAR];
}

void MidZeus2::tk_tick()
{
	if ((m_tk_seconds & TK_SECONDS_ST) || (m_tk_control & TK_CONTROL_W)) return;
	int carry = inc_bcd(&m_tk_seconds, 0x7f, 0x00, 0x59);
	if (carry) carry = inc_bcd(&m_tk_minutes, 0x7f, 0x00, 0x59);
	if (carry) carry = inc_bcd(&m_tk_hours, 0x3f, 0x00, 0x23);
	if (carry)
	{
		static const uint8_t daysinmonth[] = {0x31, 0x28, 0x31, 0x30, 0x31, 0x30, 0x31, 0x31, 0x30, 0x31, 0x30, 0x31};
		inc_bcd(&m_tk_day, 0x07, 0x01, 0x07);
		const uint8_t month = from_bcd(m_tk_month), year = from_bcd(m_tk_year);
		const uint8_t maxdays = (month == 2 && (year % 4) == 0) ? 0x29 : (month >= 1 && month <= 12) ? daysinmonth[month - 1] : 0x31;
		carry = inc_bcd(&m_tk_date, 0x3f, 0x01, maxdays);
	}
	if (carry) carry = inc_bcd(&m_tk_month, 0x1f, 0x01, 0x12);
	if (carry) carry = inc_bcd(&m_tk_year, 0xff, 0x00, 0x99);
	if (carry && (m_tk_day & TK_DAY_CEB)) m_tk_day ^= TK_DAY_CB;   // (the M48T35 has no century register)
	if (!(m_tk_control & TK_CONTROL_R)) tk_counters_to_ram();
}

uint8_t MidZeus2::tk_read(uint32_t off) { return m_tk[off & 0x7fff]; }

void MidZeus2::tk_write(uint32_t off, uint8_t data)
{
	off &= 0x7fff;
	if (off == TK_CONTROL)
	{
		if ((m_tk_control & TK_CONTROL_W) && !(data & TK_CONTROL_W)) tk_counters_from_ram();
		if ((m_tk_control & TK_CONTROL_R) && !(data & TK_CONTROL_W)) tk_counters_to_ram();
		m_tk_control = data;
	}
	else if (off == TK_DAY)
		m_tk_day = uint8_t((m_tk_day & ~TK_DAY_CEB) | (data & TK_DAY_CEB));
	m_tk[off] = data;
}

// ---- FireWire ------------------------------------------------------------------------------------------------------------

void MidZeus2::fw_check_interrupts()
{
	const uint32_t active = m_fw_int_status & m_fw_int_mask;
	if (active & 0x7fffffff) m_fw_int_status |= FW_INT_INT;
	else m_fw_int_status &= ~FW_INT_INT;
	m_fw_int = (m_fw_int_status & m_fw_int_mask & FW_INT_INT) ? 1 : 0;
	fw_update_irq();
}

void MidZeus2::fw_update_irq()
{
	m_exec->set_input_line(TMS320C3X_IRQ3, (m_fw_int_enable && m_fw_int) ? ASSERT_LINE : CLEAR_LINE);
}

// ibm21s85x_base_device::reset_tick: the reset line to the link (phy_reset_w: PHRST) and its RC circuit's time
void MidZeus2::phy_reset_tick(int32_t param)
{
	if (param)
		m_phy_reset_timer->adjust(msched::attotime::never);
	else
	{
		m_fw_int_status |= 0x10000000;   // INT_PHRST
		fw_check_interrupts();
		m_phy_reset_timer->adjust(msched::attotime::from_usec(26266), 1);
	}
}

// ---- linked cabinets: the FireWire bus between the programs ---------------------------------------------------------
// The cabinets' links and PHYs on a 1394 bus, carried by the room's transport (link, machine/vunit_comm.h) as whole
// packets. MAME's devices are a link that is not connected (tsb12lv01a.cpp, ibm21s850.cpp); what is done here follows
// what the game's own driver does with them (2.4: C7BC..C962 and CE11..CF80):
//  * At its start and after each bus reset the game reads the PHY's register 0: its physical ID (bits 2-7) and whether
//    it is the root (bit 1). The master sets its PHY's root holdoff and resets the bus, so it becomes the root, which is
//    the node with the highest ID. Here the cabinets on the bus get IDs in the order of their cabinet numbers, the
//    master (cabinet 1) the highest. A bus reset sets PHRST in the link's interrupts, which the game looks at often
//    (C920) and answers by reading register 0 again and clearing its table of cabinets.
//  * The game sends only asynchronous block writes to the broadcast node 63 (the ATF: the first quadlet at 80h, the
//    header's three others and the data at 84h, the last at 8Ch). A broadcast is not acknowledged; the transmitter is
//    ready again at once.
//  * A cabinet receives every other cabinet's packet in its GRF: the four header quadlets as the receiver sees them
//    (destination and source ID in front), one more quadlet, then the data - the game reads five quadlets before the
//    data (CF29). GRF status bit 30 (CD) marks a packet's first quadlet; the game polls it (C90C) and, finding a
//    quadlet that does not begin a packet, empties the GRF (C919), so nothing may follow a packet's data.
// The transport's packets: byte 0 E1, byte 1 the sender's cabinet, bytes 2-5 its picture's number, then a list of
// what it sends, each a byte what (1 a packet, 2 a bus reset, 3 hello, 4 the master's places and 5 a slave's answer
// to them: link_places_hook, 10h + c slave c's answer passed on by the master: fw_master_answer), a byte the number of
// quadlets and the quadlets (little-endian); a 0 ends the list.
// What a cabinet sends goes out gathered: when the game looks for an answer (fw_poll) and at the end of each picture
// (a game sends up to twenty packets in a picture; one transport packet each would be twenty). A cabinet says hello
// twice a second; one not heard for three seconds is off the bus.
static bool fw_log() { static const bool on = std::getenv("FWLOG") != nullptr; return on; }
static bool fw_proxy() { static const bool on = std::getenv("FWNOPROXY") == nullptr; return on; }   // (fw_master_answer)

int MidZeus2::link_cabinet() const
{
	if (inputs.dips & 0x2000) return 0;              // (DS1 switch 14: Link, a bit set is the switch off)
	return 4 - ((inputs.dips >> 14) & 3);            // (Linking I.D.: 3 master #1 ... 0 slave #4)
}

int MidZeus2::link_nodes() const
{
	int n = 0;
	for (int c = 0; c < 4; c++) n += ((m_fw_members | (link_cabinet() ? 1u << (link_cabinet() - 1) : 0u)) >> c) & 1;
	return std::max(n, 1);
}

void MidZeus2::fw_send_raw(uint8_t kind, const uint32_t *q, size_t n)
{
	const int cab = link_cabinet();
	if (!link.active() || !cab) return;
	n = std::min<size_t>(n, 0xbe);
	if (!m_fw_out.empty() && m_fw_out.size() + 2 + 4 * n + 1 > 0x300) fw_flush();
	if (m_fw_out.empty()) m_fw_out = {0xe1, uint8_t(cab), uint8_t(m_frames), uint8_t(m_frames >> 8), uint8_t(m_frames >> 16), uint8_t(m_frames >> 24)};
	m_fw_out.push_back(kind);
	m_fw_out.push_back(uint8_t(n));
	const size_t at = m_fw_out.size();
	m_fw_out.resize(at + 4 * n);
	if (n) std::memcpy(m_fw_out.data() + at, q, 4 * n);
}

void MidZeus2::fw_flush()
{
	if (m_fw_out.empty()) return;
	m_fw_out.push_back(0);   // (the end of the list)
	if (link.active()) link.raw_send(m_fw_out.data(), m_fw_out.size());
	m_fw_out.clear();
}

void MidZeus2::fw_bus_reset()
{
	// this cabinet's physical ID: its place among the cabinets on the bus, the master's the highest (the root)
	const int cab = link_cabinet();
	uint8_t members = m_fw_members;
	if (cab) members |= uint8_t(1u << (cab - 1));
	int id = 0, nodes = 0;
	for (int c = 2; c <= 4; c++)
		if (members & (1u << (c - 1))) { if (c < cab) id++; nodes++; }
	if (members & 1) nodes++;
	if (cab == 1 || !cab) id = std::max(nodes - 1, 0);
	const bool root = id == std::max(nodes - 1, 0);
	m_phy_regs[0] = uint8_t((id << 2) | (root ? 0x02 : 0) | 0x01);
	m_fw_int_status |= 0x10000000;   // INT_PHRST
	if (fw_log()) std::fprintf(stderr, "FW f%llu bus reset: members %X, physical ID %d%s\n", (unsigned long long)m_frames, unsigned(members), id, root ? " (root)" : "");
	fw_check_interrupts();
	fw_bus_resets++;
}

void MidZeus2::fw_atf_end()
{
	std::vector<uint32_t> p;
	p.swap(m_atf);
	if (p.size() < 4) return;
	// (the transmitter is ready again at once; a broadcast gets no acknowledge)
	m_fw_int_status |= FW_INT_TXRDY;
	fw_check_interrupts();
	const uint32_t tcode = (p[0] >> 4) & 0xf;
	if (tcode != 1 && tcode != 0) return;   // (block and quadlet writes: all the game sends)
	fw_send_raw(1, p.data(), p.size());
	fw_packets_out++;
	fw_master_answer(p);
	if (fw_log()) std::fprintf(stderr, "FW f%llu out %zu quadlets, word0 %08X (%s)\n", (unsigned long long)m_frames, p.size(), p.size() > 4 ? p[4] : 0, link.active() ? "sent" : "no link");
}

// The master answers for the slaves. The game's exchange (CE11) is the master's: once a picture it asks (1), each
// slave says it is there (2), the master names who is (3), each says so again (8), the master sends its data (4, 6
// and 9: a length and the data, a list of the game's messages) and asks each slave for its data in turn (5 with the
// slave's bit), each answers with its own 6 and 9, and the master ends it (7). On the bus that is microseconds; here
// every question and answer goes through the network, five times there and back in a picture, and at 10 ms each way
// the games ran at half speed and slower (the slaves' clocks most). So the master's machine gives the answers itself,
// at once: 2 and 8 as the slaves give them, and to its question 5 the data that slave sent last - each of its blocks
// once, in order. When none has come since (the network is slower than a picture), the slave's state of its last block
// (its first messages, 2 and 3, which it sends every picture) and none of its other messages: those come once, with
// their block. The slaves' own 2 and 8 are not needed then. The master passes all these answers on to the slaves, at
// their place behind its question (a slave's 6 and 9 straight from another slave came in the middle of the master's,
// and the game's check of its messages, A2C1, stopped it); the slaves take the exchange's packets only from the
// master and answer when asked: nothing waits for a way there and back. (FWNOPROXY=1: the bus as it is.)

bool MidZeus2::fw_master_take(int from, const std::vector<uint32_t> &q)
{
	if (link_cabinet() != 1 || !fw_proxy() || from < 2 || from > 4 || q.size() < 5) return false;
	const uint32_t type = q[4] & 0xf;
	if (type == 2 || type == 8) return true;               // (given by the master's machine already)
	std::deque<FwBlock> &blocks = m_fw_blocks[from];
	if (type == 6 && q.size() >= 6)
	{
		blocks.push_back(FwBlock{q[5], {q}, {}});
		while (blocks.size() > 64) { blocks.pop_front(); fw_blocks_dropped++; }   // (only when the master has not asked for many seconds)
		return true;
	}
	if (type == 9 && !blocks.empty() && blocks.back().data.size() < blocks.back().len)
	{
		FwBlock &b = blocks.back();
		b.packets.push_back(q);
		b.data.insert(b.data.end(), q.begin() + 5, q.end());
		return true;
	}
	return false;
}

void MidZeus2::fw_master_answer(const std::vector<uint32_t> &p)
{
	if (link_cabinet() != 1 || !fw_proxy() || p.size() < 5) return;
	const uint32_t type = p[4] & 0xf;
	auto give = [&](int c, std::vector<uint32_t> data) {
		std::vector<uint32_t> q = {0x00000010u, 0xffff0000u, 0, uint32_t(4 * data.size()) << 16};
		q.insert(q.end(), data.begin(), data.end());
		fw_deliver(c, q);
		fw_send_raw(uint8_t(0x10 | c), q.data(), q.size());
	};
	if (type == 1 || type == 3)
		for (int c = 2; c <= 4; c++)
			if (m_fw_members & (1u << (c - 1)))
				give(c, {type == 1 ? (p[4] & 0xffff0000u) | 2u : 8u, 1u << (c - 1)});
	if (type == 5 && p.size() >= 6)
	{
		int c = 0;
		for (int k = 2; k <= 4; k++) if (p[5] == (1u << (k - 1))) c = k;
		if (!c || !(m_fw_members & (1u << (c - 1)))) return;
		std::deque<FwBlock> &blocks = m_fw_blocks[c];
		if (!blocks.empty() && blocks.front().data.size() >= blocks.front().len)
		{
			FwBlock b = blocks.front();
			blocks.pop_front();
			std::vector<uint32_t> last = b.data;   // (the newest block's data: its state)
			if (blocks.empty() || blocks.front().data.size() < blocks.front().len)
				for (const std::vector<uint32_t> &q : b.packets) { fw_deliver(c, q); fw_send_raw(uint8_t(0x10 | c), q.data(), q.size()); }
			else
			{
				// (more than one waiting - the network brought two at once: they go as one, their messages one after the
				// other, so that the slave's data are not later and later behind; the game's block holds up to 1F4h words)
				while (!blocks.empty() && blocks.front().data.size() >= blocks.front().len && b.data.size() + blocks.front().data.size() <= 0x1f0)
				{
					last = blocks.front().data;
					b.data.insert(b.data.end(), blocks.front().data.begin(), blocks.front().data.end());
					blocks.pop_front();
					fw_blocks_joined++;
				}
				give(c, {6u, uint32_t(b.data.size())});
				for (size_t at = 0; at < b.data.size(); at += 0x3c)
				{
					std::vector<uint32_t> d = {9u};
					d.insert(d.end(), b.data.begin() + ptrdiff_t(at), b.data.begin() + ptrdiff_t(std::min(b.data.size(), at + 0x3c)));
					give(c, d);
				}
			}
			// (the state for the pictures without a block: its messages 2 (one word) and 3 (four) at its front)
			size_t i = 0;
			while (i < last.size())
			{
				const uint32_t t = last[i] & 0xff;
				const size_t len = t == 2 ? 2 : t == 3 ? 5 : 0;
				if (!len || i + len > last.size()) break;
				i += len;
			}
			m_fw_state[c].assign(last.begin(), last.begin() + ptrdiff_t(i));
			fw_blocks_given++;
		}
		else if (!m_fw_state[c].empty())
		{
			give(c, {6u, uint32_t(m_fw_state[c].size())});
			std::vector<uint32_t> d = {9u};
			d.insert(d.end(), m_fw_state[c].begin(), m_fw_state[c].end());
			give(c, d);
			fw_blocks_state++;
		}
	}
}

void MidZeus2::fw_deliver(int from, const std::vector<uint32_t> &q)
{
	// a packet to another node is not this one's, as on the bus (the game sends only to the broadcast node, 63)
	const uint32_t dest = (q[1] >> 16) & 0x3f;
	if (dest != 0x3f && dest != uint32_t(m_phy_regs[0] >> 2)) return;
	// the source's ID: its physical ID on this bus as this cabinet counts (the same order on every cabinet)
	const int cab = link_cabinet();
	const size_t n = q.size();
	int src = 0, nodes = 0;
	for (int c = 2; c <= 4; c++) if (((m_fw_members | (1u << (cab - 1))) >> (c - 1)) & 1) { if (c < from) src++; nodes++; }
	if ((m_fw_members | (1u << (cab - 1))) & 1) nodes++;
	if (from == 1) src = std::max(nodes - 1, 0);
	const size_t data = std::min<size_t>((q[3] >> 16) / 4, n - 4);
	m_grf.push_back({(q[1] & 0xffff0000u) | (q[0] & 0xffffu), true});
	m_grf.push_back({(0xffc0u | uint32_t(src)) << 16 | (q[1] & 0xffffu), false});
	m_grf.push_back({q[2], false});
	m_grf.push_back({q[3], false});
	m_grf.push_back({0, false});
	for (size_t i = 0; i < data; i++) m_grf.push_back({q[4 + i], false});
	fw_packets_in++;
	if (fw_log()) std::fprintf(stderr, "FW f%llu in from cabinet %d to node %X: %zu quadlets, word0 %08X\n", (unsigned long long)m_frames, from, dest, n, n > 4 ? q[4] : 0);
}

void MidZeus2::fw_poll()
{
	const int cab = link_cabinet();
	if (!link.active() || !cab) { if (m_fw_members) { m_fw_members = 0; fw_bus_reset(); } return; }
	fw_flush();   // (a game that waits for an answer: its question goes out now)
	link.poll();
	const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	bool reset = false;
	std::array<uint8_t, 0x300> b;
	while (link.raw_recv(b))
	{
		if (b[0] != 0xe1 || b[1] < 1 || b[1] > 4 || b[1] == cab) continue;
		const int from = b[1];
		const uint8_t bit = uint8_t(1u << (from - 1));
		const uint32_t sframe = uint32_t(b[2]) | uint32_t(b[3]) << 8 | uint32_t(b[4]) << 16 | uint32_t(b[5]) << 24;
		m_fw_seen[from] = t;
		if (!(m_fw_members & bit)) { m_fw_members |= bit; reset = true; }
		for (size_t at = 6; at + 2 <= b.size() && b[at] != 0; )
		{
			const uint8_t kind = b[at];
			const size_t n = b[at + 1];
			const uint8_t *body = b.data() + at + 2;
			at += 2 + 4 * n;
			if (at > b.size()) break;
			if (kind == 2) reset = true;
			else if (kind == 4 && from == 1 && n >= 14)
			{
				// the master's places (link_places_hook): the master's clock when it sent them, how long after that all take
				// them, the way from the master to each cabinet (ms); this cabinet takes them at that moment by its clock (the
				// smallest shift seen is the clocks' shift plus the shortest way here) and sends the master's time back
				uint32_t q[14];
				std::memcpy(q, body, sizeof(q));
				const uint32_t now = lp_ms();
				m_lp_shift.add(int32_t(now - q[0]), now);
				uint32_t at = q[0] + uint32_t(m_lp_shift.get()) + q[1] - q[2 + cab - 1];
				if (int32_t(at - now) < 0) at = now;
				LpWait w{at, {}, {}};
				for (int i = 0; i < 4; i++) { w.overall[i] = uint8_t(q[6 + i]); w.linked[i] = uint8_t(q[10 + i]); }
				m_lp_wait.push_back(w);
				fw_send_raw(5, q, 1);
				if (fw_log()) std::fprintf(stderr, "FW f%llu places sent at the master's %u ms: all %u ms later, the way here %u ms, shift %lld: in %d ms\n", (unsigned long long)m_frames, q[0], q[1], q[2 + cab - 1], (long long)m_lp_shift.get(), int(int32_t(at - now)));
			}
			else if (kind == 5 && cab == 1 && n >= 1 && from >= 2)
			{
				uint32_t t0;
				std::memcpy(&t0, body, 4);
				const uint32_t now = lp_ms();
				m_lp_rtt[from].add(int32_t(now - t0), now);
			}
			else if ((kind == 1 || (kind & 0xf0) == 0x10) && n >= 5)
			{
				// (0x10 | c: the master passes on slave c's answer, at its place in the exchange)
				const int src = kind == 1 ? from : kind & 0xf;
				if (src < 1 || src > 4 || src == cab) continue;
				FwRx r{src, from, sframe, std::vector<uint32_t>(n)};
				std::memcpy(r.q.data(), body, 4 * n);
				const uint32_t type = r.q[4] & 0xf;
				if (kind == 1 && from != 1 && cab != 1 && fw_proxy() && (type == 2 || type == 8 || type == 6 || type == 9)) continue;   // (it comes from the master, in its place)
				if (!fw_master_take(from, r.q)) m_fw_rx.push_back(std::move(r));
			}
		}
	}
	// Into the GRF, in the order they arrived (the bus has one order for all; the host passes the packets on in the
	// order it has them): what a cabinet sent in one of its pictures goes in together (a question and its answer within
	// a picture stay quick); what it sent in a later picture waits, and everything behind it, until this cabinet's game
	// has found the GRF empty - on the bus they are a picture apart, and the game reads them one at a time. (The game
	// takes a question that comes right behind the end of the exchange before it for that exchange's and drops it: the
	// master asked again only 30 pictures later, every time, and no race began.) More than eight pictures' packets
	// waiting (a slow connection's burst) go in at once.
	{
		size_t frames = 0;
		uint32_t last[5];
		std::copy(std::begin(m_fw_rx_sframe), std::end(m_fw_rx_sframe), last);
		for (const FwRx &r : m_fw_rx) if (r.sframe != last[r.via]) { frames++; last[r.via] = r.sframe; }
		while (!m_fw_rx.empty())
		{
			const FwRx &r = m_fw_rx.front();
			const bool same = r.sframe == m_fw_rx_sframe[r.via];
			if (!same && !m_fw_grf_drained && frames <= 8) break;
			if (!same) { m_fw_rx_sframe[r.via] = r.sframe; frames--; }
			fw_deliver(r.from, r.q);
			m_fw_grf_drained = false;
			m_fw_rx.pop_front();
		}
	}
	for (int c = 1; c <= 4; c++)
		if (c != cab && (m_fw_members & (1u << (c - 1))) && t - m_fw_seen[c] > 3.0) { m_fw_members &= uint8_t(~(1u << (c - 1))); reset = true; }
	if (reset) fw_bus_reset();
	if (m_frames >= m_fw_hello_frame) { m_fw_hello_frame = m_frames + 28; fw_send_raw(3, nullptr, 0); }
	fw_flush();
}

uint32_t MidZeus2::fw_read(uint32_t off)
{
	switch (off)
	{
	case 0x00: return m_fw_version;
	case 0x04: return m_fw_node_address;
	case 0x08: return m_fw_ctrl;
	case 0x0c: return m_fw_int_status;
	case 0x10: return m_fw_int_mask;
	case 0x14: return m_fw_cycle_timer;
	case 0x18: return m_fw_isoch_port_num;
	case 0x1c: return m_fw_fifo_ctrl;
	case 0x20: return m_fw_diag_ctrl;
	case 0x24: return m_fw_phy_access;
	case 0x30: return m_fw_atf_status;
	case 0x34: return m_fw_itf_status;
	case 0x3c:
	{
		// (the GRF as it is: EMPTY, CD when the next quadlet begins a packet, the number of quadlets in it). A game that
		// waits for the GRF looks at the transport now and then too, not only once a picture.
		if (m_grf.empty()) m_fw_grf_drained = true;
		if (m_grf.empty() && ++m_fw_poll_reads % 256 == 0)
		{
			fw_poll();
			// A game that waits for the other cabinets waits in its own time: on the board that is real time, here a
			// picture is made in a few milliseconds and the rest of it is waited at its end. So while the GRF stays
			// empty and there are others on the bus, the machine's time does not run ahead of the clock since the
			// picture began - otherwise the game's "four pictures" for an answer were 12 milliseconds, and already a
			// network's 10 milliseconds each way stopped the races (the master went on without the answers).
			if (m_grf.empty() && m_fw_members)
				for (;;)
				{
					const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() - m_fw_wall0;
					if (emu_seconds() - m_fw_emu0 <= wall) break;
					std::this_thread::sleep_for(std::chrono::microseconds(200));
					fw_poll();
					if (!m_grf.empty()) break;
				}
		}
		const uint32_t n = uint32_t(std::min<size_t>(m_grf.size(), 0x1ff));
		return (m_fw_grf_status & 0x0007fe00u) | (m_grf.empty() ? 0x80000000u : 0) | (!m_grf.empty() && m_grf.front().second ? 0x40000000u : 0) | (n << 19) | n;
	}
	case 0xc0:
	{
		if (m_grf.empty()) return 0;
		const uint32_t q = m_grf.front().first;
		m_grf.pop_front();
		return q;
	}
	default: return 0;
	}
}

void MidZeus2::fw_write(uint32_t off, uint32_t data)
{
	switch (off)
	{
	case 0x08:
		if (data & FW_CTRL_RSTTX) { data &= ~FW_CTRL_RSTTX; m_fw_int_status |= FW_INT_TXRDY; fw_check_interrupts(); }
		if (data & FW_CTRL_RSTRX) data &= ~FW_CTRL_RSTRX;
		m_fw_ctrl = data;
		break;
	case 0x0c: m_fw_int_status &= ~data; fw_check_interrupts(); break;
	// the ATF: the first quadlet of a packet, the next ones, and the last (continue and update: the packet goes)
	case 0x80: m_atf.clear(); m_atf.push_back(data); break;
	case 0x84: if (m_atf.size() < 0x200) m_atf.push_back(data); break;
	case 0x88: case 0x8c: if (m_atf.size() < 0x200) m_atf.push_back(data); fw_atf_end(); break;
	case 0x10: m_fw_int_mask = data; fw_check_interrupts(); break;
	case 0x1c:
	{
		m_fw_fifo_ctrl &= ~FW_FIFO_RW_BITS;
		m_fw_fifo_ctrl |= data & FW_FIFO_RW_BITS;
		const uint32_t atf_size = (m_fw_fifo_ctrl & FW_FIFO_ATF_SIZE_MASK) >> FW_FIFO_ATF_SIZE_SHIFT;
		const uint32_t itf_size = m_fw_fifo_ctrl & FW_FIFO_ITF_SIZE_MASK;
		if (data & FW_FIFO_CLRATF) { m_fw_atf_status &= ~(0x80000000u | 0x20000000u | 0x03fe0000u | 0x000001ffu); m_fw_atf_status |= 0x40000000u | atf_size; }
		if (data & FW_FIFO_CLRITF) { m_fw_itf_status &= ~(0x80000000u | 0x000001ffu); m_fw_itf_status |= 0x40000000u | itf_size; }
		if (data & FW_FIFO_CLRGRF)
		{
			const uint32_t grf_size = 0x200 - (atf_size + itf_size);
			m_fw_grf_status &= ~(0x40000000u | 0x20000000u | 0x1ff80000u | 0x000001ffu);
			m_fw_grf_status |= 0x80000000u | (grf_size << 9);
		}
		break;
	}
	case 0x24:
	{
		const uint8_t addr = uint8_t((data & FW_PHY_RGAD_MASK) >> 24);
		if (data & FW_PHY_WRPHY)
		{
			// the PHY's registers (ibm21s85x_base_device::write)
			uint8_t v = uint8_t((data & FW_PHY_RGDATA_MASK) >> 16);
			if (addr == 0x01) { v &= ~0x40; m_phy_regs[1] = v; }
			else if (addr == 0x0d || addr == 0x0e) m_phy_regs[addr] = v;
			else if (addr == 0x0f)
			{
				if (v & 0x80) { v &= ~0x80; m_phy_reset_timer->adjust(msched::attotime::zero, 0); }   // soft power-on reset
				m_phy_regs[addr] = v;
			}
			// IBR, register 1's bit 40h: the PHY resets the bus - every cabinet's (fw_bus_reset)
			if (addr == 0x01 && (uint8_t((data & FW_PHY_RGDATA_MASK) >> 16) & 0x40))
			{
				fw_send_raw(2, nullptr, 0);
				fw_flush();
				fw_bus_reset();
			}
		}
		if (data & FW_PHY_RDPHY)
		{
			m_fw_phy_access &= ~(FW_PHY_RXAD_MASK | FW_PHY_RXDATA_MASK);
			m_fw_phy_access |= uint32_t(addr) << 8;
			m_fw_phy_access |= addr < 0x10 ? m_phy_regs[addr] : 0;
			m_fw_int_status |= FW_INT_PHYRRX;
			fw_check_interrupts();
		}
		m_fw_phy_access &= ~(FW_PHY_RGAD_MASK | FW_PHY_RGDATA_MASK);
		m_fw_phy_access |= data & (FW_PHY_RGAD_MASK | FW_PHY_RGDATA_MASK);
		break;
	}
	default: break;
	}
}

// ---- crusnexo's lamps and analog inputs ----------------------------------------------------------------------------------

void MidZeus2::leds_w(uint32_t off, uint32_t data)
{
	switch (off)
	{
	case 0: outputs.wheel_motor = uint8_t(data); break;
	case 1: outputs.lamps = uint8_t(data); break;
	case 2:
		for (int bit = 4; bit < 7; bit++)
			if (!(m_leds_select & (1 << bit))) outputs.digits[bit] = uint8_t(~data);
		for (int bit = 0; bit < 3; bit++)
			if (!(m_leds_select & (1 << bit)))
				for (int led = 0; led < 8; led++)
				{
					const uint32_t m = 1u << (bit * 8 + led);
					outputs.leds = ((~data >> led) & 1) ? (outputs.leds | m) : (outputs.leds & ~m);
				}
		break;
	case 3: m_leds_select = uint8_t(data); break;
	}
}

uint32_t MidZeus2::analog_r(uint32_t off)
{
	switch (off & 3)
	{
	case 0: return 0;               // ANALOG0: unused
	case 1: return inputs.brake;    // ANALOG1
	case 2: return inputs.gas;      // ANALOG2
	default: return inputs.wheel;   // ANALOG3
	}
}

// ---- NVRAM ------------------------------------------------------------------------------------------------------------------

bool MidZeus2::load_nvram(const std::string &dir)
{
	bool any = false;
	auto rd = [&](const char *name, void *dst, size_t n) {
		FILE *f = std::fopen((dir + "/" + name).c_str(), "rb");
		if (!f) return;
		any = std::fread(dst, 1, n, f) == n || any;
		std::fclose(f);
	};
	rd("nvram", m_nvram.data(), m_nvram.size() * 4);
	rd("m48t35", m_tk.data(), m_tk.size());
	rd("ioasic", m_pic_nvram, sizeof(m_pic_nvram));
	tk_counters_to_ram();
	return any;
}

bool MidZeus2::save_nvram(const std::string &dir) const
{
	bool ok = true;
	auto wr = [&](const char *name, const void *src, size_t n) {
		FILE *f = std::fopen((dir + "/" + name).c_str(), "wb");
		if (!f) { ok = false; return; }
		ok = std::fwrite(src, 1, n, f) == n && ok;
		std::fclose(f);
	};
	wr("nvram", m_nvram.data(), m_nvram.size() * 4);
	wr("m48t35", m_tk.data(), m_tk.size());
	wr("ioasic", m_pic_nvram, sizeof(m_pic_nvram));
	return ok;
}
