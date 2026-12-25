// Atari / Midway Seattle board with the widget board (California Speed). See seattle.h; behaviour follows MAME's
// williams/seattle.cpp, devices/machine/gt64xxx.cpp, devices/machine/pci.cpp, williams/midwayic.cpp and
// devices/video/voodoo_pci.cpp (BSD-3-Clause, copyright-holders: Aaron Giles, Ted Green, Olivier Galibert).
#include "seattle.h"

#include "chd_reader.h"
#include "pci_ide.h"
#include "../audio/dcs2.h"
#include "../cpu/mips3/mips3.h"
#include "../video/voodoo/voodoo1.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>

#include "../../third_party/miniz/miniz.h"

namespace {

constexpr uint32_t SYSTEM_CLOCK = 50000000;
constexpr int GALILEO_IRQ_NUM = 0, IOASIC_IRQ_NUM = 1, IDE_IRQ_NUM = 2;
constexpr int VBLANK_IRQ_SHIFT = 7, WIDGET_IRQ_SHIFT = 1, ETHERNET_IRQ_SHIFT = 2;   // (Flagstaff's ethernet: not used here)
constexpr int WINT_ETHERNET_SHIFT = 2;
constexpr int WREG_ETHER_ADDR = 0, WREG_INTERRUPT = 1, WREG_OUTPUT = 3, WREG_ANALOG = 4, WREG_ETHER_DATA = 5;
constexpr uint32_t SUSPEND_REASON_TRIGGER = 0x0008;   // (MAME's spin_until_trigger)

// the GT64010's registers (dword index)
enum : int {
	GREG_CPU_CONFIG = 0x000 / 4, GREG_R1_0_LO = 0x008 / 4, GREG_R1_0_HI = 0x010 / 4, GREG_R3_2_LO = 0x018 / 4, GREG_R3_2_HI = 0x020 / 4,
	GREG_CS_2_0_LO = 0x028 / 4, GREG_CS_2_0_HI = 0x030 / 4, GREG_CS_3_BOOT_LO = 0x038 / 4, GREG_CS_3_BOOT_HI = 0x040 / 4,
	GREG_PCI_IO_LO = 0x048 / 4, GREG_PCI_IO_HI = 0x050 / 4, GREG_PCI_MEM0_LO = 0x058 / 4, GREG_PCI_MEM0_HI = 0x060 / 4,
	GREG_INTERNAL_SPACE = 0x068 / 4, GREG_PCI_MEM1_LO = 0x080 / 4, GREG_PCI_MEM1_HI = 0x088 / 4,
	GREG_RAS0_LO = 0x400 / 4, GREG_RAS0_HI = 0x404 / 4, GREG_RAS1_LO = 0x408 / 4, GREG_RAS1_HI = 0x40c / 4,
	GREG_RAS2_LO = 0x410 / 4, GREG_RAS2_HI = 0x414 / 4, GREG_RAS3_LO = 0x418 / 4, GREG_RAS3_HI = 0x41c / 4,
	GREG_CS0_LO = 0x420 / 4, GREG_CS0_HI = 0x424 / 4, GREG_CS1_LO = 0x428 / 4, GREG_CS1_HI = 0x42c / 4,
	GREG_CS2_LO = 0x430 / 4, GREG_CS2_HI = 0x434 / 4, GREG_CS3_LO = 0x438 / 4, GREG_CS3_HI = 0x43c / 4,
	GREG_CSBOOT_LO = 0x440 / 4, GREG_CSBOOT_HI = 0x444 / 4,
	GREG_DMA0_COUNT = 0x800 / 4, GREG_DMA0_SOURCE = 0x810 / 4, GREG_DMA0_DEST = 0x820 / 4, GREG_DMA0_NEXT = 0x830 / 4,
	GREG_DMA0_CONTROL = 0x840 / 4, GREG_DMA3_CONTROL = 0x84c / 4,
	GREG_TIMER0_COUNT = 0x850 / 4, GREG_TIMER3_COUNT = 0x85c / 4, GREG_TIMER_CONTROL = 0x864 / 4,
	GREG_PCI_COMMAND = 0xc00 / 4, GREG_PCI_TIMEOUT = 0xc04 / 4, GREG_INTR_CAUSE = 0xc18 / 4, GREG_CPU_MASK = 0xc1c / 4,
	GREG_CONFIG_ADDRESS = 0xcf8 / 4, GREG_CONFIG_DATA = 0xcfc / 4,
};
constexpr int GINT_DMA0COMP_SHIFT = 4, GINT_T0EXP_SHIFT = 8;
constexpr uint32_t PCI_BUS_CLOCK = 33000000;
constexpr int DMA_BURST_SIZE = 32;

// the I/O ASIC's registers
enum : int {
	IOASIC_PORT0, IOASIC_PORT1, IOASIC_PORT2, IOASIC_PORT3, IOASIC_UARTCONTROL, IOASIC_UARTOUT, IOASIC_UARTIN, IOASIC_UNKNOWN7,
	IOASIC_SOUNDCTL, IOASIC_SOUNDOUT, IOASIC_SOUNDSTAT, IOASIC_SOUNDIN, IOASIC_PICOUT, IOASIC_PICIN, IOASIC_INTSTAT, IOASIC_INTCTL
};
// SHUFFLE_CALSPEED
constexpr uint8_t kShuffle[16] = { 0x8, 0x9, 0xa, 0xb, 0x0, 0x1, 0x2, 0x3, 0xf, 0xe, 0xc, 0xd, 0x4, 0x5, 0x6, 0x7 };
constexpr int PIC_UPPER = 328, PIC_YEAROFFS = 100, PIC_YEAR = 1998, PIC_SERIAL_DIGIT = 6;

inline uint32_t combine(uint32_t old, uint32_t data, uint32_t mask) { return (old & ~mask) | (data & mask); }
uint8_t make_bcd(int v) { return uint8_t(((v / 10) << 4) | (v % 10)); }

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

struct CalspeedSet { const char *version, *boot, *chd_name; };
const CalspeedSet kSets[] = {
	{ "calspeed-2.1a", "caspd1_2.u32", "calspeed" },
};

// The SMC91C94 (the widget board's Ethernet chip), as MAME's devices/machine/smc91c9x.cpp (Aaron Giles, Ted Green): its
// registers, the MMU with 16 buffers of 1536 bytes, the transmit queue and the completion FIFOs, the interrupt. The cable
// is the room's transport (Seattle::link, the V-Unit games' VunitComm): a frame the game sends goes to every other
// cabinet of the room as it would on the hub, a frame that arrives goes through the chip's address filter as on the
// cable. Time as MAME's: the frame starts 10 us after the game queues it and is done after its time on a 10 Mbit wire.
struct Smc91c94
{
	enum : int {
		B0_TCR = 0, B0_EPH_STATUS = 1, B0_RCR = 2, B0_COUNTER = 3, B0_MIR = 4, B0_MCR = 5, B0_BANK = 7,
		B1_CONFIG = 8, B1_BASE = 9, B1_IA0_1 = 10, B1_IA2_3 = 11, B1_IA4_5 = 12, B1_GENERAL_PURP = 13, B1_CONTROL = 14,
		B2_MMU_COMMAND = 16, B2_PNR_ARR = 17, B2_FIFO_PORTS = 18, B2_POINTER = 19, B2_DATA_0 = 20, B2_DATA_1 = 21, B2_INTERRUPT = 22,
		B3_MT0_1 = 24, B3_MT2_3 = 25, B3_MT4_5 = 26, B3_MT6_7 = 27, B3_MGMT = 28, B3_REVISION = 29, B3_ERCV = 30,
	};
	enum : uint8_t { EINT_RCV = 0x01, EINT_TX = 0x02, EINT_TX_EMPTY = 0x04, EINT_ALLOC = 0x08, EINT_RX_OVRN = 0x10, EINT_EPH = 0x20, EINT_ERCV = 0x40 };
	enum : uint16_t {
		LINK_OK = 0x4000, LOST_CARR = 0x0400, LATCOL = 0x0200, LTX_BRD = 0x0040, SQET = 0x0020, E16COL = 0x0010, TX_SUC = 0x0001,
		AUTO_RELEASE = 0x0800, LE_ENABLE = 0x0080,
		FDSE = 0x8000, EPH_LOOP = 0x2000, FDUPLX = 0x0800, NOCRC = 0x0100, PAD_EN = 0x0080, LOOP = 0x0002, TXENA = 0x0001,
		SOFT_RST = 0x8000, STRIP_CRC = 0x0200, RXEN = 0x0100, ALMUL = 0x0004, PRMS = 0x0002,
		BRODCAST = 0x4000, ODDFRM = 0x1000, MULTCAST = 0x0001,
	};
	static constexpr int kBuffers = 16, kBufferSize = 256 * 6, kFifo = 32;

	uint16_t reg[64] = {}, mask[64] = {};
	std::vector<uint8_t> mem = std::vector<uint8_t>(size_t(kBuffers) * kBufferSize, 0);
	uint32_t alloc_rx = 0, alloc_tx = 0;
	bool alloc_pending = false;
	uint8_t irq_state = 0, rx_hash = 0;
	int tx_active = 0, rx_active = 0, loopback_result = 0;
	struct Fifo
	{
		uint8_t d[kFifo] = {};
		int h = 0, t = 0;
		void clear() { h = t = 0; }
		void push(uint8_t v) { d[h++] = v; h &= kFifo - 1; }
		uint8_t pop() { const uint8_t v = d[t++]; t &= kFifo - 1; return v; }
		bool empty() const { return h == t; }
		uint8_t curr() const { return d[t]; }
	} queued_tx, completed_tx, completed_rx;

	std::function<void(int)> irq_cb;                       // the chip's interrupt line
	std::function<void(const uint8_t *, int)> send_cb;     // a frame to the cable (with its CRC)
	msched::timer *tx_timer = nullptr, *done_timer = nullptr;
	int done_length = 0;

	static uint32_t crc32(const uint8_t *p, int n)
	{
		uint32_t c = 0xffffffffu;
		for (int i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
		return ~c;
	}

	// device_start's registers (they stay over a reset) and device_reset
	void start()
	{
		reg[B1_CONFIG] = 0x0030; mask[B1_CONFIG] = 0x17c6;
		reg[B1_BASE] = 0x1866; mask[B1_BASE] = 0xfffe;
		mask[B1_IA0_1] = mask[B1_IA2_3] = mask[B1_IA4_5] = 0xffff;
		reg[B3_REVISION] = 0x3345; reg[B0_MIR] = 0x1212;   // (91C94)
	}
	void reset()
	{
		irq_state = 0; tx_active = 0; rx_active = 0;
		reg[B0_TCR] = 0x0000; mask[B0_TCR] = 0xbd87;
		reg[B0_EPH_STATUS] = 0x4000; mask[B0_EPH_STATUS] = 0;
		reg[B0_RCR] = 0x0000; mask[B0_RCR] = 0xc307;
		reg[B0_COUNTER] = 0; mask[B0_COUNTER] = 0;
		reg[B0_MCR] = 0x3300; mask[B0_MCR] = 0x00ff;
		reg[B0_BANK] = 0x3330; mask[B0_BANK] = 0x0007;
		reg[B1_GENERAL_PURP] = 0; mask[B1_GENERAL_PURP] = 0xffff;
		reg[B1_CONTROL] = 0x0100; mask[B1_CONTROL] = 0x68e7;
		reg[B2_MMU_COMMAND] = 0; mask[B2_MMU_COMMAND] = 0x00e7;
		reg[B2_PNR_ARR] = 0x8000; mask[B2_PNR_ARR] = 0x00ff;
		reg[B2_FIFO_PORTS] = 0x8080; mask[B2_FIFO_PORTS] = 0;
		reg[B2_POINTER] = 0; mask[B2_POINTER] = 0xf7ff;
		reg[B2_DATA_0] = reg[B2_DATA_1] = 0; mask[B2_DATA_0] = mask[B2_DATA_1] = 0xffff;
		reg[B2_INTERRUPT] = 0x0004; mask[B2_INTERRUPT] = 0x7f00;
		for (int i = B3_MT0_1; i <= B3_MT6_7; i++) { reg[i] = 0; mask[i] = 0xffff; }
		reg[B3_MGMT] = 0x3030; mask[B3_MGMT] = 0x0f0f;
		reg[B3_ERCV] = 0x331f; mask[B3_ERCV] = 0x009f;
		update_irq();
		mmu_reset();
	}
	void mmu_reset()
	{
		alloc_rx = alloc_tx = 0; alloc_pending = false;
		reg[B0_MIR] &= 0xff; reg[B0_MIR] |= reg[B0_MIR] << 8;
		reset_tx_fifos();
		completed_rx.clear();
		update_irq();
	}
	void reset_tx_fifos() { if (tx_timer) tx_timer->enable(false); queued_tx.clear(); completed_tx.clear(); }
	bool alloc_req(bool tx, int &n)
	{
		const uint32_t cur = alloc_rx | alloc_tx;
		for (int i = 0; i < kBuffers; i++)
			if (!(cur & (1u << i))) { n = i; (tx ? alloc_tx : alloc_rx) |= 1u << i; return true; }
		return false;
	}
	void alloc_release(int n)
	{
		alloc_tx &= ~(1u << n); alloc_rx &= ~(1u << n);
		int p = 0;
		if (alloc_pending && alloc_req(true, p)) { alloc_pending = false; alloc_tx_complete(p); }
	}
	void alloc_tx_complete(int n)
	{
		reg[B2_PNR_ARR] = uint16_t((reg[B2_PNR_ARR] & ~0xff00) | (n << 8));
		reg[B2_INTERRUPT] |= EINT_ALLOC;
		update_irq();
	}
	void update_irq()
	{
		if (completed_tx.empty()) reg[B2_INTERRUPT] &= ~EINT_TX; else reg[B2_INTERRUPT] |= EINT_TX;
		if (completed_rx.empty()) reg[B2_INTERRUPT] &= ~EINT_RCV; else reg[B2_INTERRUPT] |= EINT_RCV;
		const uint8_t st = uint8_t((reg[B2_INTERRUPT] >> 8) & reg[B2_INTERRUPT]);
		if (st != irq_state) { irq_state = st; if (irq_cb) irq_cb(st ? 1 : 0); }
	}

	// ---- receiving -------------------------------------------------------------------------------------------------
	int address_filter(const uint8_t *b)
	{
		if (reg[B0_RCR] & PRMS) return 1;
		if (b[0] & 1)
		{
			static const uint8_t bc[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
			if (!std::memcmp(bc, b, 6)) return 2;
			if (reg[B0_RCR] & ALMUL) return 3;
			const uint32_t crc = crc32(b, 6);
			rx_hash = 0;
			for (int i = 0; i < 6; i++) rx_hash = uint8_t(rx_hash | ((((~crc) >> i) & 1) << (5 - i)));
			const uint64_t mt = uint64_t(reg[B3_MT0_1]) | uint64_t(reg[B3_MT2_3]) << 16 | uint64_t(reg[B3_MT4_5]) << 32 | uint64_t(reg[B3_MT6_7]) << 48;
			return (mt >> rx_hash) & 1 ? 3 : 0;
		}
		uint8_t ia[6];
		for (int i = 0; i < 3; i++) { ia[2 * i] = uint8_t(reg[B1_IA0_1 + i]); ia[2 * i + 1] = uint8_t(reg[B1_IA0_1 + i] >> 8); }
		return std::memcmp(ia, b, 6) ? 0 : 1;
	}
	int receive(const uint8_t *b, int length)
	{
		if (!(reg[B0_RCR] & RXEN)) return -1;
		const int filter = address_filter(b);
		if (!filter) return -1;
		int n;
		if (!alloc_req(false, n)) return -2;
		rx_active = 1;
		uint8_t *p = &mem[size_t(n) * kBufferSize];
		if (reg[B0_RCR] & STRIP_CRC) length -= 4;
		std::memcpy(&p[4], b, size_t(length));
		uint16_t st = 0;
		if (filter == 2) st |= BRODCAST;
		if (filter == 3) st |= uint16_t((rx_hash << 1) | MULTCAST);
		uint16_t blen;
		if (length & 1) { st |= ODDFRM; p[length + 4] = 0x40 | 0x20; blen = uint16_t(length + 5); }
		else { p[length + 4] = 0; p[length + 5] = 0x40; blen = uint16_t(length + 6); }
		p[0] = uint8_t(st); p[1] = uint8_t(st >> 8); p[2] = uint8_t(blen); p[3] = uint8_t(blen >> 8);
		return n + 1;
	}
	void recv_complete(int result)
	{
		if (result > 0) completed_rx.push(uint8_t(result - 1));
		else if (result == -2) reg[B2_INTERRUPT] |= EINT_RX_OVRN;
		update_irq();
		rx_active = 0;
	}
	// a frame from the cable (recv_start_cb)
	void from_cable(const uint8_t *b, int length)
	{
		if (reg[B0_TCR] & (EPH_LOOP | LOOP)) return;
		if (length < 64 || length > kBufferSize - 6) return;
		// (MAME drops a frame that comes while the chip sends - a collision, after which on the cable both are sent again.
		//  Here nobody would send it again: it is taken.)
		recv_complete(receive(b, length));
	}

	// ---- sending -----------------------------------------------------------------------------------------------------
	void tx_poll()
	{
		if (!(reg[B0_TCR] & TXENA) || queued_tx.empty()) return;
		const int n = queued_tx.curr();
		uint8_t *b = &mem[size_t(n) * kBufferSize];
		int length = (b[2] | b[3] << 8) & 0x7ff;
		const uint8_t control = b[length - 1];
		length -= (control & 0x20) ? 1 : 2;
		while (length < 64 && (reg[B0_TCR] & PAD_EN)) b[length++] = 0;
		if ((control & 0x10) || !(reg[B0_TCR] & NOCRC))
		{
			const uint32_t c = crc32(b + 4, length - 4);
			for (int i = 0; i < 4; i++) b[length + i] = uint8_t(c >> (8 * i));
			length += 4;
		}
		length -= 4;
		reg[B0_EPH_STATUS] &= LINK_OK;
		tx_active = 1;
		if (tx_timer) tx_timer->enable(false);
		loopback_result = (reg[B0_TCR] & (EPH_LOOP | LOOP | FDUPLX)) ? receive(b + 4, length) : 0;
		if (!(reg[B0_TCR] & (EPH_LOOP | LOOP)) && send_cb) send_cb(b + 4, length);
		// done after the frame's time on the wire: preamble, the frame, the gap (0.8 us a byte at 10 Mbit/s)
		done_length = length;
		if (done_timer) done_timer->adjust(msched::attotime::from_nsec(int64_t(length + 20) * 800));
		else send_complete();
	}
	void send_complete()
	{
		const int n = queued_tx.pop();
		uint8_t *b = &mem[size_t(n) * kBufferSize];
		reg[B0_EPH_STATUS] |= TX_SUC;
		static const uint8_t bc[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
		if (!std::memcmp(bc, b + 4, 6)) reg[B0_EPH_STATUS] |= LTX_BRD;
		if (queued_tx.empty()) reg[B2_INTERRUPT] |= EINT_TX_EMPTY;
		if (reg[B1_CONTROL] & AUTO_RELEASE) alloc_release(n);
		else
		{
			b[0] = uint8_t(reg[B0_EPH_STATUS]); b[1] = uint8_t(reg[B0_EPH_STATUS] >> 8);
			completed_tx.push(uint8_t(n));
		}
		update_irq();
		if (loopback_result) recv_complete(loopback_result);
		if ((reg[B0_TCR] & TXENA) && !queued_tx.empty() && tx_timer) tx_timer->adjust(msched::attotime::from_usec(10));
		tx_active = 0;
	}
	void command(uint16_t data)
	{
		switch ((data >> 4) & 0xf)
		{
		case 2:   // allocate memory for TX
		{
			int n;
			if (alloc_req(true, n)) alloc_tx_complete(n);
			else { reg[B2_PNR_ARR] |= 0x8000; reg[B2_INTERRUPT] &= ~EINT_ALLOC; alloc_pending = true; update_irq(); }
			break;
		}
		case 4: mmu_reset(); break;
		case 7: if (!completed_tx.empty()) completed_tx.pop(); break;
		case 8: alloc_release(completed_rx.curr()); [[fallthrough]];
		case 6: if (!completed_rx.empty()) completed_rx.pop(); update_irq(); break;
		case 10: alloc_release(reg[B2_PNR_ARR] & 0xff); break;
		case 12:   // enqueue the packet for TX
			if (reg[B0_TCR] & TXENA)
			{
				queued_tx.push(uint8_t(reg[B2_PNR_ARR] & 0xff));
				if (!tx_active && tx_timer && !tx_timer->enabled()) tx_timer->adjust(msched::attotime::from_usec(10));
			}
			break;
		case 14: reset_tx_fifos(); break;
		default: break;
		}
		reg[B2_MMU_COMMAND] |= 1;   // (busy until the next read)
	}

	// ---- the registers -----------------------------------------------------------------------------------------------
	int eff(int off) const { off &= 7; return off == 7 ? 7 : off + 8 * (reg[B0_BANK] & 7); }
	uint16_t read(int off, uint16_t m)
	{
		const int o = eff(off);
		uint16_t r = reg[o];
		switch (o)
		{
		case B2_MMU_COMMAND: reg[o] &= ~1; break;
		case B2_PNR_ARR: if (m & 0xff00) { reg[B2_INTERRUPT] &= ~EINT_ALLOC; update_irq(); } break;
		case B2_FIFO_PORTS:
			r = uint16_t((completed_tx.empty() ? 0x80 : completed_tx.curr()) | ((completed_rx.empty() ? 0x80 : completed_rx.curr()) << 8));
			break;
		case B2_DATA_0: case B2_DATA_1:
		{
			int addr = reg[B2_POINTER] & 0x7ff;
			const uint8_t *b = &mem[size_t((reg[B2_POINTER] & 0x8000) ? completed_rx.curr() : (reg[B2_PNR_ARR] & 0x1f) % kBuffers) * kBufferSize];
			r = 0;
			if (m & 0x00ff) r = b[addr++ % kBufferSize];
			if (m & 0xff00) r |= uint16_t(b[addr++ % kBufferSize] << 8);
			if (reg[B2_POINTER] & 0x4000) reg[B2_POINTER] = uint16_t((reg[B2_POINTER] & ~0x7ff) | (addr & 0x7ff));
			break;
		}
		default: break;
		}
		return r;
	}
	void write(int off, uint16_t data, uint16_t m)
	{
		const int o = eff(off);
		const uint16_t old = reg[o];
		const uint16_t wm = m & mask[o];
		reg[o] = uint16_t((reg[o] & ~wm) | (data & wm));
		switch (o)
		{
		case B0_TCR:
			if ((data & TXENA) && (reg[B0_EPH_STATUS] & (LOST_CARR | SQET | LATCOL | E16COL)))
			{
				reg[B0_EPH_STATUS] &= ~(LOST_CARR | SQET | LATCOL | E16COL);
				reg[B2_INTERRUPT] &= ~EINT_EPH;
				update_irq();
			}
			break;
		case B0_RCR:
			if (data & SOFT_RST) reset();
			if ((old & RXEN) && !(reg[o] & RXEN)) completed_rx.clear();
			if (data & RXEN) reg[B0_EPH_STATUS] |= LINK_OK;
			break;
		case B1_CONTROL:
			if ((old & LE_ENABLE) && !(reg[o] & LE_ENABLE)) { reg[B2_INTERRUPT] &= ~EINT_EPH; update_irq(); }
			break;
		case B2_MMU_COMMAND: command(data); break;
		case B2_DATA_0: case B2_DATA_1:
		{
			int addr = reg[B2_POINTER] & 0x7ff;
			uint8_t *b = &mem[size_t((reg[B2_POINTER] & 0x8000) ? completed_rx.curr() : (reg[B2_PNR_ARR] & 0x1f) % kBuffers) * kBufferSize];
			if (m & 0x00ff) b[addr++ % kBufferSize] = uint8_t(data);
			if (m & 0xff00) b[addr++ % kBufferSize] = uint8_t(data >> 8);
			if (reg[B2_POINTER] & 0x4000) reg[B2_POINTER] = uint16_t((reg[B2_POINTER] & ~0x7ff) | (addr & 0x7ff));
			break;
		}
		case B2_INTERRUPT:
			if ((old & data & EINT_TX) && !completed_tx.empty()) completed_tx.pop();
			reg[B2_INTERRUPT] &= ~(data & (EINT_ERCV | EINT_RX_OVRN | EINT_TX_EMPTY | EINT_TX));
			update_irq();
			break;
		default: break;
		}
	}
};
} // namespace

struct SeattleSmc { Smc91c94 chip; };

Seattle::Seattle()
	: m_ram(0x800000, 0), m_update(0x100000, 0xff), m_cmos(0x8000, 0xffffffffu),
	  m_frame(size_t(FRAME_STRIDE) * 1024, 0)
{
	m_sched = std::make_unique<msched::scheduler>();
	m_cpu = std::make_unique<mips::Mips3>();
	m_cpu->clock = SYSTEM_CLOCK * 3;
	m_cpu->system_clock = SYSTEM_CLOCK;
	m_cpu->icache_size = m_cpu->dcache_size = 16384;
	// MAME's device tree order: the main CPU first, then the sound board's ADSP (added in load)
	m_exec = &m_sched->add_device(m_cpu->clock, 1);
	m_cpu->attach(*m_sched, *m_exec);
	m_cpu->bus.read32 = [this](uint32_t a, uint32_t m) { return bus_read(a, m); };
	m_cpu->bus.write32 = [this](uint32_t a, uint32_t d, uint32_t m) { bus_write(a, d, m); };
	m_cpu->lean_write = [](void *self, uint32_t a, uint32_t d, uint32_t m) { 
		Seattle &s = *static_cast<Seattle *>(self);
		if (const uint32_t off = a - s.m_vd_window; off < 0x1000000u)
		{
			if (voodoo_thread_port *p = s.m_vd_port; p && m == 0xffffffffu && p->post(off >> 2, d)) return;
			s.m_voodoo->write(off >> 2, d, m);
			return;
		}
		s.bus_write(a, d, m);
	};
	m_cpu->lean_write_ctx = this;

	// GT64010 timers and DMA
	for (int i = 0; i < 4; i++)
		m_gt_timer[i].timer = m_sched->timer_alloc([this](int32_t which) { gt_timer_cb(which); });
	m_dma_timer = m_sched->timer_alloc([this](int32_t) { gt_perform_dma(); });

	// the PIC2's time-write window
	m_pic_time_timer = m_sched->timer_alloc([this](int32_t) { m_pic_time_just_written = false; });
	std::memset(m_pic_nvram, 0xff, sizeof(m_pic_nvram));

	// the Voodoo 1: fbmem 2 MB, TMU 4 MB, status_cycles 1000
	m_voodoo = std::make_unique<voodoo1_device>(2, 4, 0);
	m_voodoo->set_scheduler(m_sched.get(), m_exec);
	m_voodoo->set_status_cycles(1000);
	// A read of vRetrace (the beam's line) takes its time on the board: R5000, GT-64010, PCI, the Voodoo - about 0.7 us
	// here. MAME counts 2 cycles. With those, California Speed's service mode hung: its wait for the line (0x800A6A58)
	// reads the line twice and goes on only when the two differ past line 388. A loop of 10 cycles and a line of exactly
	// 600 loops put every change of line between the loops, never between the two reads, until an interrupt moved the
	// phase: 20 s of grey and more (forever with some saves; MAME the same, 9 s with its own save). (18 Dec 2026)
	m_voodoo->set_vretrace_cycles(100);
	m_voodoo->set_screen_defaults(640, 480, 57);
	m_voodoo->vblank_cb = [this](int s) { vblank_assert(s); };
	m_voodoo->stall_cb = [this](int s) { pci_stall(s); };
	m_voodoo->frame_cb = [this]() {
		int w = 0, h = 0;
		if (!m_voodoo->picture()) m_shown = true;
		else if (m_voodoo->screen_update(m_frame.data(), FRAME_STRIDE, w, h))
		{
			m_frame_w = std::min(w, FRAME_STRIDE);
			m_frame_h = std::min(h, 1024);
			m_shown = true;
		}
		m_frames++;
		m_frame_done = true;
	};
	m_voodoo->device_start();

	// the IDE controller
	m_ide = std::make_unique<PciIde>(*m_sched);
	m_ide->irq_cb = [this](int s) { if (trace_io) std::fprintf(stderr, "IDEIRQ %d t=%.6f\n", s, m_sched->time().as_double()); set_irq(IDE_IRQ_NUM, s); };
	m_ide->dma_read32 = [this](uint32_t a) { return pci_mem_read(a & ~3u, 0xffffffffu); };
	m_ide->dma_write32 = [this](uint32_t a, uint32_t d, uint32_t m) { pci_mem_write(a & ~3u, d, m); };

	m_smc = std::make_unique<SeattleSmc>();
	m_smc->chip.start();
	m_smc->chip.irq_cb = [this](int st) { m_ethernet_irq_state = uint8_t(st); update_widget_irq(); };   // (ethernet_interrupt)
	m_smc->chip.send_cb = [this](const uint8_t *f, int n) { ether_send(f, n); };
	m_smc->chip.tx_timer = m_sched->timer_alloc([this](int32_t) { m_smc->chip.tx_poll(); });
	m_smc->chip.done_timer = m_sched->timer_alloc([this](int32_t) { m_smc->chip.send_complete(); });
	// the cable: what has come from the other cabinets goes into the chip every millisecond of the game's time
	m_link_timer = m_sched->timer_alloc([this](int32_t) { ether_poll(); });
	m_link_timer->adjust(msched::attotime::from_msec(1), 0, msched::attotime::from_msec(1));
}

Seattle::~Seattle() { m_snd_ring.reset(); }   // (before the board it runs)

// ---- loading ---------------------------------------------------------------------------------------------------------

namespace {
// the entries of the game's functions the PC version changes (2.1a) and their first words
constexpr uint32_t kSetProjection = 0x80024A10, kSetProjectionWord = 0x460C6180;   // add.s f6,f12,f12
constexpr uint32_t kDrawCar = 0x8004F214, kDrawCarWord = 0x3C028049;               // lui v0,$8049
constexpr uint32_t kDrawCarEnd = 0x80050EC8;                                         // its way out
// the network's messages not yet answered (0x800750A0, the time now in v0, the message's entry at 0x807463F8 + s3)
constexpr uint32_t kNetRetry = 0x800750A0, kNetRetryWord = 0x3C048074;
// the end of the routine that takes a car's pose for the picture (Seattle::full_rate)
constexpr uint32_t kCarPose = 0x80016508, kCarPoseWord = 0x0C00443A;               // jal $800110e8
// the 3D view's corners (Seattle::full_rate): the two object loops, a block before each rounds (the register that holds
// the rounding's 1048576.0), and the returns of the clipper's five sides from the routine that makes a new corner
constexpr uint32_t kCorners1 = 0x8004E6E4, kCorners1Word = 0x4608A9C3;             // div.s f7,f21,f8
constexpr uint32_t kCorners2 = 0x8004E94C, kCorners2Word = 0x8E920000;             // lw s2,(s4)
constexpr uint32_t kClipped[5] = { 0x80051D30, 0x80051F20, 0x80052108, 0x800522D8, 0x800524A8 };
constexpr uint32_t kClippedWord = 0x8E030014;                                      // lw v1,$14(s0)
// the triangle routine (800CD460), before it compares twice the area (f5) with 1.0: the corners in the order it wants
// them, and the other way round (there f5 is still to be negated)
constexpr uint32_t kTriArea = 0x800CD560, kTriAreaWord = 0x3C013F80;               // lui at,$3f80
constexpr uint32_t kTriAreaNeg = 0x800CD55C, kTriAreaNegWord = 0x46002947;         // neg.s f5,f5
// the copy routine's loop of eight bytes a turn (Seattle::fast_copy)
constexpr uint32_t kCopyLoop = 0x8007FFFC;
constexpr uint32_t kCopyLoopWords[6] = {
	0x2508FFFF,   // addiu t0,t0,-1
	0xDCA90000,   // ld t1,0(a1)
	0x24A50008,   // addiu a1,a1,8
	0xFC890000,   // sd t1,0(a0)
	0x1D00FFFB,   // bgtz t0,8007FFFC
	0x24840008,   // addiu a0,a0,8
};
}

bool Seattle::load(const std::string &zip_path, const std::string &chd_path, const std::string &version, std::string &err)
{
	const CalspeedSet *set = nullptr;
	for (const CalspeedSet &s : kSets)
		if (version == s.version) set = &s;
	if (!set) { err = "unknown California Speed version " + version; return false; }

	mz_zip_archive z{};
	if (!mz_zip_reader_init_file(&z, zip_path.c_str(), 0)) { err = "cannot open " + zip_path; return false; }
	std::vector<uint8_t> rom;
	bool ok = true;
	if (!zip_entry(z, set->boot, rom) || rom.size() != 0x80000) { err = std::string("missing in the ROM set: ") + set->boot; ok = false; }
	else m_rom = rom;
	if (ok && !zip_entry(z, "sound102.u95", rom)) { err = "missing in the ROM set: sound102.u95"; ok = false; }
	mz_zip_reader_end(&z);
	if (!ok) return false;

	// ROM_REGION16_LE 0x10000 "dcs", ROM_LOAD16_BYTE: the 32 KB file's bytes in the low halves of the words (the rest 0)
	m_dcs_rom.assign(0x10000 / 2, 0);
	for (size_t i = 0; i < rom.size() && i < m_dcs_rom.size(); i++) m_dcs_rom[i] = rom[i];

	m_chd = std::make_unique<ChdReader>();
	if (!m_chd->open(chd_path, err)) { err = "cannot open the disk image " + chd_path + ": " + err; return false; }
	if (!m_ide->attach_disk(m_chd.get(), err)) return false;
	m_version = version;

	// DCS2_AUDIO_2115, 2 MB DRAM, polling offset 0x39c0
	m_dcs = std::make_unique<Dcs2>(m_dcs_rom.data(), m_dcs_rom.size(), Dcs2::Variant::Ram2115);
	m_dcs->polling_offset = 0x39c0;
	m_dcs->fifo_watchdog = true;
	if (sound_split)
	{
		m_snd_sched = std::make_unique<msched::scheduler>();
		m_dcs->attach(*m_snd_sched, *m_exec);
		m_dcs->host_apart();
		m_snd_stop = m_snd_sched->timer_alloc([this](int32_t) {
			const uint32_t d = m_snd_item.data;
			switch (m_snd_item.kind)
			{
			case SND_STEP: break;
			case SND_RESET: m_dcs->reset_w(int(d)); break;
			case SND_DATA: m_dcs->data_w(uint16_t(d)); break;
			case SND_READ: m_dcs->data_r(); break;
			case SND_ACK: m_dcs->ack_w(); break;
			case SND_FIFO: m_snd_board_put++; m_fifo[m_fifo_in++ % FIFO_SIZE] = uint16_t(d); m_fifo_bytes++; m_dcs->fifo_notify(int(m_fifo_bytes), FIFO_SIZE); break;
			case SND_FIFO_RESET: m_fifo_in = m_fifo_out = m_fifo_bytes = 0; m_force_fifo_full = 0; m_snd_board_taken = m_snd_board_put; break;
			default: break;
			}
			m_snd_stopped = true;
		});
		m_snd_timer = m_sched->timer_alloc([this](int32_t) { snd_step(); });
		m_snd_timer->adjust(msched::attotime::from_usec(kSoundStep), 0, msched::attotime::from_usec(kSoundStep));
		if (sound_split == 2) m_snd_ring = std::make_unique<RingWorker<SndItem>>(1u << 12, sound_core, [this](const SndItem &it) { snd_run(it); }, 32, 2000000);
	}
	else
	m_dcs->attach(*m_sched, *m_exec);
	m_dcs->on_audio = [this](const int16_t *s, int n, double rate) { if (on_audio) on_audio(s, n, rate); };
	m_dcs->on_output_full = [this](int s) { if (sound_split) { if (s) m_snd_board_irq |= 0x0040; else m_snd_board_irq &= ~0x0040; return; } if (s) m_io_sound_irq |= 0x0040; else m_io_sound_irq &= ~0x0040; ioasic_update_irq(); };
	m_dcs->on_input_empty = [this](int s) { if (sound_split) { if (s) m_snd_board_irq |= 0x0080; else m_snd_board_irq &= ~0x0080; return; } if (s) m_io_sound_irq |= 0x0080; else m_io_sound_irq &= ~0x0080; ioasic_update_irq(); };
	m_dcs->fifo_status_r = [this]() {
		uint16_t r = ioasic_fifo_status(m_fifo_bytes);
		// MAME's kludge: the DCS reads the status within 16 instructions of the read that emptied the FIFO
		if (m_fifo_force_empty_pc)
		{
			const uint32_t pc = m_dcs->cpu_debug().pc();
			if (pc >= m_fifo_force_empty_pc && pc < m_fifo_force_empty_pc + 0x10) { m_fifo_force_empty_pc = 0; r |= 0x08; }
		}
		return r;
	};
	m_dcs->fifo_data_r = [this]() { return ioasic_fifo_r(); };

	// init_calspeed: the speedups
	m_cpu->add_hotspot(0x80032534, 0x02221024, 250);
	m_cpu->add_hotspot(0x800B1BE4, 0x8E110014, 250);
	// the PC version's changes (seattle.h): at the entries of set_projection and draw_car. Each checks the game's word
	// there and does nothing while its setting is off, so the cabinet's program runs unchanged.
	m_cpu->add_pc_hook(kSetProjection, [this](mips::Mips3 &) { hook_set_projection(); });
	m_cpu->add_pc_hook(kDrawCar, [this](mips::Mips3 &) { hook_draw_car(); });
	m_cpu->add_pc_hook(kNetRetry, [this](mips::Mips3 &) { if (link.active() && ram32(kNetRetry) == kNetRetryWord) hook_net_retry(); });
	m_cpu->add_pc_hook(kDrawCarEnd, [this](mips::Mips3 &) { m_car_drawn = false; });
	m_cpu->add_pc_hook(kCopyLoop, [this](mips::Mips3 &) { hook_copy_loop(); });
	m_cpu->add_pc_hook(kTriArea, [this](mips::Mips3 &) { if (no_lod && ram32(kTriArea) == kTriAreaWord) hook_small_triangle(1.0f); }, true);
	m_cpu->add_pc_hook(kTriAreaNeg, [this](mips::Mips3 &) { if (no_lod && ram32(kTriAreaNeg) == kTriAreaNegWord) hook_small_triangle(-1.0f); }, true);
	m_cpu->add_pc_hook(kCarPose, [this](mips::Mips3 &) { hook_car_pose(); }, true);
	m_cpu->add_pc_hook(kCorners1, [this](mips::Mips3 &) { if (ram32(kCorners1) == kCorners1Word) hook_fine_corners(12); }, true);
	m_cpu->add_pc_hook(kCorners2, [this](mips::Mips3 &) { if (ram32(kCorners2) == kCorners2Word) hook_fine_corners(22); }, true);
	for (uint32_t at : kClipped)
		m_cpu->add_pc_hook(at, [this, at](mips::Mips3 &) { if (ram32(at) == kClippedWord) hook_fine_clipped(); }, true);
	return true;
}

// ---- reset -------------------------------------------------------------------------------------------------------------

void Seattle::reset()
{
	m_lod_dist.clear();
	m_car_moves.clear();
	// the devices in MAME's order: CPU, GT64010, IDE, Voodoo, DCS, I/O ASIC; then the driver's machine_reset
	m_exec->reset();

	// gt64xxx_device::device_reset
	std::fill(std::begin(m_reg), std::end(m_reg), 0u);
	m_reg[GREG_CPU_CONFIG] = 1 << 12;   // (little endian)
	m_reg[GREG_R1_0_LO] = 0x0; m_reg[GREG_R1_0_HI] = 0x7; m_reg[GREG_R3_2_LO] = 0x8; m_reg[GREG_R3_2_HI] = 0xf;
	m_reg[GREG_CS_2_0_LO] = 0xe0; m_reg[GREG_CS_2_0_HI] = 0x70; m_reg[GREG_CS_3_BOOT_LO] = 0xf8; m_reg[GREG_CS_3_BOOT_HI] = 0x7f;
	m_reg[GREG_PCI_IO_LO] = 0x80; m_reg[GREG_PCI_IO_HI] = 0xf; m_reg[GREG_PCI_MEM0_LO] = 0x90; m_reg[GREG_PCI_MEM0_HI] = 0x1f;
	m_reg[GREG_INTERNAL_SPACE] = 0xa0; m_reg[GREG_PCI_MEM1_LO] = 0x790; m_reg[GREG_PCI_MEM1_HI] = 0x1f;
	m_reg[GREG_RAS0_LO] = 0x0; m_reg[GREG_RAS0_HI] = 0x7; m_reg[GREG_RAS1_LO] = 0x8; m_reg[GREG_RAS1_HI] = 0xf;
	m_reg[GREG_RAS2_LO] = 0x10; m_reg[GREG_RAS2_HI] = 0x17; m_reg[GREG_RAS3_LO] = 0x18; m_reg[GREG_RAS3_HI] = 0x1f;
	m_reg[GREG_CS0_LO] = 0xc0; m_reg[GREG_CS0_HI] = 0xc7; m_reg[GREG_CS1_LO] = 0xc8; m_reg[GREG_CS1_HI] = 0xcf;
	m_reg[GREG_CS2_LO] = 0xd0; m_reg[GREG_CS2_HI] = 0xdf; m_reg[GREG_CS3_LO] = 0xf0; m_reg[GREG_CS3_HI] = 0xfb;
	m_reg[GREG_CSBOOT_LO] = 0xfc; m_reg[GREG_CSBOOT_HI] = 0xff;
	m_reg[GREG_PCI_COMMAND] = 1;
	m_irq_pending = 0; m_irq_state = 0; m_pci_stall_state = 0; m_retry_count = 0; m_pci_cpu_stalled = 0; m_stall_writes.clear();
	for (GtTimer &t : m_gt_timer) { t.count = 0; t.active = 0; t.timer->adjust(msched::attotime::never); }
	m_dma_active = 0; m_dma_timer->adjust(msched::attotime::never); m_last_dma = 0;
	m_config_address = 0;
	map_cpu_space();

	// PCI devices: pci_device::device_reset leaves the config registers; the Voodoo's pcictrl cleared
	m_gt_pci.command = 0; m_gt_pci.command_mask = 0x01bf;
	m_vd_pci.command = 0; m_vd_pci.command_mask = 2; m_vd_pci.intr_line = 5; m_vd_pci.intr_pin = 1;
	m_vd_bar0 = 0xff000000;
	std::memset(m_vd_pcictrl, 0, sizeof(m_vd_pcictrl));
	m_ide->reset();
	m_voodoo->device_reset();

	// the I/O ASIC: device_start's ioasic_reset, SOUNDCTL 1, fifo reset; the PIC's serial number (device_reset)
	std::memset(m_io_reg, 0, sizeof(m_io_reg));
	ioasic_reset();
	m_io_reg[IOASIC_SOUNDCTL] = 0x0001;
	ioasic_fifo_reset(1);
	pic_generate_serial();
	m_pic_latch = 0; m_pic_state = 0; m_pic_index = 0; m_pic_total = 0; m_pic_time_just_written = false;

	// seattle_state::machine_reset
	m_vblank_state = 0; m_vblank_irq_num = 0; m_interrupt_config = 0; m_interrupt_enable = 0;
	m_wheel_force = 0; m_wheel_offset = 0; m_wheel_calibrated = false;
	if (sound_split) { snd_post(SND_RESET, 0); snd_post(SND_RESET, 1); snd_catch_up(); }
	else if (m_dcs) { m_dcs->reset_w(0); m_dcs->reset_w(1); }
	m_widget_ethernet_addr = 0; m_widget_irq_mask = 0;   // widget_reset (the IRQ number stays)
	m_link_rx.clear(); m_link_partial.clear(); m_link_answer.clear();
	m_start_button = StartButton::Free; m_start_given = 0;
	m_smc->chip.reset();
	m_frame_done = false;
}

std::string Seattle::stopped_reason() const
{
	if (!m_cpu->stopped_reason.empty()) return m_cpu->stopped_reason;
	// (the sound program, static and strict: a block its module lacks stops the ADSP-2115 there)
	if (m_dcs && m_dcs->cpu_debug().recomp_stopped)
	{
		char b[96];
		std::snprintf(b, sizeof(b), "the sound program's code at %04X has no block in the module", m_dcs->cpu_debug().recomp_stop_pc);
		return b;
	}
	return {};
}

std::string Seattle::debug_state() const
{
	char b[512];
	std::snprintf(b, sizeof(b), "pci stall %d, stalled writes %zu, cpu suspended(trigger) %d, gt cause %08X mask %08X, irq lines %d%d%d%d%d%d, "
		"int enable %08X config %08X vblank num %d latch %d, ioasic intctl %04X intstat %04X shuffle %d, dma active %d, voodoo writes reg/lfb/tex %llu/%llu/%llu",
		m_pci_stall_state, m_stall_writes.size(), m_exec->suspended(SUSPEND_REASON_TRIGGER) ? 1 : 0, m_reg[GREG_INTR_CAUSE], m_reg[GREG_CPU_MASK],
		m_exec->input_state(0), m_exec->input_state(1), m_exec->input_state(2), m_exec->input_state(3), m_exec->input_state(4), m_exec->input_state(5),
		m_interrupt_enable, m_interrupt_config, m_vblank_irq_num, m_vblank_latch, m_io_reg[IOASIC_INTCTL], m_io_reg[IOASIC_INTSTAT],
		m_io_shuffle_active ? 1 : 0, m_dma_active, (unsigned long long)m_vd_writes[0], (unsigned long long)m_vd_writes[1], (unsigned long long)(m_vd_writes[2] + m_vd_writes[3]));
	std::string r = b;
	std::snprintf(b, sizeof(b), "; timer control %08X, timers", m_reg[GREG_TIMER_CONTROL]);
	r += b;
	for (int i = 0; i < 4; i++)
	{
		std::snprintf(b, sizeof(b), " [%d: reg %08X count %08X active %d en %d]", i, m_reg[GREG_TIMER0_COUNT + i], m_gt_timer[i].count, m_gt_timer[i].active, m_gt_timer[i].timer->enabled() ? 1 : 0);
		r += b;
	}
	if (m_dcs)
	{
		std::snprintf(b, sizeof(b), "; dcs writes %llu hle %llu outputs %llu halted %d pc %04X",
			(unsigned long long)m_dcs->stat_writes, (unsigned long long)m_dcs->stat_hle_words, (unsigned long long)m_dcs->stat_output_writes,
			m_dcs->halted() ? 1 : 0, m_dcs->cpu_debug().pc());
		r += b;
	}
	std::snprintf(b, sizeof(b), "; CPU irq taken? Count %08X Compare %08X", uint32_t(m_cpu->cpr0[9]), uint32_t(m_cpu->cpr0[11]));
	r += b;
	return r;
}

double Seattle::refresh_hz() const { return m_voodoo->screen_timing().refresh_hz; }

// ---- running -------------------------------------------------------------------------------------------------------------

bool Seattle::run_frame()
{
	m_vd_port = m_voodoo->thread_port();
	// the board's speed while a race runs: four times for a picture every frame, else twice with a change on (seattle.h
	// full_rate, auto_overclock, racing)
	const bool race = enhancements_supported() && racing();
	m_cpu->overclock_q4 = race && full_rate ? 16 : race && auto_overclock && (no_lod || m_wide_columns > 0) ? 8 : 4;
	// and the Voodoo with it: the margins' pixels take none of its time (1 pixel a clock: at 21:9 a picture's pixels alone
	// took longer than a frame, and one race picture in seven stayed three frames instead of two)
	m_voodoo->set_pixel_time(512, m_cpu->overclock_q4 > 4 ? 512 + 2 * uint32_t(m_wide_columns) : 512);
	// (a picture every frame, full_rate: the Voodoo as much faster as the CPU)
	m_voodoo->set_work_time(1, m_cpu->overclock_q4 == 16 ? 4 : 1);
	m_cpu->hooks_idle = !no_lod && m_cpu->overclock_q4 != 16;   // (the hooks that are for those two alone)
	m_frame_done = false;
	const msched::attotime limit = m_sched->time() + msched::attotime::from_msec(250);
	while (!m_frame_done && m_cpu->stopped_reason.empty())
	{
		m_sched->timeslice();
		if (m_sched->time() > limit) break;   // (the Voodoo's video timing not programmed yet: no VBLANK)
	}
	if (m_frame_done) outputs.wheel_force = m_wheel_force;
	return m_shown;
}

void Seattle::set_irq(int line, int state)
{
	m_exec->set_input_line(line, state ? msched::ASSERT : msched::CLEAR);
}

uint32_t Seattle::peek32(uint32_t pa)
{
	if (pa < m_ram.size()) { uint32_t v; std::memcpy(&v, &m_ram[pa], 4); return v; }
	if (pa >= 0x1fc00000 && pa < 0x1fc00000 + m_rom.size()) { uint32_t v; std::memcpy(&v, &m_rom[pa - 0x1fc00000], 4); return v; }
	return 0;
}

std::vector<uint8_t> Seattle::cmos_image() const
{
	std::vector<uint8_t> d(m_cmos.size() * 4);
	std::memcpy(d.data(), m_cmos.data(), d.size());
	return d;
}

void Seattle::set_cmos_image(const std::vector<uint8_t> &d)
{
	if (d.size() == m_cmos.size() * 4) std::memcpy(m_cmos.data(), d.data(), d.size());
}

// ---- the PC version's changes to the game (seattle.h) ------------------------------------------------------------------

uint32_t Seattle::ram32(uint32_t va) const
{
	const uint32_t pa = va & 0x1fffffffu;
	if (pa + 4 > m_ram.size()) return 0;
	uint32_t v; std::memcpy(&v, &m_ram[pa], 4); return v;
}

void Seattle::set_ram32(uint32_t va, uint32_t v)
{
	const uint32_t pa = va & 0x1fffffffu;
	if (pa + 4 > m_ram.size()) return;
	std::memcpy(&m_ram[pa], &v, 4);
	m_cpu->host_wrote(pa);
}

namespace {
float f_of(uint32_t w) { float f; std::memcpy(&f, &w, 4); return f; }
uint32_t w_of(float f) { uint32_t w; std::memcpy(&w, &f, 4); return w; }
}

bool Seattle::enhancements_supported()
{
	return ram32(kSetProjection) == kSetProjectionWord && ram32(kDrawCar) == kDrawCarWord;
}

void Seattle::hook_set_projection()
{
	if (m_wide_columns <= 0 || ram32(kSetProjection) != kSetProjectionWord) return;
	mips::Mips3 &c = *m_cpu;
	// f12: the horizontal slope; a3: the x offset (float bits); 20(sp): the width (float). Only the game's 512 wide 3D view.
	const uint32_t sp = uint32_t(c.r[29]);
	const float width = f_of(ram32(sp + 20));
	if (!(width > 500.0f && width < 520.0f)) return;
	const float a = (width + 2.0f * float(m_wide_columns)) / width;
	uint32_t f12 = uint32_t(c.cpr1[12]);
	f12 = w_of(f_of(f12) * a);
	c.cpr1[12] = (c.cpr1[12] & 0xffffffff00000000ull) | f12;
	c.r[7] = int64_t(int32_t(w_of(f_of(uint32_t(c.r[7])) - float(m_wide_columns))));
	set_ram32(sp + 20, w_of(width * a));
}

// Before a turn of the copy loop (the run loop is about to run the block at kCopyLoop: cycles are left, nothing waits).
// t0 turns are to come. Each is a block of six cycles that touches memory only; the run loop would start the next one
// as long as the count has not gone below zero, so that many turns - but the last, which stays the game's - are done
// here: the bytes in the loop's order, t0, a0, a1 and t1 as after them, their cycles off the count as the blocks' ends
// take them (Mips3::block_end: at q4 quarters of the clock a block of n cycles costs 4n of the count's q4-ths).
void Seattle::hook_copy_loop()
{
	if (!fast_copy) return;
	mips::Mips3 &c = *m_cpu;
	const int64_t turns = int64_t(c.r[8]);
	if (turns < 2 || turns > 0x1000000 || !c.vr || !c.vw) return;
	for (int i = 0; i < 6; i++)
		if (ram32(kCopyLoop + 4 * uint32_t(i)) != kCopyLoopWords[i]) return;
	const int q = c.overclock_q4 > 4 ? c.overclock_q4 : 4;
	int64_t count = int64_t(c.icount) * q + (q > 4 ? c.oc_rest : 0);
	if (count < 0) return;
	const uint64_t want = uint64_t(std::min<int64_t>(turns - 1, count / 24));
	uint32_t src = uint32_t(c.r[5]), dst = uint32_t(c.r[4]);
	if ((src | dst) & 7) return;
	uint64_t done = 0, last = c.r[9];
	while (done < want)
	{
		const uintptr_t hs = c.vr[src >> 12], hd = c.vw[dst >> 12];
		if (!hs || !hd) break;
		const uint64_t n = std::min<uint64_t>({ want - done, (0x1000u - (src & 0xfff)) / 8, (0x1000u - (dst & 0xfff)) / 8 });
		const uint8_t *s = reinterpret_cast<const uint8_t *>(hs + src);
		uint8_t *d = reinterpret_cast<uint8_t *>(hd + dst);
		if (s + 8 * n <= d || d + 8 * n <= s) std::memcpy(d, s, size_t(8 * n));
		else
			for (uint64_t i = 0; i < n; i++) { uint64_t v; std::memcpy(&v, s + 8 * i, 8); std::memcpy(d + 8 * i, &v, 8); }
		std::memcpy(&last, d + 8 * (n - 1), 8);
		src += uint32_t(8 * n); dst += uint32_t(8 * n);
		done += n;
	}
	if (!done) return;
	c.r[8] = uint64_t(int64_t(int32_t(uint32_t(c.r[8]) - uint32_t(done))));
	c.r[5] = uint64_t(int64_t(int32_t(src)));
	c.r[4] = uint64_t(int64_t(int32_t(dst)));
	c.r[9] = last;
	count -= 24 * int64_t(done);
	c.icount = int(count / q);
	if (q > 4) c.oc_rest = int(count % q);
	c.blocks_run += done;
}

void Seattle::hook_draw_car()
{
	if (ram32(kDrawCar) != kDrawCarWord) return;
	m_car_drawn = true;
	const uint32_t car = uint32_t(m_cpu->r[4]);
	if ((car & 0xff800000u) != 0x80000000u) return;
	const uint32_t at = car + 0x7c;   // the first level's distance
	const uint32_t endless = w_of(1.0e30f);
	auto it = m_lod_dist.find(car);
	if (no_lod)
	{
		const uint32_t cur = ram32(at);
		if (cur != endless) { m_lod_dist[car] = cur; set_ram32(at, endless); }
	}
	else if (it != m_lod_dist.end())
	{
		if (ram32(at) == endless) set_ram32(at, it->second);
		m_lod_dist.erase(it);
	}
}

// The game leaves out every triangle of half a pixel and less (and those seen from behind, whose area is negative). Its own
// distant models are made for that; with no_lod a car keeps a near model of some 150 triangles, which fell away one by
// one with the distance until only its shadow was left. Here the small ones pass (f5 is not used after the comparison).
void Seattle::hook_small_triangle(float sign)
{
	if (!m_car_drawn) return;
	uint64_t &f = m_cpu->cpr1[5];
	const float area2 = f_of(uint32_t(f)) * sign;
	if (area2 > 1.0f / 256.0f && area2 <= 1.0f) f = (f & 0xffffffff00000000ull) | w_of(2.0f * sign);
}

// The game sends a message again when its answer is 20 ms late and after eleven times takes the cabinet that did not
// answer out of the race: a third of a second, enough for its cable. Over the internet an answer may take longer (and the
// transport loses none): from the fourth time on the game waits a quarter of a second each, about two seconds in all.
// The entry: +0 the cabinets still to answer, +4 the time of the last sending (75 MHz), +C how often it was sent.
void Seattle::hook_net_retry()
{
	const uint32_t entry = 0x807463f8u + uint32_t(m_cpu->r[19]);
	const uint32_t sent = ram32(entry + 4), since = uint32_t(m_cpu->r[2]) - sent;
	if (ram32(entry + 0xc) >= 3 && since < 75000000u / 4) m_cpu->r[2] = uint64_t(int64_t(int32_t(sent)));
}

// The end of 80016228, which takes a car's pose for the next picture (s0 the car, s5 the copy at car + 66C: the matrix at
// +20, the angles at +50, the position at +68, the four wheels' from +94, 14 apart). The position is already carried on
// from the car's last move to now, by the speed at car + 450; here the orientation is, by the part of the turn between the
// car's last two moves that belongs to the time since, and the same is done for the place of a car in the air (state 2 at
// car + 520), where the game leaves the speed at car + 450 as it was on the road.
void Seattle::hook_car_pose()
{
	if (m_cpu->overclock_q4 != 16 || ram32(kCarPose) != kCarPoseWord) return;
	const uint32_t car = uint32_t(m_cpu->r[16]), copy = uint32_t(m_cpu->r[21]);
	const uint32_t moved = ram32(car + 0x660);
	CarMoves &t = m_car_moves[car];
	if (moved != t.time)
	{
		t.step = moved - t.time;
		t.time = moved;
		std::memcpy(t.before, t.now, sizeof(t.now));
		std::memcpy(t.was, t.at, sizeof(t.at));
		for (uint32_t i = 0; i < 9; i++) t.now[i] = f_of(ram32(car + 0x4bc + 4 * i));
		for (uint32_t i = 0; i < 3; i++) t.at[i] = f_of(ram32(car + 0x1e4 + 4 * i));
	}
	// (the player's car moves every frame: its time is this frame's. The count runs at 75 MHz)
	const int32_t behind = int32_t(ram32(ram32(0x80491740) + 0x660) - moved);
	if (car == ram32(0x80491740) || behind < 0 || t.step == 0 || t.step > 75000000u / 10) return;
	// the time the game carried the position on by (a little more than since the last move: up to this moment)
	double since = double(behind) / 75000000.0, speed2 = 0, along = 0;
	for (uint32_t i = 0; i < 3; i++)
	{
		const double v = f_of(ram32(car + 0x450 + 4 * i));
		speed2 += v * v;
		along += v * (double(f_of(ram32(copy + 0x68 + 4 * i))) - double(t.at[i]));
	}
	if (speed2 > 100.0) since = std::clamp(along / speed2, since, since + 0.016);
	const double part = std::min(1.5, since * 75000000.0 / double(t.step));
	if (ram32(car + 0x520) == 2)
	{
		float go[3];
		for (int i = 0; i < 3; i++) go[i] = (t.at[i] - t.was[i]) * float(part);
		if (go[0] * go[0] + go[1] * go[1] + go[2] * go[2] < 100.0f * 100.0f)   // (else set down somewhere else)
			for (uint32_t i = 0; i < 3; i++)
			{
				set_ram32(copy + 0x68 + 4 * i, w_of(t.at[i] + go[i]));
				for (uint32_t w = 0; w < 4; w++)
					set_ram32(copy + 0x94 + 0x14 * w + 4 * i, w_of(f_of(ram32(car + 0x214 + 0x40 * w + 4 * i)) + go[i]));
			}
	}
	// the turn between the two moves: now = d * before
	double d[3][3];
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
		{
			d[i][j] = 0;
			for (int k = 0; k < 3; k++) d[i][j] += double(t.now[3 * i + k]) * double(t.before[3 * j + k]);
		}
	const double c = std::clamp((d[0][0] + d[1][1] + d[2][2] - 1) / 2, -1.0, 1.0), angle = std::acos(c);
	if (!(angle > 1e-5) || angle > 1.0) return;   // (nothing, or set down somewhere else)
	const double n = 2 * std::sin(angle);
	const double x = (d[2][1] - d[1][2]) / n, y = (d[0][2] - d[2][0]) / n, z = (d[1][0] - d[0][1]) / n;
	const double s = std::sin(angle * part), o = std::cos(angle * part), v = 1 - o;
	const double e[3][3] = {
		{ o + x * x * v, x * y * v - z * s, x * z * v + y * s },
		{ y * x * v + z * s, o + y * y * v, y * z * v - x * s },
		{ z * x * v - y * s, z * y * v + x * s, o + z * z * v } };
	double m[3][3];
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
		{
			m[i][j] = 0;
			for (int k = 0; k < 3; k++) m[i][j] += e[i][k] * double(t.now[3 * k + j]);
			set_ram32(copy + 0x20 + 4 * uint32_t(3 * i + j), w_of(float(m[i][j])));
		}
	// the game draws from the angles
	set_ram32(copy + 0x50, w_of(float(std::asin(std::clamp(m[2][1], -1.0, 1.0)))));
	set_ram32(copy + 0x54, w_of(float(-std::atan2(m[2][0], m[2][2]))));
	set_ram32(copy + 0x58, w_of(float(-std::atan2(m[0][1], m[1][1]))));
}

// The object loops round a corner by adding and subtracting 1048576.0 (2^20: steps of 1/8). With 8192.0 the steps are 1/1024.
void Seattle::hook_fine_corners(int reg)
{
	if (m_cpu->overclock_q4 != 16) return;
	uint64_t &f = m_cpu->cpr1[reg];
	if (uint32_t(f) == w_of(1048576.0f)) f = (f & 0xffffffff00000000ull) | w_of(8192.0f);
}

// A corner the clipper has made (a2): projected as 800517D0 does, without its rounding at the end. (Where that routine
// copied a corner, a2 is past it, at the next free one: what is written there is written over when that one is made.)
void Seattle::hook_fine_clipped()
{
	if (m_cpu->overclock_q4 != 16) return;
	const uint32_t v = uint32_t(m_cpu->r[6]);
	const float over_z = f_of(ram32(v + 0x14));
	set_ram32(v, w_of(f_of(ram32(v + 0x20)) * over_z * f_of(ram32(0x806DD550)) + f_of(ram32(0x806DD558))));
	set_ram32(v + 4, w_of(f_of(ram32(v + 0x24)) * over_z * f_of(ram32(0x806DD554)) + f_of(ram32(0x806DD55C))));
}

bool Seattle::load_nvram(const std::string &dir)
{
	bool any = false;
	auto rd = [&](const char *name, void *dst, size_t n) {
		FILE *f = std::fopen((dir + "/" + name).c_str(), "rb");
		if (!f) return;
		any = std::fread(dst, 1, n, f) == n || any;
		std::fclose(f);
	};
	rd("nvram", m_cmos.data(), m_cmos.size() * 4);
	rd("ioasic", m_pic_nvram, sizeof(m_pic_nvram));
	pciide::SectorMap disk;
	if (FILE *f = std::fopen((dir + "/disk.dif").c_str(), "rb"))
	{
		any = true;
		uint32_t lba;
		std::array<uint8_t, 512> sector;
		while (std::fread(&lba, 4, 1, f) == 1 && std::fread(sector.data(), 1, sector.size(), f) == sector.size()) disk[lba] = sector;
		std::fclose(f);
	}
	m_ide->set_written_sectors(disk);
	return any;
}

bool Seattle::save_nvram(const std::string &dir) const
{
	bool ok = true;
	auto wr = [&](const char *name, const void *src, size_t n) {
		FILE *f = std::fopen((dir + "/" + name).c_str(), "wb");
		if (!f) { ok = false; return; }
		ok = std::fwrite(src, 1, n, f) == n && ok;
		std::fclose(f);
	};
	wr("nvram", m_cmos.data(), m_cmos.size() * 4);
	wr("ioasic", m_pic_nvram, sizeof(m_pic_nvram));
	const pciide::SectorMap &disk = m_ide->written_sectors();
	const std::string dif = dir + "/disk.dif";
	if (disk.empty()) std::remove(dif.c_str());
	else if (FILE *f = std::fopen(dif.c_str(), "wb"))
	{
		for (const auto &[lba, sector] : disk)
		{
			ok = std::fwrite(&lba, 4, 1, f) == 1 && ok;
			ok = std::fwrite(sector.data(), 1, sector.size(), f) == sector.size() && ok;
		}
		std::fclose(f);
	}
	else ok = false;
	return ok;
}

// ---- the CPU's physical address space (gt64xxx_device::map_cpu_space) --------------------------------------------------

void Seattle::map_cpu_space()
{
	auto set = [](Window &w, uint32_t lo, uint32_t hi) { w.lo = lo; w.hi = hi; };
	set(m_win_regs, m_reg[GREG_INTERNAL_SPACE] << 21, (m_reg[GREG_INTERNAL_SPACE] << 21) + sizeof(m_reg) - 1);
	for (int i = 0; i < 4; i++)
	{
		const uint32_t s = sub_window_start(GREG_R1_0_LO + 0x10 / 4 * (i / 2), GREG_RAS0_LO + 0x8 / 4 * i);
		uint32_t e = sub_window_end(GREG_R1_0_LO + 0x10 / 4 * (i / 2), GREG_RAS0_LO + 0x8 / 4 * i);
		const uint32_t size = (i == 0) ? uint32_t(m_ram.size()) : 0;   // (SIMM 0 only)
		if (e >= s && size && e - s + 1 > size) e = s + size - 1;
		if (e < s || !size) set(m_win_ras[i], 1, 0); else set(m_win_ras[i], s, e);
	}
	for (int i = 0; i < 4; i++)
	{
		const uint32_t s = sub_window_start(GREG_CS_2_0_LO + 0x10 / 4 * (i / 3), GREG_CS0_LO + 0x8 / 4 * i);
		const uint32_t e = sub_window_end(GREG_CS_2_0_LO + 0x10 / 4 * (i / 3), GREG_CS0_LO + 0x8 / 4 * i);
		if (e >= s) set(m_win_cs[i], s, e); else set(m_win_cs[i], 1, 0);
	}
	auto proc = [&](Window &w, int lo) {
		const uint32_t s = proc_window_start(lo), e = proc_window_end(lo);
		if (e >= s) set(w, s, e); else set(w, 1, 0);
	};
	proc(m_win_pci_io, GREG_PCI_IO_LO);
	proc(m_win_mem0, GREG_PCI_MEM0_LO);
	proc(m_win_mem1, GREG_PCI_MEM1_LO);

	// the DMA lookup table
	for (int i = 0; i < 7; i++)
	{
		if (i < 6)
		{
			m_dma_map[i].low = m_reg[GREG_R1_0_LO + 0x10 / 4 * i] << 21;
			m_dma_map[i].high = (m_dma_map[i].low & 0xf0000000) | (m_reg[GREG_R1_0_HI + 0x10 / 4 * i] << 21) | 0x1fffff;
		}
		else
		{
			m_dma_map[i].low = m_reg[GREG_PCI_MEM1_LO] << 21;
			m_dma_map[i].high = (m_dma_map[i].low & 0xf0000000) | (m_reg[GREG_PCI_MEM1_HI] << 21) | 0x1fffff;
		}
		m_dma_map[i].space = (i == 4) ? 1 : (i == 5 || i == 6) ? 2 : 0;
	}

	// the CPU's fast pages: the boot ROM (outside every window MAME unmaps) and the RAM pages no later window covers
	m_cpu->clear_fast_maps();
	m_cpu->map_ram(0x1fc00000, uint32_t(m_rom.size()) & ~0xfffu, m_rom.data(), false);
	if (m_win_ras[0].lo <= m_win_ras[0].hi)
		for (uint32_t a = m_win_ras[0].lo; a <= m_win_ras[0].hi && a - m_win_ras[0].lo < m_ram.size(); a += 4096)
		{
			bool covered = false;
			for (const Window &w : { m_win_cs[0], m_win_cs[1], m_win_cs[2], m_win_cs[3], m_win_pci_io, m_win_mem0, m_win_mem1 })
				if (w.contains(a) || w.contains(a + 4095)) covered = true;
			if (!covered) m_cpu->map_ram(a, 4096, &m_ram[a - m_win_ras[0].lo], true);
			if (a + 4096 < a) break;
		}
}

uint32_t Seattle::bus_read(uint32_t pa, uint32_t mask)
{
	pa &= ~3u;
	// later installs win in MAME: PCI windows, then CS, then RAS, then the registers; the ROM outside them all
	if (m_win_mem1.contains(pa)) return pci_mem_read(pa, mask);
	if (m_win_mem0.contains(pa)) return pci_mem_read(pa, mask);
	if (m_win_pci_io.contains(pa)) return pci_io_read(pa, mask);
	for (int i = 3; i >= 0; i--)
		if (m_win_cs[i].contains(pa)) return cs_read(i, pa - m_win_cs[i].lo, mask);
	for (int i = 3; i >= 0; i--)
		if (m_win_ras[i].contains(pa)) { uint32_t v; std::memcpy(&v, &m_ram[pa - m_win_ras[i].lo], 4); return v; }
	if (m_win_regs.contains(pa)) return gt_reg_r((pa - m_win_regs.lo) >> 2);
	if (pa >= 0x1fc00000 && pa < 0x1fc00000 + m_rom.size()) { uint32_t v; std::memcpy(&v, &m_rom[pa - 0x1fc00000], 4); return v; }
	if (pa >= 0x1fd00000 && pa < 0x1fd00000 + m_update.size()) { uint32_t v; std::memcpy(&v, &m_update[pa - 0x1fd00000], 4); return v; }
	unmapped_reads++;
	if (trace_unmapped) std::fprintf(stderr, "unmapped read %08X (pc %08X)\n", pa, m_cpu->pc);
	return 0;
}

void Seattle::bus_write(uint32_t pa, uint32_t data, uint32_t mask)
{
	pa &= ~3u;
	m_vd_window = ~0u;
	if (m_win_mem1.contains(pa)) { pci_mem_write(pa, data, mask); return; }
	if (m_win_mem0.contains(pa))
	{
		// master_mem0_w: a write while the PCI bus is stalled waits, and the CPU with it
		if (m_pci_stall_state)
		{
			m_pci_cpu_stalled = 1;
			m_stall_writes.push_back({ pa, data, mask });
			m_exec->suspend(SUSPEND_REASON_TRIGGER, true);
			return;
		}
		pci_mem_write(pa, data, mask);
		return;
	}
	if (m_win_pci_io.contains(pa)) { pci_io_write(pa, data, mask); return; }
	for (int i = 3; i >= 0; i--)
		if (m_win_cs[i].contains(pa)) { cs_write(i, pa - m_win_cs[i].lo, data, mask); return; }
	for (int i = 3; i >= 0; i--)
		if (m_win_ras[i].contains(pa))
		{
			uint8_t *p = &m_ram[pa - m_win_ras[i].lo];
			uint32_t v; std::memcpy(&v, p, 4); v = combine(v, data, mask); std::memcpy(p, &v, 4);
			return;
		}
	if (m_win_regs.contains(pa)) { gt_reg_w((pa - m_win_regs.lo) >> 2, data, mask); return; }
	unmapped_writes++;
	if (trace_unmapped) std::fprintf(stderr, "unmapped write %08X = %08X & %08X (pc %08X)\n", pa, data, mask, m_cpu->pc);
}

void Seattle::pci_stall(int state)
{
	m_vd_window = ~0u;
	if (state == 0 && m_pci_stall_state == 1)
	{
		m_retry_count = 0;
		if (m_pci_cpu_stalled)
		{
			m_pci_cpu_stalled = 0;
			// (MAME writes them through master_mem0_w's space at their own addresses)
			std::vector<StalledWrite> w;
			w.swap(m_stall_writes);
			for (const StalledWrite &s : w) pci_mem_write(s.addr, s.data, s.mask);
			m_exec->resume(SUSPEND_REASON_TRIGGER);
		}
	}
	m_pci_stall_state = state;
}

// ---- PCI spaces ----------------------------------------------------------------------------------------------------------

uint32_t Seattle::pci_mem_read(uint32_t addr, uint32_t mask)
{
	if ((m_vd_pci.command & 2) && m_vd_bar0 < 0xfffffffcu)
	{
		const uint32_t base = m_vd_bar0 & ~0xffffffu;
		if (addr - base < 0x1000000u)
		{
			const uint32_t v = m_voodoo->read((addr - base) >> 2, mask);
			return v;
		}
	}
	for (int i = 0; i < 4; i++)
		if (m_win_ras[i].contains(addr)) { uint32_t v; std::memcpy(&v, &m_ram[addr - m_win_ras[i].lo], 4); return v; }
	uint32_t v = 0;
	if (m_ide->mem_read(addr, mask, v)) return v;
	return 0;
}

void Seattle::pci_mem_write(uint32_t addr, uint32_t data, uint32_t mask)
{
	if ((m_vd_pci.command & 2) && m_vd_bar0 < 0xfffffffcu)
	{
		const uint32_t base = m_vd_bar0 & ~0xffffffu;
		if (addr - base < 0x1000000u) { m_vd_writes[std::min<uint32_t>((addr - base) >> 22, 3)]++; m_voodoo->write((addr - base) >> 2, data, mask); if (!m_pci_stall_state) m_vd_window = base; return; }
	}
	for (int i = 0; i < 4; i++)
		if (m_win_ras[i].contains(addr))
		{
			uint8_t *p = &m_ram[addr - m_win_ras[i].lo];
			uint32_t v; std::memcpy(&v, p, 4); v = combine(v, data, mask); std::memcpy(p, &v, 4);
			m_cpu->host_wrote(addr);
			return;
		}
	m_ide->mem_write(addr, data, mask);
}

uint32_t Seattle::pci_io_read(uint32_t addr, uint32_t mask)
{
	uint32_t v = 0;
	if (m_ide->io_read(addr, mask, v)) return v;
	return 0;
}

void Seattle::pci_io_write(uint32_t addr, uint32_t data, uint32_t mask)
{
	if (trace_io) std::fprintf(stderr, "IDEW %08X %08X %08X t=%.6f\n", addr, data, mask, m_sched->time().as_double());
	m_ide->io_write(addr, data, mask);
}

uint32_t Seattle::generic_config_read(PciFunc &f, int reg)
{
	switch (reg)
	{
	case 0: return (f.main_id >> 16) | ((f.main_id & 0xffff) << 16);
	case 1: return f.command | (uint32_t(f.status) << 16);
	case 2: return (f.pclass << 8) | f.revision;
	case 11: return (f.subsystem >> 16) | ((f.subsystem & 0xffff) << 16);
	case 15: return f.intr_line | (uint32_t(f.intr_pin) << 8);
	default: return 0;
	}
}

void Seattle::generic_config_write(PciFunc &f, int reg, uint32_t data, uint32_t mask)
{
	if (reg == 1 && (mask & 0xffff))
	{
		const uint16_t m = uint16_t(mask) & f.command_mask;
		f.command = uint16_t((f.command & ~m) | (data & m));
	}
	if (reg == 15)
	{
		if (mask & 0xff) f.intr_line = uint8_t(data);
		if (mask & 0xff00) f.intr_pin = uint8_t(data >> 8);
	}
}

uint32_t Seattle::pci_config_read(uint32_t addr, uint32_t mask)
{
	if (!(addr & 0x80000000u)) return 0xffffffffu;
	const int bus = (addr >> 16) & 0xff, devfn = (addr >> 8) & 0xff, reg = (addr & 0xfc) >> 2;
	if (bus != 0) return 0xffffffffu;
	switch (devfn)
	{
	case 0x00: return generic_config_read(m_gt_pci, reg);
	case 0x40:
		if (reg == 4) return (m_vd_bar0 & ~0xffffffu) | 8;   // M_MEM | M_PREF, 16 MB
		if (reg >= 16 && reg < 24) return m_vd_pcictrl[reg - 16];
		return generic_config_read(m_vd_pci, reg);
	case 0x48: return m_ide->config_read(reg, mask);
	default: return 0xffffffffu;
	}
}

void Seattle::pci_config_write(uint32_t addr, uint32_t data, uint32_t mask)
{
	if (!(addr & 0x80000000u)) return;
	const int bus = (addr >> 16) & 0xff, devfn = (addr >> 8) & 0xff, reg = (addr & 0xfc) >> 2;
	if (bus != 0) return;
	switch (devfn)
	{
	case 0x00: generic_config_write(m_gt_pci, reg, data, mask); break;
	case 0x40:
		if (reg == 4) { m_vd_bar0 = combine(m_vd_bar0, data, mask); break; }
		if (reg >= 16 && reg < 24)
		{
			m_vd_pcictrl[reg - 16] = combine(m_vd_pcictrl[reg - 16], data, mask);
			if (reg == 16) m_voodoo->set_init_enable(data);
			break;
		}
		generic_config_write(m_vd_pci, reg, data, mask);
		break;
	case 0x48: m_ide->config_write(reg, data, mask); break;
	default: break;
	}
}

// ---- GT64010 registers -------------------------------------------------------------------------------------------------

uint32_t Seattle::gt_reg_r(uint32_t off)
{
	if (off >= std::size(m_reg)) return 0;
	uint32_t result = m_reg[off];
	switch (off)
	{
	case GREG_TIMER0_COUNT: case GREG_TIMER0_COUNT + 1: case GREG_TIMER0_COUNT + 2: case GREG_TIMER3_COUNT:
	{
		GtTimer &t = m_gt_timer[off % 4];
		result = t.count;
		if (t.active)
		{
			const uint32_t elapsed = uint32_t(t.timer->elapsed().as_double() * SYSTEM_CLOCK);
			result = (result > elapsed) ? result - elapsed : 0;
		}
		break;
	}
	case GREG_PCI_COMMAND: result = (result & ~1u) | 1u; break;   // (m_be ^ 1)
	case GREG_CONFIG_DATA: result = pci_config_read(m_config_address, 0xffffffffu); break;
	case GREG_CONFIG_ADDRESS: result = m_config_address; break;
	default: break;
	}
	return result;
}

void Seattle::gt_reg_w(uint32_t off, uint32_t data, uint32_t mask)
{
	if (off >= std::size(m_reg)) return;
	const uint32_t oldata = m_reg[off];
	m_reg[off] = combine(oldata, data, mask);
	switch (off)
	{
	case GREG_R1_0_LO: case GREG_R1_0_HI: case GREG_R3_2_LO: case GREG_R3_2_HI:
	case GREG_CS_2_0_LO: case GREG_CS_2_0_HI: case GREG_CS_3_BOOT_LO: case GREG_CS_3_BOOT_HI:
	case GREG_PCI_IO_LO: case GREG_PCI_IO_HI: case GREG_PCI_MEM0_LO: case GREG_PCI_MEM0_HI:
	case GREG_INTERNAL_SPACE: case GREG_PCI_MEM1_LO: case GREG_PCI_MEM1_HI: case GREG_CS3_HI:
		map_cpu_space();
		break;

	case GREG_DMA0_CONTROL: case GREG_DMA0_CONTROL + 1: case GREG_DMA0_CONTROL + 2: case GREG_DMA3_CONTROL:
	{
		const int which = off % 4;
		m_reg[off] &= ~0x4000u;
		m_reg[off] |= (oldata & 0x4000u);
		if (data & 0x2000) gt_dma_fetch_next(which);
		m_reg[off] &= ~0x2000u;
		if (!(oldata & 0x1000) && (data & 0x1000) && !(m_dma_active & (1 << which)))
		{
			const msched::attotime period = msched::attotime::from_hz(PCI_BUS_CLOCK / 64);
			if (m_dma_active == 0) m_dma_timer->adjust(period, 0, period);
			m_dma_active |= (1 << which);
			m_reg[off] |= 0x4000u;
		}
		if ((oldata & 0x1000) && !(data & 0x1000) && (m_dma_active & (1 << which)))
		{
			m_dma_active &= ~(1 << which);
			if (!m_dma_active) m_dma_timer->adjust(msched::attotime::never);
		}
		break;
	}

	case GREG_TIMER0_COUNT: case GREG_TIMER0_COUNT + 1: case GREG_TIMER0_COUNT + 2: case GREG_TIMER3_COUNT:
	{
		const int which = off % 4;
		GtTimer &t = m_gt_timer[which];
		uint32_t d = data;
		if (which != 0) d &= 0xffffff;
		if (!t.active) t.count = d;
		break;
	}

	case GREG_TIMER_CONTROL:
	{
		for (int which = 0, m = 0x01; which < 4; which++, m <<= 2)
		{
			GtTimer &t = m_gt_timer[which];
			if (!t.active && (data & m))
			{
				t.active = 1;
				if (t.count == 0)
				{
					t.count = m_reg[GREG_TIMER0_COUNT + which];
					if (which != 0) t.count &= 0xffffff;
				}
				t.timer->adjust(msched::attotime::from_hz(SYSTEM_CLOCK) * t.count, which);
			}
			else if (t.active && !(data & m))
			{
				const uint32_t elapsed = uint32_t(t.timer->elapsed().as_double() * SYSTEM_CLOCK);
				t.active = 0;
				t.count = (t.count > elapsed) ? t.count - elapsed : 0;
				t.timer->adjust(msched::attotime::never, which);
			}
		}
		break;
	}

	case GREG_INTR_CAUSE:
		m_reg[off] = oldata & data;
		gt_update_irqs();
		break;

	case GREG_CPU_MASK:
		m_reg[off] &= 0x3c1ffffe;
		gt_update_irqs();
		break;

	case GREG_CONFIG_DATA:
		pci_config_write(m_config_address, data, mask);
		break;

	case GREG_CONFIG_ADDRESS:
		m_config_address = combine(m_config_address, data, mask);
		break;

	default: break;
	}
}

void Seattle::gt_update_irqs()
{
	if (!m_irq_state)
	{
		m_reg[GREG_INTR_CAUSE] = m_irq_pending;
		m_irq_pending = 0;
		if (m_reg[GREG_INTR_CAUSE] & 0xfffffffeu) m_reg[GREG_INTR_CAUSE] |= 1u;
		else m_reg[GREG_INTR_CAUSE] &= ~1u;
		if (m_reg[GREG_INTR_CAUSE] & m_reg[GREG_CPU_MASK] & 0x3c1ffffeu) m_reg[GREG_INTR_CAUSE] |= (1u << 30);
		else m_reg[GREG_INTR_CAUSE] &= ~(1u << 30);
	}
	const int state = (m_reg[GREG_INTR_CAUSE] & m_reg[GREG_CPU_MASK]) ? 1 : 0;
	if (state != m_irq_state)
	{
		set_irq(GALILEO_IRQ_NUM, state);
		m_irq_state = state;
	}
	if (!state && m_irq_pending) gt_update_irqs();
}

void Seattle::gt_timer_cb(int which)
{
	GtTimer &t = m_gt_timer[which];
	t.count = m_reg[GREG_TIMER0_COUNT + which];
	if (which != 0) t.count &= 0xffffff;
	if (m_reg[GREG_TIMER_CONTROL] & (2u << (2 * which)))
	{
		uint32_t eff = t.count;
		if (eff == 0) eff = (which != 0) ? 0xffffff : 0xffffffffu;
		t.timer->adjust(msched::attotime::from_hz(SYSTEM_CLOCK) * eff, which);
	}
	else
		t.active = 0, t.count = 0;
	m_irq_pending |= 1u << (GINT_T0EXP_SHIFT + which);
	gt_update_irqs();
}

int Seattle::dma_space(uint32_t addr) const
{
	for (const DmaMap &m : m_dma_map)
		if (addr >= m.low && addr <= m.high) return m.space;
	return -1;
}

uint32_t Seattle::space_read32(int space, uint32_t addr)
{
	addr &= ~3u;
	switch (space)
	{
	case 0: return bus_read(addr, 0xffffffffu);
	case 1: return pci_io_read(addr, 0xffffffffu);
	case 2: return pci_mem_read(addr, 0xffffffffu);
	default: return 0;
	}
}

void Seattle::space_write32(int space, uint32_t addr, uint32_t data)
{
	addr &= ~3u;
	switch (space)
	{
	case 0:
		// the CPU space: memory written behind the CPU's back
		bus_write(addr, data, 0xffffffffu);
		m_cpu->host_wrote(addr);
		break;
	case 1: pci_io_write(addr, data, 0xffffffffu); break;
	case 2: pci_mem_write(addr, data, 0xffffffffu); break;
	default: break;
	}
}

uint8_t Seattle::space_read8(int space, uint32_t addr)
{
	const int sh = (addr & 3) * 8;
	return uint8_t(space_read32(space, addr) >> sh);
}

void Seattle::space_write8(int space, uint32_t addr, uint8_t data)
{
	const int sh = (addr & 3) * 8;
	const uint32_t a = addr & ~3u, mask = 0xffu << sh, d = uint32_t(data) << sh;
	switch (space)
	{
	case 0: bus_write(a, d, mask); m_cpu->host_wrote(a); break;
	case 1: pci_io_write(a, d, mask); break;
	case 2: pci_mem_write(a, d, mask); break;
	default: break;
	}
}

int Seattle::gt_dma_fetch_next(int which)
{
	uint32_t address = 0;
	if (!(m_reg[GREG_DMA0_CONTROL + which] & 0x200)) address = m_reg[GREG_DMA0_NEXT + which];
	if (address == 0)
	{
		m_reg[GREG_DMA0_CONTROL + which] &= ~0x5000u;
		return 0;
	}
	// (MAME reads the descriptor through the CPU space)
	m_reg[GREG_DMA0_COUNT + which] = bus_read(address, 0xffffffffu); address += 4;
	m_reg[GREG_DMA0_SOURCE + which] = bus_read(address, 0xffffffffu); address += 4;
	m_reg[GREG_DMA0_DEST + which] = bus_read(address, 0xffffffffu); address += 4;
	m_reg[GREG_DMA0_NEXT + which] = bus_read(address, 0xffffffffu);
	return 1;
}

void Seattle::gt_perform_dma()
{
	int which = -1;
	for (int i = 1; i <= 4; i++)
	{
		const int ch = (m_last_dma + i) % 4;
		if ((m_dma_active & (1 << ch)) && (m_reg[GREG_DMA0_CONTROL + ch] & 0x1000)) { which = ch; break; }
	}
	if (which == -1) return;
	m_last_dma = which;

	uint32_t srcaddr = m_reg[GREG_DMA0_SOURCE + which];
	uint32_t dstaddr = m_reg[GREG_DMA0_DEST + which];
	uint32_t bytesleft = m_reg[GREG_DMA0_COUNT + which] & 0xffff;
	const int srcspace = dma_space(srcaddr), dstspace = dma_space(dstaddr);
	m_reg[GREG_DMA0_CONTROL + which] |= 0x5000u;

	int srcinc, dstinc;
	switch ((m_reg[GREG_DMA0_CONTROL + which] >> 2) & 3) { default: case 0: srcinc = 1; break; case 1: srcinc = -1; break; case 2: srcinc = 0; break; }
	switch ((m_reg[GREG_DMA0_CONTROL + which] >> 4) & 3) { default: case 0: dstinc = 1; break; case 1: dstinc = -1; break; case 2: dstinc = 0; break; }

	if (m_pci_stall_state)
	{
		const uint32_t retries = (m_reg[GREG_PCI_TIMEOUT] >> 16) & 0xff;
		m_retry_count++;
		if (retries != 0 && uint32_t(m_retry_count) >= retries)
		{
			m_dma_active &= ~(1 << which);
			m_retry_count = 0;
			if (!m_dma_active) m_dma_timer->adjust(msched::attotime::never);
			m_irq_pending |= 1u << (GINT_DMA0COMP_SHIFT + which);
			gt_update_irqs();
		}
		return;
	}

	int burst = 0;
	while (bytesleft > 0 && burst < DMA_BURST_SIZE && !m_pci_stall_state)
	{
		if (bytesleft < 4)
		{
			space_write8(dstspace, dstaddr, space_read8(srcspace, srcaddr));
			srcaddr += srcinc; dstaddr += dstinc;
			bytesleft--;
		}
		else
		{
			space_write32(dstspace, dstaddr, space_read32(srcspace, srcaddr));   // (both spaces little endian)
			srcaddr += srcinc * 4; dstaddr += dstinc * 4;
			bytesleft -= 4;
		}
		burst++;
	}
	m_reg[GREG_DMA0_SOURCE + which] = srcaddr;
	m_reg[GREG_DMA0_DEST + which] = dstaddr;
	m_reg[GREG_DMA0_COUNT + which] = (m_reg[GREG_DMA0_COUNT + which] & ~0xffffu) | bytesleft;

	if (bytesleft == 0)
	{
		if (!(m_reg[GREG_DMA0_CONTROL + which] & (1 << 10)))
		{
			m_irq_pending |= 1u << (GINT_DMA0COMP_SHIFT + which);
			gt_update_irqs();
		}
		if ((m_reg[GREG_DMA0_CONTROL + which] & (1 << 9)) || gt_dma_fetch_next(which) == 0)
		{
			m_dma_active &= ~(1 << which);
			m_reg[GREG_DMA0_CONTROL + which] &= ~0x5000u;
			if (!m_dma_active) m_dma_timer->adjust(msched::attotime::never);
			if ((m_reg[GREG_DMA0_CONTROL + which] & (1 << 10)) && !(m_reg[GREG_DMA0_CONTROL + which] & (1 << 9)))
			{
				m_irq_pending |= 1u << (GINT_DMA0COMP_SHIFT + which);
				gt_update_irqs();
			}
		}
	}
}

// ---- the chip selects --------------------------------------------------------------------------------------------------

uint32_t Seattle::cs_read(int cs, uint32_t off, uint32_t mask)
{
	(void)mask;
	switch (cs)
	{
	case 2:
		if (off == 0) return m_pending_analog_read;   // (Flagstaff only)
		break;
	case 3:
		if (off < 0x40) return ioasic_r((off >> 2) & 15);
		if (off >= 0x100000 && off < 0x120000) return m_cmos[(off - 0x100000) >> 2];
		if (off >= 0xc00000 && off < 0xc00020)
		{
			// widget_r
			switch ((off - 0xc00000) >> 2)
			{
			case WREG_ETHER_ADDR: return m_widget_ethernet_addr;
			case WREG_INTERRUPT: return ~(uint32_t(m_ethernet_irq_state) << WINT_ETHERNET_SHIFT);
			case WREG_OUTPUT: return 0;
			case WREG_ANALOG: return m_pending_analog_read;
			case WREG_ETHER_DATA: return m_smc->chip.read(m_widget_ethernet_addr & 7, uint16_t(mask));
			default: return 0xffffffffu;
			}
		}
		switch (off)
		{
		case 0x1000000: return m_cmos_write_enabled;
		case 0x1300000: return m_interrupt_enable;
		case 0x1400000: return m_interrupt_config;
		case 0x1500000: return (uint32_t(m_ethernet_irq_state) << ETHERNET_IRQ_SHIFT) | (uint32_t(m_vblank_latch) << VBLANK_IRQ_SHIFT);
		case 0x1600000: return (uint32_t(m_ethernet_irq_state) << ETHERNET_IRQ_SHIFT) | (uint32_t(m_vblank_latch) << VBLANK_IRQ_SHIFT) | (uint32_t(m_vblank_state) << 8);
		case 0x1800000: return 0;
		case 0x1900000: return m_status_leds | 0xffffff00u;
		case 0x1f00000: return m_asic_reset;
		default: break;
		}
		break;
	default: break;
	}
	unmapped_reads++;
	if (trace_unmapped) std::fprintf(stderr, "unmapped CS%d read +%07X (pc %08X)\n", cs, off, m_cpu->pc);
	return 0;
}

void Seattle::cs_write(int cs, uint32_t off, uint32_t data, uint32_t mask)
{
	switch (cs)
	{
	case 1:
		if (off == 0x1000000) { ioasic_fifo_w(uint16_t(data)); return; }
		break;
	case 2:
		if (off == 0) { analog_port_w(data); return; }
		break;
	case 3:
		if (off < 0x40) { ioasic_w((off >> 2) & 15, data, mask); return; }
		if (off >= 0x100000 && off < 0x120000)
		{
			uint32_t &c = m_cmos[(off - 0x100000) >> 2];
			if (m_cmos_write_enabled) c = combine(c, data, mask);
			m_cmos_write_enabled = 0;
			return;
		}
		if (off >= 0xc00000 && off < 0xc00020)
		{
			switch ((off - 0xc00000) >> 2)
			{
			case WREG_ETHER_ADDR: m_widget_ethernet_addr = uint8_t(data); break;
			case WREG_INTERRUPT: m_widget_irq_mask = uint8_t(data); update_widget_irq(); break;
			case WREG_OUTPUT: output_w(data); break;
			case WREG_ANALOG: analog_port_w(data); break;
			case WREG_ETHER_DATA: m_smc->chip.write(m_widget_ethernet_addr & 7, uint16_t(data), uint16_t(mask)); break;
			default: break;
			}
			return;
		}
		switch (off)
		{
		case 0x1000000: m_cmos_write_enabled = 1; return;
		case 0x1100000: m_exec->eat_cycles(100); return;   // watchdog
		case 0x1300000:
		{
			const uint32_t old = m_interrupt_enable;
			m_interrupt_enable = combine(m_interrupt_enable, data, mask);
			if (old != m_interrupt_enable)
			{
				if (m_vblank_latch) update_vblank_irq();
				if (m_ethernet_irq_state) update_widget_irq();
			}
			return;
		}
		case 0x1400000: interrupt_config_w(data, mask); return;
		case 0x1700000: m_vblank_latch = 0; update_vblank_irq(); return;
		case 0x1800000: return;
		case 0x1900000: if (mask & 0xff) m_status_leds = uint8_t(data); outputs.status_leds = m_status_leds; return;
		case 0x1f00000:
			m_asic_reset = combine(m_asic_reset, data, mask);
			if (!(m_asic_reset & 0x0002)) ioasic_reset();
			return;
		default: break;
		}
		break;
	default: break;
	}
	unmapped_writes++;
	if (trace_unmapped) std::fprintf(stderr, "unmapped CS%d write +%07X = %08X (pc %08X)\n", cs, off, data, m_cpu->pc);
}

void Seattle::interrupt_config_w(uint32_t data, uint32_t mask)
{
	m_interrupt_config = combine(m_interrupt_config, data, mask);
	if (m_vblank_irq_num != 0) set_irq(m_vblank_irq_num, 0);
	int irq = (m_interrupt_config >> (2 * VBLANK_IRQ_SHIFT)) & 3;
	m_vblank_irq_num = uint8_t(irq ? 2 + irq : 0);
	if (m_widget_irq_num != 0) set_irq(m_widget_irq_num, 0);
	irq = (m_interrupt_config >> (2 * WIDGET_IRQ_SHIFT)) & 3;
	m_widget_irq_num = uint8_t(irq ? 2 + irq : 0);
	update_vblank_irq();
	update_widget_irq();   // (ethernet_interrupt on the widget board)
}

void Seattle::update_vblank_irq()
{
	if (m_vblank_irq_num == 0) return;
	const int state = (m_vblank_latch && (m_interrupt_enable & (1u << VBLANK_IRQ_SHIFT))) ? 1 : 0;
	set_irq(m_vblank_irq_num, state);
}

void Seattle::vblank_assert(int state)
{
	m_vblank_state = uint8_t(state);
	if (state) { m_vblanks++; ether_deliver(); link_start_button(); }
	if ((state && !(m_interrupt_enable & 0x100)) || (!state && (m_interrupt_enable & 0x100)))
	{
		m_vblank_latch = 1;
		update_vblank_irq();
	}
}

// The Ethernet's cable between the cabinets: the room's transport carries packets of 0x300 bytes, an Ethernet frame is up
// to 1518. A frame goes in one or two of them: [0] 45h (a frame; the transport's own are FE and FF), [1] the sender's
// mark, [2] the piece, [3] the pieces, [4..5] the frame's length, [6..7] its number, [8..11] the sender's picture (its
// vblanks), then up to 756 bytes of the frame. The host passes every packet on to all other cabinets, as the hub of the
// original link does.
//
// In the race every cabinet sends its car once a picture, the master the eight computer cars as well (four a picture).
// On the cabinets' cable they arrive at once; here two programs whose pictures are not in step, Windows' timing and the
// network put them on either side of the receiver's picture: measured on one PC, a sixth of the pictures got no update
// of the other car and as many got two, up to 87 ms without one - the other car stuttered. So what arrives is handed to
// the chip at the receiver's vblank, one picture of each sender per picture (ether_deliver), with one picture of the
// sender's kept in hand: a picture's frames go in once the next picture's have begun to come (or after 40 ms, for the
// single messages of the menus). When more than three are waiting (the sender's clock is ahead) two go in at once.
namespace { constexpr int kHead = 12, kPiece = 0x300 - kHead; }

namespace {
void log_frame(FILE *f, const char *dir, double t, const uint8_t *b, int n)
{
	std::fprintf(f, "%.4f %s %4d ", t, dir, n);
	for (int i = 0; i < n && i < 96; i++) std::fprintf(f, "%02x", b[i]);
	std::fprintf(f, "\n");
	std::fflush(f);
}
}

void Seattle::ether_send(const uint8_t *frame, int length)
{
	if (ether_log) log_frame(ether_log, "out", m_sched->time().as_double(), frame, length);
	if (!link.active() || length <= 0 || length > 2 * kPiece) return;
	if (length >= 12) std::memcpy(m_link_own, frame + 6, sizeof m_link_own);
	// (the cabinet's number, which no other one has. It was a number from the clock's second: with three and more cabinets
	// started together two had the same one, and their frames were taken for one sender's)
	if (!m_link_sender) m_link_sender = uint8_t(serial_offset >= 1 && serial_offset <= 8 ? serial_offset
	                                                    : 9 + (uint32_t(std::rand()) ^ uint32_t(std::time(nullptr))) % 240);
	const int count = (length + kPiece - 1) / kPiece;
	const uint16_t seq = m_link_seq++;
	for (int i = 0; i < count; i++)
	{
		uint8_t p[0x300] = {0x45, m_link_sender, uint8_t(i), uint8_t(count), uint8_t(length), uint8_t(length >> 8), uint8_t(seq), uint8_t(seq >> 8),
		                    uint8_t(m_vblanks), uint8_t(m_vblanks >> 8), uint8_t(m_vblanks >> 16), uint8_t(m_vblanks >> 24)};
		const int n = std::min(kPiece, length - i * kPiece);
		std::memcpy(p + kHead, frame + i * kPiece, size_t(n));
		link.raw_send(p, sizeof p);
	}
	ether_frames_out++;
}

void Seattle::ether_poll()
{
	if (!link.active()) return;
	link.poll();
	std::array<uint8_t, 0x300> p;
	while (link.raw_recv(p))
	{
		if (p[0] == 0x46) { link_start_message(p[1], p[2]); continue; }
		if (p[0] != 0x45 || p[3] == 0 || p[2] >= p[3]) continue;
		Partial &q = m_link_partial[p[1]];
		const uint16_t seq = uint16_t(p[6] | p[7] << 8), length = uint16_t(p[4] | p[5] << 8);
		if (p[2] == 0 || q.seq != seq)
		{
			if (q.have && q.have != q.count) ether_frames_dropped++;
			q = Partial{seq, length, 0, p[3], uint32_t(p[8] | p[9] << 8 | p[10] << 16 | uint32_t(p[11]) << 24), std::vector<uint8_t>(length)};
		}
		if (length != q.length || length > 2 * kPiece) continue;
		const int at = p[2] * kPiece, n = std::min(kPiece, int(length) - at);
		if (n <= 0) continue;
		std::memcpy(q.data.data() + at, p.data() + kHead, size_t(n));
		if (++q.have == q.count)
		{
			ether_frames_in++;
			if (!ether_paced)
			{
				if (ether_log) log_frame(ether_log, "in ", m_sched->time().as_double(), q.data.data(), q.length);
				m_smc->chip.from_cable(q.data.data(), q.length);
			}
			else
			{
				if (ether_log) std::fprintf(ether_log, "%.4f arr %d %u %u\n", m_sched->time().as_double(), int(m_vblanks - q.frame), m_vblanks, q.frame);
				m_link_rx[p[1]].push_back(Arrived{q.frame, m_sched->time().as_double(), std::move(q.data)});
			}
		}
	}
}

// START with linked cabinets. The first who presses it opens the race and the others join it; games in which it is pressed
// before the first one's announcement has arrived each open their own, and do not always come together again (a cable is
// quick enough, the internet is not). So while a cabinet's game shows its attract pictures its START waits for the host
// (car 1), who lets one cabinet at a time open a race: that one's game gets the press, the others' once the race has
// reached them, which makes them join. They get it 36 pictures after that: the game that opened a race leaves who joins
// within its first 31 pictures without an answer (0x80070C28), and he goes on alone.
// The accelerator is as good as START for the game, so it is here. Messages of their own between the cabinets: 46h, what,
// the cabinet.
namespace {
constexpr uint32_t kGameState = 0x80701d80;   // (0 between two, 1 the attract pictures, 3 "press START to join", 4 and more a race)
constexpr uint32_t kStartBit = 0x0004;        // (active low)
constexpr uint32_t kJoinAfter = 36;           // (pictures)
enum : uint8_t { kAskStart = 1, kGiveStart = 2, kReturnStart = 3 };
}

void Seattle::link_start_message(uint8_t what, uint8_t cabinet)
{
	const uint32_t state = ram32(kGameState);
	if (serial_offset == 1)
	{
		if (what == kReturnStart && cabinet == m_start_given) m_start_given = 0;
		if (what != kAskStart || (state >= 3 && state <= 9)) return;   // (a race is being opened: the asking game hears of it)
		if (m_start_given && cabinet != m_start_given && m_vblanks - m_start_given_at < 3 * 57) return;
		m_start_given = cabinet; m_start_given_at = m_vblanks;
		if (cabinet != 1) { const uint8_t p[3] = {0x46, kGiveStart, cabinet}; link.raw_send(p, sizeof p); }
	}
	if (cabinet == serial_offset && (what == kGiveStart || serial_offset == 1)) m_start_mine = true;
}

// (once a picture)
void Seattle::link_start_button()
{
	const bool pressed = !(inputs.system & kStartBit) || inputs.analog[1] >= 0x80;
	const uint32_t state = ram32(kGameState), since = m_vblanks - m_start_at;
	const auto send = [this](uint8_t what) {
		if (serial_offset == 1) { link_start_message(what, 1); return; }
		const uint8_t p[3] = {0x46, what, uint8_t(serial_offset)};
		link.raw_send(p, sizeof p);
	};
	const auto enter = [this](StartButton b) { m_start_button = b; m_start_at = m_vblanks; };
	m_start_joined = state == 3 ? m_start_joined + 1 : 0;
	switch (m_start_button)
	{
	case StartButton::Free:
		if (!pressed || !link_start_waits()) break;
		m_start_mine = false;
		enter(StartButton::Waiting);
		if (state <= 1) send(kAskStart);
		break;
	case StartButton::Waiting:
		// (nobody's word within four seconds: as without)
		if ((m_start_mine && state == 1) || m_start_joined >= kJoinAfter || (state > 1 && state != 3) || since > 4 * 57 || !link.active()) { enter(StartButton::Given); break; }
		if (state <= 1 && since % 15 == 0) send(kAskStart);
		break;
	case StartButton::Given:
		if (since < 30) break;
		if (m_start_mine && state == 1) send(kReturnStart);   // (no credit: somebody else may)
		m_start_mine = false;
		enter(StartButton::Passed);
		break;
	case StartButton::Passed:
		if (!pressed) m_start_button = StartButton::Free;
		break;
	}
}

bool Seattle::link_start_waits() const
{
	if (!link.active() || serial_offset < 1 || serial_offset > 8 || ram32(kNetRetry) != kNetRetryWord) return false;
	const uint32_t state = ram32(kGameState);
	return state <= 1 || (state == 3 && m_start_joined < kJoinAfter);
}

bool Seattle::link_start_held() const
{
	return m_start_button == StartButton::Waiting || (m_start_button == StartButton::Free && link_start_waits());
}

uint32_t Seattle::link_start_input(uint32_t system) const
{
	if (link_start_held()) return system | kStartBit;
	if (m_start_button == StartButton::Given && m_vblanks - m_start_at < 8) return system & ~kStartBit;
	return system;
}

// The game remembers at most ten messages whose answer is still missing and stops ("Insured Message Received Before Prior
// Messages Cleared") when it has an eleventh: as the race begins the leading cabinet sends them in bursts of seven, too
// many when an answer takes a quarter of a second. From the fifth on the one sent most often (four times and more) is
// answered here in the others' place, with the last answer each of them gave: the transport has not lost the message.
void Seattle::ether_answer_late()
{
	if (!link.active() || m_link_answer.empty() || ram32(kNetRetry) != kNetRetryWord) return;
	constexpr uint32_t kMessages = 0x807463f8;   // (ten of 28 bytes: see hook_net_retry; +8 the message's type)
	int waiting = 0;
	for (uint32_t i = 0; i < 10; i++) if (ram32(kMessages + i * 28)) waiting++;
	for (uint32_t tries = 11; tries >= 4 && waiting > 4; tries--)
		for (uint32_t i = 0; i < 10 && waiting > 4; i++)
		{
			const uint32_t entry = kMessages + i * 28, cars = ram32(entry);
			if (!cars || ram32(entry + 0xc) != tries) continue;
			for (uint8_t car = 0; car < 8; car++)
			{
				const auto a = m_link_answer.find(car);
				if (!(cars >> car & 1) || a == m_link_answer.end()) continue;
				std::vector<uint8_t> d = a->second;
				d[24] = uint8_t(ram32(entry + 8));
				if (ether_log) log_frame(ether_log, "own", m_sched->time().as_double(), d.data(), int(d.size()));
				m_smc->chip.from_cable(d.data(), int(d.size()));
			}
			waiting--;
		}
}

void Seattle::ether_deliver()
{
	ether_answer_late();
	if (m_link_rx.empty()) return;
	const double now = m_sched->time().as_double();
	for (auto &[sender, q] : m_link_rx)
	{
		if (q.empty()) continue;
		int pictures = 1;
		for (size_t i = 1; i < q.size(); i++) if (q[i].frame != q[i - 1].frame) pictures++;
		int give = pictures >= 4 ? 2 : pictures >= 2 ? 1 : (now - q.back().at > 0.040 ? 1 : 0);
		if (give == 0) { ether_waits++; continue; }
		if (give == 2) ether_catchups++;
		while (give-- > 0 && !q.empty())
		{
			const uint32_t f = q.front().frame;
			while (!q.empty() && q.front().frame == f)
			{
				if (ether_log) log_frame(ether_log, "in ", now, q.front().data.data(), int(q.front().data.size()));
				// (an answer to a message of this cabinet's, kept for ether_answer_late)
				if (const std::vector<uint8_t> &d = q.front().data; d.size() == 64 && d[16] == 0x24 && d[20] < 8 && d[5] == m_link_own[5] && d[4] == m_link_own[4])
					m_link_answer[d[20]] = d;
				m_smc->chip.from_cable(q.front().data.data(), int(q.front().data.size()));
				q.pop_front();
			}
		}
	}
}

void Seattle::update_widget_irq()
{
	const uint8_t st = uint8_t(m_ethernet_irq_state << WINT_ETHERNET_SHIFT);
	const bool assert_ = ((m_widget_irq_mask & st) != 0) && (m_interrupt_enable & (1u << WIDGET_IRQ_SHIFT));
	if (m_widget_irq_num != 0) set_irq(m_widget_irq_num, assert_ ? 1 : 0);
}

void Seattle::analog_port_w(uint32_t data)
{
	const int index = data & 7;
	const uint8_t cur = index == 1 && link_start_held() ? 0 : inputs.analog[index];   // (the accelerator starts a race too)
	if (!m_wheel_calibrated && (m_wheel_force > 20 || m_wheel_force < -20))
	{
		if (m_wheel_force > 0 && m_wheel_offset < 128) m_wheel_offset++;
		else if (m_wheel_offset > -128) m_wheel_offset--;
		const int minv = (index == 0) ? 0x10 : 0x00, maxv = (index == 0) ? 0xf0 : 0xff;   // the port's PORT_MINMAX
		const int v = int(cur) + m_wheel_offset;
		m_pending_analog_read = uint8_t(std::clamp(v, minv, maxv));
	}
	else
		m_pending_analog_read = cur;
	if (!m_wheel_calibrated && (uint16_t(~inputs.system) & 0xffff)) m_wheel_calibrated = true;
}

void Seattle::output_w(uint32_t data)
{
	const uint8_t arg = uint8_t(data);
	if (!(m_output_last & 0x800) && (data & 0x800)) m_output_mode = arg;
	m_output_last = uint16_t(data);
	if (!(data & 0x400))
	{
		switch (m_output_mode)
		{
		case 0x04:
			outputs.wheel_motor = arg;
			m_wheel_force = int8_t(~arg);
			outputs.wheel_force = m_wheel_force;
			outputs.motor_writes++;
			break;
		case 0x05: outputs.lamps = arg; break;
		default: break;
		}
	}
}

// ---- I/O ASIC (midway_ioasic_device) ---------------------------------------------------------------------------------

void Seattle::ioasic_reset()
{
	m_io_shuffle_active = false;   // (m_shuffle_default 0)
	m_io_sound_irq = 0x0080;
	m_io_reg[IOASIC_INTCTL] = 0;
	ioasic_fifo_reset(1);
	ioasic_update_irq();
	// midway_serial_pic_device::reset_w(1): the first PIC's index and status (not the PIC2's latch)
}

uint16_t Seattle::ioasic_fifo_status(uint32_t bytes) const
{
	uint16_t r = 0;
	if (bytes == 0 && !m_force_fifo_full) r |= 0x08;
	if (bytes >= FIFO_SIZE / 2) r |= 0x10;
	if (bytes >= FIFO_SIZE || m_force_fifo_full) r |= 0x20;
	return r;
}

void Seattle::ioasic_fifo_reset(int state)
{
	if (state && sound_split)
	{
		snd_post(SND_FIFO_RESET);
		m_snd_v.taken = m_snd_put; m_snd_fifo_step = m_snd_step;
		ioasic_update_irq();
	}
	else if (state)
	{
		m_fifo_in = m_fifo_out = m_fifo_bytes = 0;
		m_force_fifo_full = 0;
		ioasic_update_irq();
	}
}

void Seattle::ioasic_fifo_w(uint16_t data)
{
	if (sound_split)
	{
		if (snd_fifo_bytes() < uint32_t(FIFO_SIZE)) { snd_post(SND_FIFO, data); m_snd_put++; }
		if (!m_snd_ahead) snd_catch_up(); else ioasic_update_irq();
		return;
	}
	if (m_fifo_bytes < uint32_t(FIFO_SIZE))
	{
		m_fifo[m_fifo_in++ % FIFO_SIZE] = data;
		m_fifo_bytes++;
		ioasic_update_irq();
	}
	if (m_dcs) m_dcs->fifo_notify(int(m_fifo_bytes), FIFO_SIZE);
}

uint16_t Seattle::ioasic_fifo_r()
{
	uint16_t r = 0;
	if (m_fifo_bytes != 0)
	{
		r = m_fifo[m_fifo_out];
		m_fifo_out = (m_fifo_out + 1) % FIFO_SIZE;
		m_fifo_bytes--;
		if (sound_split) m_snd_board_taken++; else ioasic_update_irq();
		if (m_fifo_bytes == 0 && m_dcs) m_fifo_force_empty_pc = m_dcs->cpu_debug().pc();
	}
	return r;
}

void Seattle::ioasic_update_irq()
{
	uint16_t bits = 0x2000;
	bits |= m_io_sound_irq & 0xff;
	bits |= m_io_reg[IOASIC_UARTIN] & 0x3f00;
	if (ioasic_fifo_status(sound_split ? snd_fifo_bytes() : m_fifo_bytes) & 8) bits |= 0x0008;
	if (bits) bits |= 0x0001;
	m_io_reg[IOASIC_INTSTAT] = bits;
	const int st = ((m_io_reg[IOASIC_INTCTL] & 1) && (m_io_reg[IOASIC_INTSTAT] & m_io_reg[IOASIC_INTCTL] & 0x3ffe)) ? 1 : 0;
	if (st != m_io_irq_state)
	{
		m_io_irq_state = st;
		set_irq(IOASIC_IRQ_NUM, st);
	}
}

uint32_t Seattle::ioasic_r(uint32_t off)
{
	off = m_io_shuffle_active ? kShuffle[off & 15] : off;
	uint32_t result = m_io_reg[off];
	switch (off)
	{
	case IOASIC_PORT0: result = m_io_shuffle_active ? inputs.dips : 0x2001; break;
	case IOASIC_PORT1: result = link_start_input(inputs.system); break;
	case IOASIC_PORT2:
	{
		// IN1: bits 12-15 the shifter (hshift_helper_device::gears_r, active high), the rest active low
		const int gear = std::clamp(inputs.gear, 0, 4);
		result = (inputs.in1 & 0x0fffu) | (gear ? (0x1000u << (gear - 1)) : 0u);
		break;
	}
	case IOASIC_PORT3: result = inputs.in2; break;
	case IOASIC_UARTIN:
		m_io_reg[off] &= ~0x1000u;
		if ((result & 0xff) == 0x0d) m_io_reg[off] = 0x300a;
		ioasic_update_irq();
		break;
	case IOASIC_SOUNDSTAT:
		if (sound_split)
		{
			if (!m_snd_ahead) snd_catch_up();
			result = (((m_snd_v.latch >> 4) ^ 0x40) & 0x00c0) | (ioasic_fifo_status(snd_fifo_bytes()) & 0x0038) | (m_snd_v.data2 & 0xff00);
			break;
		}
		result = m_dcs ? m_dcs->ioasic_soundstat() : 0x48;
		break;
	case IOASIC_SOUNDIN:
		result = 0;
		if (sound_split)
		{
			if (!m_snd_ahead) snd_catch_up();
			if (m_snd_v.latch & 0x400) m_exec->eat_cycles(4444);   // (Dcs2::data_r)
			result = m_snd_v.out;
			snd_post(SND_READ); snd_post(SND_ACK);
			m_snd_v.irq &= ~0x40; m_snd_v.latch |= 0x400; m_snd_out_step = m_snd_step;
			snd_irq();
		}
		else if (m_dcs) { result = m_dcs->data_r(); m_dcs->ack_w(); }   // (auto_ack)
		if (trace_io) std::fprintf(stderr, "SND< %04X t=%.6f pc=%08X\n", result, m_sched->time().as_double(), m_cpu->pc);
		break;
	case IOASIC_PICIN: result = uint32_t(pic_read()) | (uint32_t(pic_status_r()) << 8); break;
	default: break;
	}
	return result;
}

void Seattle::ioasic_w(uint32_t off, uint32_t data, uint32_t mask)
{
	off = m_io_shuffle_active ? kShuffle[off & 15] : off;
	const uint32_t oldreg = m_io_reg[off];
	if (m_io_shuffle_active) m_io_reg[off] = combine(oldreg, data, mask);
	const uint32_t newreg = m_io_reg[off];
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
		if (sound_split) snd_post(SND_RESET, newreg & 1); else if (m_dcs) m_dcs->reset_w(newreg & 1);
		ioasic_fifo_reset(~newreg & 4);
		break;
	case IOASIC_SOUNDOUT:
		if (trace_io) std::fprintf(stderr, "SND> %04X t=%.6f pc=%08X\n", newreg & 0xffff, m_sched->time().as_double(), m_cpu->pc);
		if (sound_split)
		{
			snd_post(SND_DATA, newreg & 0xffff);
			if (!m_snd_ahead) { snd_catch_up(); break; }
			m_snd_v.irq &= ~0x80; m_snd_v.latch &= ~0x800; m_snd_in_step = m_snd_step;
			snd_irq();
			break;
		}
		if (m_dcs) m_dcs->data_w(uint16_t(newreg));
		break;
	case IOASIC_SOUNDIN: if (sound_split) { snd_post(SND_ACK); m_snd_v.latch |= 0x400; m_snd_out_step = m_snd_step; } else if (m_dcs) m_dcs->ack_w(); break;
	case IOASIC_PICOUT: pic_write(uint8_t(newreg)); break;
	case IOASIC_INTCTL: ioasic_update_irq(); break;
	default: break;
	}
}

// ---- the sound board apart (sound_split) ---------------------------------------------------------------------------------

void Seattle::snd_post(SndKind kind, uint32_t data)
{
	const SndItem it{ m_sched->time(), uint32_t(kind), data };
	m_snd_count++;
	if (m_snd_ring) m_snd_ring->push(it); else m_snd_queue.push_back(it);
}

// the board runs up to the item's time, then what it says is done to it
void Seattle::snd_run(const SndItem &it)
{
	m_snd_item = it;
	m_snd_stopped = false;
	const msched::attotime now = m_snd_sched->time();
	m_snd_stop->adjust(it.at > now ? it.at - now : msched::attotime::zero);
	while (!m_snd_stopped) m_snd_sched->timeslice();
	if (it.kind != SND_STEP) return;
	SndState &s = m_snd_said[it.data & 3];
	s.step = it.data; s.taken = m_snd_board_taken; s.irq = m_snd_board_irq;
	s.latch = m_dcs->latch_control(); s.data2 = m_dcs->data2_r(); s.out = m_dcs->output_word();
}

void Seattle::snd_until(uint32_t mark)
{
	if (m_snd_ring) { m_snd_ring->wait(mark); return; }
	while (!m_snd_queue.empty() && int32_t(mark - (m_snd_count - uint32_t(m_snd_queue.size()))) > 0)
	{
		const SndItem it = m_snd_queue.front();
		m_snd_queue.pop_front();
		snd_run(it);
	}
}

void Seattle::snd_irq() { m_io_sound_irq = m_snd_v.irq; ioasic_update_irq(); }

// what the board said at the end of a step; what the main CPU has done since then stands
void Seattle::snd_adopt(const SndState &s)
{
	if (s.step >= m_snd_in_step) { m_snd_v.irq = (m_snd_v.irq & ~0x80) | (s.irq & 0x80); m_snd_v.latch = (m_snd_v.latch & ~0x800) | (s.latch & 0x800); }
	if (s.step >= m_snd_out_step) { m_snd_v.irq = (m_snd_v.irq & ~0x40) | (s.irq & 0x40); m_snd_v.latch = (m_snd_v.latch & ~0x400) | (s.latch & 0x400); m_snd_v.out = s.out; }
	if (s.step >= m_snd_fifo_step) m_snd_v.taken = s.taken;
	m_snd_v.data2 = s.data2;
	snd_irq();
}

void Seattle::snd_step()
{
	snd_post(SND_STEP, m_snd_step);
	const uint32_t mark = m_snd_count, step = m_snd_step++;
	if (m_snd_ring) m_snd_ring->flush();
	if (m_snd_ahead) { snd_until(m_snd_mark); if (m_snd_said[(step - 1) & 3].step == step - 1) snd_adopt(m_snd_said[(step - 1) & 3]); }
	else { snd_until(mark); snd_adopt(m_snd_said[step & 3]); }
	m_snd_mark = mark;
}

// the board up to this moment, and its state seen now
void Seattle::snd_catch_up()
{
	snd_post(SND_STEP, m_snd_step);
	const uint32_t step = m_snd_step++;
	m_snd_mark = m_snd_count;
	snd_until(m_snd_mark);
	snd_adopt(m_snd_said[step & 3]);
}

void Seattle::settle()
{
	m_voodoo->settle();
	if (sound_split) snd_until(m_snd_count);
}

// ---- the I/O ASIC's PIC (midway_serial_pic2_device) ---------------------------------------------------------------------

void Seattle::pic_generate_serial()
{
	// generate_serial_data(upper = 328): the system's year 1998, the serial number's low digit 6 (MAME's default),
	// machine().rand() as 0 (the port's runs repeat)
	const int year = PIC_YEAR, month = 12, day = 11;
	const uint32_t serial_number = 123450 + (serial_offset % 10000) * 10 + PIC_UPPER * 1000000u + PIC_SERIAL_DIGIT;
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

uint8_t Seattle::pic_status_r()
{
	uint8_t result = 0;
	if (m_pic_latch & 0xf00)
	{
		if (m_sched->time() > m_pic_latch_expire) m_pic_latch &= 0xff;
		else m_pic_latch -= 0x100;
		result = 1;
	}
	return result;
}

uint8_t Seattle::pic_read()
{
	uint8_t result = 0;
	if (m_pic_latch & 0xf00) result = m_pic_latch & 0xff;
	else if (m_pic_index < m_pic_total) result = 0xff;
	return result;
}

void Seattle::pic_write(uint8_t data)
{
	m_pic_latch = (data & 0x00f) | 0x480;
	m_pic_latch_expire = m_sched->time() + msched::attotime::from_msec(1);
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
			if (fixed_clock)
			{
				std::memset(&t, 0, sizeof(t));
				t.tm_year = 100; t.tm_mon = 0; t.tm_mday = 1; t.tm_wday = 6; t.tm_hour = 12;
			}
			else
			{
				const time_t now = std::time(nullptr);
#if defined(_WIN32)
				localtime_s(&t, &now);
#else
				localtime_r(&now, &t);
#endif
			}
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
	case 8:
		m_pic_latch = 0x400 | (~cmd & 0xff);
		break;
	default: break;
	}
}
