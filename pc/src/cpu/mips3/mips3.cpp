// The MIPS core (mips3.h): state, exceptions, COP0, TLB, the interpreter and the dispatch of recompiled blocks.
// Behaviour as MAME's mips3.cpp / mips3com.cpp (BSD-3-Clause, copyright-holders: Aaron Giles).
#include "mips3.h"
#include "mips3_ops.h"

#include <algorithm>
#include <cstdio>

#if defined(__GNUC__) || defined(__clang__)
#define MIPS_EXPECT(x, v) __builtin_expect((x), (v))
#else
#define MIPS_EXPECT(x, v) (x)
#endif

namespace mips {

const char *handler_name(Op o)
{
	static const char *const names[] = {
#define MIPS_NAME(n) "i_" #n,
		MIPS_HANDLERS(MIPS_NAME)
#undef MIPS_NAME
	};
	return names[size_t(o)];
}

Mips3::Mips3()
{
	m_vtlb.reset(new uint32_t[1u << 20]());
	m_rfast.reset(new uint8_t *[1u << 20]());
	m_wfast.reset(new uint8_t *[1u << 20]());
	m_wfast_saved.assign(1u << 20, nullptr);
	m_fast.reset(new FastSlot[kFastSlots]);
	clear_fast_slots();
	m_vr.reset(new uintptr_t[1u << 20]());
	m_vw.reset(new uintptr_t[1u << 20]());
	vtlb = m_vtlb.get();
	rfast = m_rfast.get();
	wfast = m_wfast.get();
	vr = m_vr.get();
	vw = m_vw.get();
}

void Mips3::fast_vpage(uint32_t vp)
{
	const uint32_t e = vtlb[vp];
	uint8_t *const r = (e & VT_READ) ? rfast[e >> 12] : nullptr, *const w = (e & VT_WRITE) ? wfast[e >> 12] : nullptr;
	m_vr[vp] = r ? uintptr_t(r) - (uintptr_t(vp) << 12) : 0;
	m_vw[vp] = w ? uintptr_t(w) - (uintptr_t(vp) << 12) : 0;
}

void Mips3::fast_ppage(uint32_t pp)
{
	for (const VtlbSlot &s : m_slots)
	{
		if (!s.count) continue;
		const uint32_t first = vtlb[s.vpage & 0xfffff] >> 12;
		if (pp - first < s.count) fast_vpage((s.vpage + (pp - first)) & 0xfffff);
	}
}

// (the blocks' chain flags lie in the module, one set for the process: the first CPU that registers blocks uses them)
static Mips3 *s_chain_owner = nullptr;

Mips3::~Mips3()
{
	if (s_chain_owner == this) { unchain_all(); s_chain_owner = nullptr; }
}

void Mips3::unchain(uint32_t bpc)
{
	auto b = m_blocks.find(bpc);
	if (b == m_blocks.end()) return;
	for (BlockRef *ref = &b->second; ref; ref = ref->alt >= 0 ? &m_alt[size_t(ref->alt)] : nullptr)
		if (ref->b->chain) *ref->b->chain = 0;
}

void Mips3::unchain_all()
{
	if (s_chain_owner != this) return;
	for (auto &b : m_blocks) if (b.second.b->chain) *b.second.b->chain = 0;
	for (BlockRef &b : m_alt) if (b.b->chain) *b.b->chain = 0;
}

void Mips3::map_ram(uint32_t base, uint32_t size, uint8_t *mem, bool writable)
{
	for (uint32_t off = 0; off < size; off += 4096)
	{
		rfast[(base + off) >> 12] = mem + off;
		wfast[(base + off) >> 12] = writable ? mem + off : nullptr;
		fast_ppage((base + off) >> 12);
	}
	// (the RAM's last page: all of it may be there now)
	if (m_lean_ram_size && base < m_lean_ram_size && base + size >= m_lean_ram_size) lean_map();
}

void Mips3::attach(msched::scheduler &s, msched::exec_device &e)
{
	sched = &s;
	exec = &e;
	e.icountptr = &icount;
	e.breakptr = &slice_break;
	e.run = [this](int cycles) { (void)cycles; run(cycles); };
	e.set_input = [this](int line, int state) { set_irq_line(line, state); };
	e.device_reset = [this]() { reset(); };
	compare_timer = s.timer_alloc([this](int32_t) {
		// the timer stays disabled until the next Compare write
		exec->set_input_line(5, msched::ASSERT);
	});
}

uint64_t Mips3::total_cycles() const { return exec ? exec->total_cycles() : 0; }
msched::attotime Mips3::cycles_to_attotime(uint64_t c) const { return exec->cycles_to_attotime(c); }

uint32_t Mips3::compute_config() const
{
	uint32_t configreg = 0x00026030;
	auto sz = [](uint32_t s) { return s <= 0x1000 ? 0 : s <= 0x2000 ? 1 : s <= 0x4000 ? 2 : s <= 0x8000 ? 3 : s <= 0x10000 ? 4 : s <= 0x20000 ? 5 : s <= 0x40000 ? 6 : 7; };
	configreg |= sz(dcache_size) << 6;
	configreg |= sz(icache_size) << 9;
	int divisor = 2;
	if (system_clock != 0)
	{
		divisor = clock / system_clock;
		if (system_clock * divisor != clock)
		{
			configreg |= 0x80000000;
			divisor = clock * 2 / system_clock;
		}
	}
	configreg |= (((divisor < 2) ? 2 : (divisor > 8) ? 8 : divisor) - 2) << 28;
	return configreg;   // (little endian: bit 15 clear)
}

void Mips3::vtlb_load(int entry, uint32_t count, uint32_t vaddr, uint32_t value)
{
	VtlbSlot &s = m_slots[entry];
	for (uint32_t i = 0; i < s.count; i++)
	{
		vtlb[(s.vpage + i) & 0xfffff] = 0;
		fast_vpage((s.vpage + i) & 0xfffff);
	}
	s.count = count;
	s.vpage = vaddr >> 12;
	value |= VT_FIXED;
	for (uint32_t i = 0; i < count; i++)
	{
		vtlb[(s.vpage + i) & 0xfffff] = value + (i << 12);
		fast_vpage((s.vpage + i) & 0xfffff);
	}
}

void Mips3::reset()
{
	nextpc = ~0u;
	memset(cf1, 0, sizeof(cf1));
	pc = 0xbfc00000;
	memset(cpr0, 0, sizeof(cpr0));
	cpr0[COP0_Status] = SR_BEV | SR_ERL;
	cpr0[COP0_Wired] = 0;
	cpr0[COP0_Compare] = 0xffffffff;
	cpr0[COP0_Count] = 0;
	cpr0[COP0_Config] = compute_config();
	cpr0[COP0_PRId] = 0x2300;   // R5000
	cpr0[COP0_LLAddr] = 0;
	llbit = 0;
	count_zero_time = total_cycles();
	compare_armed = 0;
	if (compare_timer) compare_timer->enable(false);
	ccr1[0] = 0x2300;
	for (int i = 0; i < TLB_ENTRIES; i++)
	{
		tlb[i].page_mask = 0;
		tlb[i].entry_hi = 0xffffffff;
		tlb[i].entry_lo[0] = 0xfffffff8;
		tlb[i].entry_lo[1] = 0xfffffff8;
		vtlb_load(2 * i + 0, 0, 0, 0);
		vtlb_load(2 * i + 1, 0, 0, 0);
	}
	vtlb_load(2 * TLB_ENTRIES + 0, (0xa0000000 - 0x80000000) >> 12, 0x80000000, 0x00000000 | VT_READ | VT_WRITE | VT_FETCH | VT_VALID);
	vtlb_load(2 * TLB_ENTRIES + 1, (0xc0000000 - 0xa0000000) >> 12, 0xa0000000, 0x00000000 | VT_READ | VT_WRITE | VT_FETCH | VT_VALID);
	random_zero_time = total_cycles();
	lladdr = 0;
	update_sr();
}

void Mips3::update_sr()
{
	const uint32_t sr = uint32_t(cpr0[COP0_Status]);
	user_check = (sr & SR_KSU_MASK) && !(sr & (SR_EXL | SR_ERL));
	// (the short way of the recompiled blocks knows no user mode: off while the check is on)
	if (user_check && !m_vnone) m_vnone.reset(new uintptr_t[1u << 20]());
	vr = user_check ? m_vnone.get() : m_vr.get();
	vw = user_check ? m_vnone.get() : m_vw.get();
	if (user_check && !m_lean.empty()) { clear_fast_slots(); lean_recheck = 1; }
}

void Mips3::add_hotspot(uint32_t hpc, uint32_t opcode, uint32_t cycles) { m_hotspots[hpc] = Hotspot{ opcode, cycles }; }

// ------------------------------------------------------------------ exceptions
void Mips3::generate_exception(int exception, uint32_t ipc)
{
	exc_counts[exception & 31]++;
	uint32_t offset = 0x180;
	if (exception == EXC_TLBLOAD_FILL || exception == EXC_TLBSTORE_FILL)
	{
		if (!(cpr0[COP0_Status] & SR_EXL))
			offset = 0;
		exception = (exception - EXC_TLBLOAD_FILL) + EXC_TLBLOAD;
	}
	const uint64_t prev_cause = cpr0[COP0_Cause];
	cpr0[COP0_Cause] = (cpr0[COP0_Cause] & 0x0000ff00) | (uint32_t(exception) << 2);
	if (exception == EXC_BADCOP)
		cpr0[COP0_Cause] |= uint64_t(badcop_value) << 28;
	if (!(cpr0[COP0_Status] & SR_EXL))
	{
		if (nextpc != ~0u)
		{
			cpr0[COP0_EPC] = uint32_t(ipc - 4);
			cpr0[COP0_Cause] |= 0x80000000;
		}
		else
			cpr0[COP0_EPC] = ipc;
		cpr0[COP0_Status] |= SR_EXL;
	}
	else
		cpr0[COP0_Cause] |= prev_cause & 0x80000000;
	nextpc = ~0u;
	pc = ((cpr0[COP0_Status] & SR_BEV) ? 0xbfc00200 : 0x80000000) + offset;
	update_sr();
}

void Mips3::generate_tlb_exception(int exception, uint32_t address, uint32_t ipc)
{
	cpr0[COP0_BadVAddr] = address;
	cpr0[COP0_Context] = (cpr0[COP0_Context] & 0xff800000) | ((address >> 9) & 0x007ffff0);
	cpr0[COP0_EntryHi] = (address & 0xffffe000) | (cpr0[COP0_EntryHi] & 0xff);
	generate_exception(exception, ipc);
}

void Mips3::address_error(int exception, uint32_t address, uint32_t ipc)
{
	cpr0[COP0_BadVAddr] = address;
	generate_exception(exception, ipc);
}

bool Mips3::check_irqs()
{
	const uint64_t sr = cpr0[COP0_Status];
	if ((cpr0[COP0_Cause] & sr & 0xfc00) && (sr & SR_IE) && !(sr & (SR_EXL | SR_ERL)))
	{
		generate_exception(EXC_INTERRUPT, pc);
		return true;
	}
	return false;
}

void Mips3::set_irq_line(int line, int state)
{
	if (line >= 0 && line <= 5)
	{
		if (state != msched::CLEAR) cpr0[COP0_Cause] |= 0x400u << line;
		else cpr0[COP0_Cause] &= ~uint64_t(0x400u << line);
	}
}

// ------------------------------------------------------------------ COP0
uint32_t Mips3::get_random_index()
{
	const uint32_t wired = cpr0[COP0_Wired] & 0x3f;
	if (wired < TLB_ENTRIES)
		return ((TLB_ENTRIES - 1) - (total_cycles() - random_zero_time) % (TLB_ENTRIES - wired)) & 0x3f;
	return TLB_ENTRIES - 1;
}

uint64_t Mips3::get_cop0_reg(int idx)
{
	if (idx == COP0_Count)
	{
		if (icount >= 1) icount -= 1; else icount = 0;   // MIPS3_COUNT_READ_CYCLES
		return uint32_t((total_cycles() - count_zero_time) / 2);
	}
	if (idx == COP0_Cause)
	{
		if (icount >= 1) icount -= 1; else icount = 0;   // MIPS3_CAUSE_READ_CYCLES
	}
	else if (idx == COP0_Random)
		return get_random_index();
	return cpr0[idx];
}

bool Mips3::set_cop0_reg(int idx, uint64_t val, uint32_t ipc)
{
	auto recount = [this]() {
		// mips3com_update_cycle_counting: re-time the compare interrupt after a Count or Compare write
		const bool timer_on = compare_timer->enabled();
		if (compare_armed || timer_on)
		{
			if (!compare_armed && compare_timer->remaining().is_zero())
				cpr0[COP0_Cause] |= 0x8000;
			const uint32_t count = uint32_t((total_cycles() - count_zero_time) / 2);
			const uint32_t compare = uint32_t(cpr0[COP0_Compare]);
			const uint32_t delta = compare - count;
			compare_armed = 0;
			compare_timer->adjust(cycles_to_attotime(uint64_t(delta) * 2));
		}
	};
	switch (idx)
	{
		case COP0_Cause:
		{
			const uint32_t wmask = 0x300;
			cpr0[COP0_Cause] = (cpr0[COP0_Cause] & ~uint64_t(wmask)) | (val & wmask);
			// MAME's DRC (checksoftints) takes a software interrupt as soon as Cause and Status unmask it, without looking at IE,
			// EXL or ERL: inside a handler it nests. The game's IRQ handlers wake their threads this way.
			const uint64_t sr = cpr0[COP0_Status];
			if (cpr0[COP0_Cause] & sr & 0x300)
			{
				uint32_t resume = ipc + 4;
				if (nextpc != ~0u) { resume = nextpc; nextpc = ~0u; }
				generate_exception(EXC_INTERRUPT, resume);
				return true;
			}
			return false;
		}
		case COP0_Status:
		{
			cpr0[idx] = val;
			update_sr();
			const uint64_t sr = cpr0[COP0_Status];
			if ((cpr0[COP0_Cause] & sr & 0xfc00) && (sr & SR_IE) && !(sr & (SR_EXL | SR_ERL)))
			{
				// MAME's interpreter takes it at once (check_irqs from set_cop0_reg): the pc is already the next instruction
				uint32_t resume = ipc + 4;
				if (nextpc != ~0u) { resume = nextpc; nextpc = ~0u; }
				generate_exception(EXC_INTERRUPT, resume);
				return true;
			}
			return false;
		}
		case COP0_Count:
			cpr0[idx] = val;
			count_zero_time = total_cycles() - (uint64_t(uint32_t(val)) * 2);
			recount();
			return false;
		case COP0_Compare:
			compare_armed = 1;
			cpr0[COP0_Cause] &= ~uint64_t(0x8000);
			cpr0[idx] = val & 0xffffffff;
			recount();
			return false;
		case COP0_PRId: return false;
		case COP0_PageMask: cpr0[idx] = val & 0x01ffe000; return false;
		case COP0_Index: cpr0[idx] = val & 0x3f; return false;
		case COP0_Wired: cpr0[idx] = val & 0x3f; random_zero_time = total_cycles(); return false;
		case COP0_EntryLo0: case COP0_EntryLo1: cpr0[idx] = val & 0x3fffffff; return false;
		case COP0_Context: case COP0_XContext: cpr0[idx] = val & ~uint64_t(0xf); return false;
		case COP0_WatchLo: cpr0[idx] = val & ~uint64_t(0x4); return false;
		case COP0_WatchHi: cpr0[idx] = val & 0xf; return false;
		case COP0_Config: cpr0[idx] = (cpr0[idx] & ~uint64_t(0x3f)) | (val & 0x3f); return false;
		case COP0_EntryHi:
			val &= 0xc00000ffffffe0ffull;
			if ((cpr0[idx] ^ val) & 0xff)
			{
				cpr0[idx] = val;
				for (int i = 0; i < TLB_ENTRIES; i++)
					if (!(tlb[i].entry_lo[0] & tlb[i].entry_lo[1] & TLB_GLOBAL))
						tlb_map_entry(i);
			}
			cpr0[idx] = val;
			return false;
		default:
			cpr0[idx] = val;
			return false;
	}
}

uint32_t Mips3::get_cop1_creg(int idx)
{
	if (idx == 31)
	{
		uint32_t result = uint32_t(ccr1[31]) & ~0xfe800000u;
		for (int i = 0; i < 8; i++)
			if (cf1[i]) result |= 1u << fcc_shift[i];
		return result;
	}
	return uint32_t(ccr1[idx]);
}

void Mips3::set_cop1_creg(int idx, uint32_t val)
{
	if (idx == 0) return;
	ccr1[idx] = val;
	if (idx == 31)
		for (int i = 0; i < 8; i++)
			cf1[i] = (val >> fcc_shift[i]) & 1;
}

// ------------------------------------------------------------------ TLB
void Mips3::tlb_map_entry(int index)
{
	const int current_asid = int(cpr0[COP0_EntryHi] & 0xff);
	const TlbEntry &e = tlb[index];
	const bool global = (e.entry_lo[0] & e.entry_lo[1] & TLB_GLOBAL) != 0;
	if (int(e.entry_hi & 0xff) != current_asid && !global)
	{
		vtlb_load(2 * index + 0, 0, 0, 0);
		vtlb_load(2 * index + 1, 0, 0, 0);
		return;
	}
	const uint32_t vpn = uint32_t(((e.entry_hi >> 13) & 0x07ffffff) << 1);
	if (vpn >= (1u << (32 - 12)))
	{
		vtlb_load(2 * index + 0, 0, 0, 0);
		vtlb_load(2 * index + 1, 0, 0, 0);
		return;
	}
	const uint32_t count = uint32_t((e.page_mask >> 13) & 0x3ffff) + 1;
	for (int which = 0; which < 2; which++)
	{
		const uint32_t effvpn = vpn + count * which;
		const uint64_t lo = e.entry_lo[which];
		const uint32_t pfn = uint32_t(lo >> 6) & 0x00ffffff;
		uint32_t flags = 0;
		if (lo & 2)
		{
			flags |= VT_VALID | VT_READ | VT_FETCH;
			if (lo & 4) flags |= VT_WRITE;
		}
		if ((uint64_t(effvpn) + count) <= (1u << 20) &&
			((effvpn + count) <= (0x80000000u >> 12) || effvpn >= (0xc0000000u >> 12)))
			vtlb_load(2 * index + which, count, effvpn << 12, (pfn << 12) | flags);
		else
			vtlb_load(2 * index + which, 0, 0, 0);
	}
}

void Mips3::tlb_write_common(int index)
{
	if (index < TLB_ENTRIES)
	{
		TlbEntry &e = tlb[index];
		e.page_mask = cpr0[COP0_PageMask];
		e.entry_hi = cpr0[COP0_EntryHi] & ~(e.page_mask & 0x000000007fffe000ull);
		const uint64_t global = cpr0[COP0_EntryLo0] & cpr0[COP0_EntryLo1] & TLB_GLOBAL;
		e.entry_lo[0] = (cpr0[COP0_EntryLo0] & ~uint64_t(TLB_GLOBAL)) | global;
		e.entry_lo[1] = (cpr0[COP0_EntryLo1] & ~uint64_t(TLB_GLOBAL)) | global;
		tlb_map_entry(index);
	}
}

void Mips3::tlbr()
{
	const uint32_t index = cpr0[COP0_Index] & 0x3f;
	if (index < TLB_ENTRIES)
	{
		cpr0[COP0_PageMask] = tlb[index].page_mask;
		cpr0[COP0_EntryHi] = tlb[index].entry_hi;
		cpr0[COP0_EntryLo0] = tlb[index].entry_lo[0];
		cpr0[COP0_EntryLo1] = tlb[index].entry_lo[1];
	}
}
void Mips3::tlbwi() { tlb_write_common(cpr0[COP0_Index] & 0x3f); }
void Mips3::tlbwr() { tlb_write_common(get_random_index()); }
void Mips3::tlbp()
{
	int index;
	for (index = 0; index < TLB_ENTRIES; index++)
	{
		const TlbEntry &e = tlb[index];
		const uint64_t mask = ~((e.page_mask >> 13) & 0x3ffff) << 13;
		if ((e.entry_hi & mask) == (cpr0[COP0_EntryHi] & mask))
			if ((e.entry_hi & 0xff) == (cpr0[COP0_EntryHi] & 0xff) || ((e.entry_lo[0] & e.entry_lo[1]) & TLB_GLOBAL))
				break;
	}
	cpr0[COP0_Index] = (index != TLB_ENTRIES) ? uint64_t(index) : 0x80000000ull;
}

// ------------------------------------------------------------------ memory, slow path
uint32_t Mips3::read32_slow(uint32_t pa, uint32_t mask)
{
	if (on_slow_access) on_slow_access(pc - 4);
	return bus.read32 ? bus.read32(pa, mask) : 0xffffffff;
}

void Mips3::write32_slow(uint32_t pa, uint32_t data, uint32_t mask)
{
	if (on_slow_access) on_slow_access(pc - 4);
	if (uint8_t *p = m_wfast_saved[pa >> 12])
	{
		// a page with recompiled code: written as memory, and its blocks are checked again
		uint32_t t; memcpy(&t, p + (pa & 0xfff), 4);
		const uint32_t n = (t & ~mask) | (data & mask);
		if (n != t)
		{
			memcpy(p + (pa & 0xfff), &n, 4);
			code_page_written(pa >> 12);
		}
		return;
	}
	if (bus.write32) bus.write32(pa, data, mask);
}

bool Mips3::fetch(uint32_t va, uint32_t &op)
{
	const uint32_t e = vtlb[va >> 12];
	if (!(e & VT_FETCH) || (va & 3)) return false;
	const uint32_t pa = (e & ~0xfffu) | (va & 0xfff);
	if (uint8_t *p = rfast[pa >> 12]) memcpy(&op, p + (pa & 0xfff), 4);
	else op = read32_slow(pa, 0xffffffff);
	return true;
}

// ------------------------------------------------------------------ the interpreter
int Mips3::exec_one(uint32_t op, uint32_t ipc)
{
	switch (decode(op))
	{
#define MIPS_CASE(n) case Op::n: return i_##n(*this, op, ipc);
		MIPS_HANDLERS(MIPS_CASE)
#undef MIPS_CASE
		default: return R_OK;
	}
}

void Mips3::interpret_block(int cycles_before)
{
	// the cycles of the block go to icount at its end, as MAME's DRC subtracts them at the branch (generate_update_cycles):
	// a device read inside the block sees the time of the block's start (plus what devices ate), as on MAME
	int cycles = cycles_before;
	struct Flush { Mips3 &c; int &n; ~Flush() { c.icount -= n; } } flush{ *this, cycles };
	for (;;)
	{
		const uint32_t ipc = pc;
		uint32_t op;
		if (!fetch(ipc, op))
		{
			if (ipc & 3) address_error(EXC_ADDRLOAD, ipc, ipc);
			else generate_tlb_exception((vtlb[ipc >> 12] & VT_FIXED) ? EXC_TLBLOAD : EXC_TLBLOAD_FILL, ipc, ipc);
			cycles++;
			return;
		}
		if (on_block_start && ipc == pc) {}
		pc = ipc + 4;
		const int res = exec_one(op, ipc);
		cycles++;
		insns_interpreted++;
		if (!m_hotspots.empty())
		{
			auto h = m_hotspots.find(ipc);
			if (h != m_hotspots.end() && h->second.opcode == op) cycles += int(h->second.cycles);
		}
		if (res == R_EXC) return;
		const Flow f = flow_of(op);
		if (f == Flow::none) continue;
		if (res == R_NULLIFY) { pc = ipc + 8; return; }
		// the delay slot
		const uint32_t dpc = ipc + 4;
		uint32_t dop;
		if (!fetch(dpc, dop))
		{
			if (dpc & 3) address_error(EXC_ADDRLOAD, dpc, dpc);
			else generate_tlb_exception((vtlb[dpc >> 12] & VT_FIXED) ? EXC_TLBLOAD : EXC_TLBLOAD_FILL, dpc, dpc);
			cycles++;
			return;
		}
		pc = dpc + 4;
		const int r2 = exec_one(dop, dpc);
		cycles++;
		insns_interpreted++;
		if (!m_hotspots.empty())
		{
			auto h = m_hotspots.find(dpc);
			if (h != m_hotspots.end() && h->second.opcode == dop) cycles += int(h->second.cycles);
		}
		if (r2 == R_EXC) return;
		if (nextpc != ~0u) { pc = nextpc; nextpc = ~0u; }
		return;
	}
}

void Mips3::interpret_delay_slot(int cycles_before)
{
	const uint32_t dpc = pc;
	uint32_t dop;
	int cycles = cycles_before + 1;
	if (!fetch(dpc, dop))
	{
		if (dpc & 3) address_error(EXC_ADDRLOAD, dpc, dpc);
		else generate_tlb_exception((vtlb[dpc >> 12] & VT_FIXED) ? EXC_TLBLOAD : EXC_TLBLOAD_FILL, dpc, dpc);
		icount -= cycles;
		return;
	}
	pc = dpc + 4;
	const int r = exec_one(dop, dpc);
	insns_interpreted++;
	if (!m_hotspots.empty())
	{
		auto h = m_hotspots.find(dpc);
		if (h != m_hotspots.end() && h->second.opcode == dop) cycles += int(h->second.cycles);
	}
	if (r != R_EXC && nextpc != ~0u) { pc = nextpc; nextpc = ~0u; }
	icount -= cycles;
}

void Mips3::run(int)
{
	check_irqs();
	if (!m_lean.empty())
	{
		// (with an overclock, or with blocks that may not chain: every lean block comes back to the loop below)
		if (use_blocks && chain && overclock_q4 <= 4) { run_lean(); return; }
	}
	// (MAME's DRC leaves when the count goes below zero after a sequence: COND_S, so a count of 0 runs one more)
	while (icount >= 0)
	{
		if (!stopped_reason.empty()) { icount = -1; break; }
		// (the hooks' addresses as 64 bits: most blocks need no look into the table)
		if ((m_hook_bits >> ((pc >> 2) & 63)) & 1)
		{
			auto h = m_pc_hooks.find(pc);
			if (h != m_pc_hooks.end()) h->second(*this);
		}
		block_before = icount;
		slice_break = 0;
		block_fn f = use_blocks ? find_block(pc) : nullptr;
		if (f)
		{
			// (a lean block's: every block comes back here; the count goes up again between blocks, so the last one's cycles go)
			lean_bias = m_lean.empty() ? 0 : kLeanBias; lean_pre = 0; lean_recheck = 0;
			f(*this);
			blocks_run++;
			if (resume)
			{
				// (the block's rest the full way: the same instructions, no block's end in between, and the cycles of
				// the whole block taken at its end - a device sees the time of the block's start, as in a block that
				// runs through)
				const uint32_t how = resume & 3;
				const int done = int(resume >> 2);
				resume = 0;
				side_exits++;
				if (how == 2) interpret_delay_slot(done); else interpret_block(done);
			}
		}
		else
		{
			if (on_block_start) on_block_start(pc);
			interpret_block();
		}
		// (the block cost 4 / q4 of its cycles: the rest back to the slice; a chunk that ran several blocks has done it for
		// all but its last)
		block_end(*this);
		if (checkints) { checkints = false; check_irqs(); }
	}
}

// ------------------------------------------------------------------ recompiled blocks
void Mips3::register_blocks(const Block *blocks, size_t n)
{
	for (size_t i = 0; i < n; i++)
	{
		auto it = m_blocks.find(blocks[i].pc);
		if (it == m_blocks.end()) m_blocks.emplace(blocks[i].pc, BlockRef{ &blocks[i], 0, -1 });
		else
		{
			// a second block of this address: kept in the chain, the one whose words memory holds is used
			m_alt.push_back(BlockRef{ &blocks[i], 0, it->second.alt });
			it->second.alt = int(m_alt.size() - 1);
		}
	}
	clear_fast_slots();
	if (!s_chain_owner) s_chain_owner = this;
	chain = s_chain_owner == this;
	unchain_all();
}

// ------------------------------------------------------------------ the lean generator's blocks (mips3_lean.h)
void Mips3::register_lean(const LeanChunk *chunks, size_t n, uint32_t ram_size)
{
	for (size_t i = 0; i < n; i += chunks[i].parts) { m_lean[chunks[i].chain] = LeanState{ &chunks[i], 0 }; m_lean_top = std::max(m_lean_top, chunks[i].top); }
	m_lean_ram_size = ram_size;
	lean_map();
}

// the RAM at 80000000 in one piece of host memory, or not
void Mips3::lean_map()
{
	lean_ram = nullptr;
	if (!m_lean_ram_size || !rfast[0]) return;
	for (uint32_t p = 0; p < m_lean_ram_size >> 12; p++)
		if (rfast[p] != rfast[0] + (size_t(p) << 12)) return;
	lean_ram = reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t>(rfast[0]) - uintptr_t(0x80000000u));
}

void Mips3::lean_protected(uint32_t page)
{
	if (!m_lean_top || page < (m_lean_top >> 12) || page >= (m_lean_ram_size >> 12)) return;
	if (m_lean_high.empty())
	{
		for (auto &l : m_lean) if (l.second.c->top) l.second.state = 0;
		clear_fast_slots();
		lean_recheck = 1;
	}
	m_lean_high.push_back(page);
}

// all of a chunk's words compared with memory, its pages protected as a block's are (check_block)
bool Mips3::lean_good(const uint8_t *chain)
{
	auto it = m_lean.find(chain);
	if (it == m_lean.end()) return false;
	LeanState &s = it->second;
	if (s.c->top && !m_lean_high.empty())
	{
		const std::vector<uint32_t> high = std::move(m_lean_high);
		m_lean_high.clear();
		for (uint32_t page : high) code_page_written(page);
	}
	if (s.state == 0)
	{
		bool good = lean_ram != nullptr && !user_check;
		for (uint32_t n = 0; n < s.c->parts && good; n++)
		{
			const LeanChunk &k = s.c[n];
			for (uint32_t i = 0; i < k.words && good; i++)
			{
				uint32_t w;
				if (!fetch(k.pc + 4 * i, w) || w != k.code[i]) good = false;
			}
			for (const auto &h : m_pc_hooks)
				if (h.first - k.pc < 4 * k.words && std::find(s.c->hooks, s.c->hooks + s.c->nhooks, h.first) == s.c->hooks + s.c->nhooks) good = false;
		}
		s.state = good ? 1 : -1;
		for (uint32_t n = 0; n < s.c->parts && good; n++)
		{
			const LeanChunk &k = s.c[n];
			for (uint32_t i = 0; i < k.words; i++)
			{
				uint32_t pa;
				if (i && ((k.pc + 4 * i) & 0xfff)) continue;   // (once a page)
				if (!translate_fetch(k.pc + 4 * i, pa)) continue;
				const uint32_t page = pa >> 12;
				m_page_lean[page].push_back(chain);
				if (wfast[page]) { m_wfast_saved[page] = wfast[page]; wfast[page] = nullptr; fast_ppage(page); lean_protected(page); }
			}
		}
	}
	return s.state > 0;
}

// a chunk to be looked at again: its blocks' slots go, too
void Mips3::lean_unknown(LeanState &s)
{
	if (s.state == 0) return;
	s.state = 0;
	for (uint32_t n = 0; n < s.c->parts; n++)
		for (uint32_t i = 0; i < s.c[n].words; i++)
		{
			const uint32_t bpc = s.c[n].pc + 4 * i;
			FastSlot &slot = m_fast[(bpc >> 2) & (kFastSlots - 1)];
			if ((slot.pc & ~3u) == bpc) slot = FastSlot{ ~0u, nullptr };
		}
	lean_recheck = 1;
}

// The run loop of the lean blocks at the board's own clock: what run() does for each block, less what only the overclock
// and the other generator's blocks need.
void Mips3::run_lean()
{
	while (icount >= 0)
	{
		uint32_t at = pc;
		const FastSlot *slot = &m_fast[(at >> 2) & (kFastSlots - 1)];
		uint32_t tag = slot->pc ^ at;
		block_fn f = slot->fn;
		if (MIPS_EXPECT(tag != 0 || (at & 3), 0))   // (a block not looked up yet, one with a hook or the bias, a jump to an odd address)
		{
			// (the hook first: it may change pc, and memory)
			if ((m_hook_bits >> ((at >> 2) & 63)) & 1)
			{
				auto h = m_pc_hooks.find(at);
				if (h != m_pc_hooks.end()) { h->second(*this); at = pc; slot = &m_fast[(at >> 2) & (kFastSlots - 1)]; }
			}
			f = find_block(at);
			tag = f ? (slot->pc ^ at) & SLOT_LOOSE : 0;
		}
		if (MIPS_EXPECT(f != nullptr, 1))
		{
			lean_bias = tag ? kLeanBias : 0;
			lean_recheck = 0;
			lean_pre = 0;
			f(*this);
			if (MIPS_EXPECT(resume != 0, 0))
			{
				const uint32_t how = resume & 3;
				const int done = int(resume >> 2);
				resume = 0;
				side_exits++;
				if (how == 2) interpret_delay_slot(done); else interpret_block(done);
			}
		}
		else
		{
			if (!stopped_reason.empty()) { icount = -1; break; }
			if (on_block_start) on_block_start(at);
			interpret_block();
		}
		if (MIPS_EXPECT(checkints, 0)) { checkints = false; check_irqs(); }
	}
	block_before = icount;
}

std::vector<std::pair<uintptr_t, uint32_t>> Mips3::chunk_functions() const
{
	std::unordered_map<uintptr_t, uint32_t> low;
	auto add = [&](const Block &b) {
		if (!b.fn) return;
		auto [it, fresh] = low.emplace(reinterpret_cast<uintptr_t>(b.fn), b.pc);
		if (!fresh && b.pc < it->second) it->second = b.pc;
	};
	for (const auto &b : m_blocks) add(*b.second.b);
	for (const BlockRef &b : m_alt) add(*b.b);
	std::vector<std::pair<uintptr_t, uint32_t>> v(low.begin(), low.end());
	std::sort(v.begin(), v.end());
	return v;
}

bool Mips3::translate_fetch(uint32_t va, uint32_t &pa)
{
	const uint32_t e = vtlb[va >> 12];
	if (!(e & VT_FETCH)) return false;
	pa = (e & ~0xfffu) | (va & 0xfff);
	return true;
}

// a block's words compared with memory when it is first used (state 0); the same: its pages are protected, so that a
// write there makes it checked again (code_page_written)
bool Mips3::check_block(BlockRef &ref)
{
	if (ref.state == 0)
	{
		const Block &b = *ref.b;
		bool same = true;
		for (uint32_t i = 0; i < b.words && same; i++)
		{
			uint32_t w;
			if (!fetch(b.pc + 4 * i, w) || w != b.code[i]) same = false;
		}
		ref.state = same ? 1 : -1;
		if (same)
			for (uint32_t i = 0; i < b.words; i++)
			{
				uint32_t pa;
				if (!translate_fetch(b.pc + 4 * i, pa)) continue;
				const uint32_t page = pa >> 12;
				auto &list = m_page_blocks[page];
				if (list.empty() || list.back() != b.pc) list.push_back(b.pc);
				if (wfast[page]) { m_wfast_saved[page] = wfast[page]; wfast[page] = nullptr; fast_ppage(page); lean_protected(page); }
			}
	}
	return ref.state > 0;
}

block_fn Mips3::find_block(uint32_t bpc)
{
	if (m_blocks.empty()) return nullptr;
	FastSlot &slot = m_fast[(bpc >> 2) & (kFastSlots - 1)];
	if ((slot.pc & ~3u) == bpc) return slot.fn;
	if (!m_lean.empty() && (!lean_ram || user_check)) return nullptr;   // (interpreted: a lean block knows neither)
	auto it = m_blocks.find(bpc);
	if (it == m_blocks.end())
	{
		blocks_missing++;
		if (strict && stopped_reason.empty())
		{
			char buf[96];
			snprintf(buf, sizeof(buf), "no recompiled block at %08X", bpc);
			stopped_reason = buf;
		}
		return nullptr;
	}
	const Block *found = nullptr;
	for (BlockRef *ref = &it->second; ref; ref = ref->alt >= 0 ? &m_alt[size_t(ref->alt)] : nullptr)
		if (check_block(*ref)) { found = ref->b; break; }
	if (!found)
	{
		blocks_missing++;
		if (strict && stopped_reason.empty())
		{
			char buf[96];
			snprintf(buf, sizeof(buf), "the code at %08X differs from its recompiled block", bpc);
			stopped_reason = buf;
		}
		return nullptr;
	}
	if (!m_lean.empty())
	{
		slot = FastSlot{ bpc | (found->chain && lean_good(found->chain) ? 0u : uint32_t(SLOT_LOOSE)) | (m_pc_hooks.count(bpc) ? uint32_t(SLOT_HOOK) : 0u), found->fn };
		return found->fn;
	}
	slot = FastSlot{ bpc, found->fn };
	// (from now on a branch to it inside its chunk needs no run loop; not with a hook there: the run loop calls it)
	if (found->chain && s_chain_owner == this && !m_pc_hooks.count(bpc)) *found->chain = 1;
	return found->fn;
}

void Mips3::clear_fast_maps()
{
	for (uint32_t p = 0; p < (1u << 20); p++) { rfast[p] = nullptr; wfast[p] = nullptr; m_wfast_saved[p] = nullptr; m_vr[p] = 0; m_vw[p] = 0; }
	m_page_blocks.clear();
	for (auto &b : m_blocks) b.second.state = 0;
	for (BlockRef &b : m_alt) b.state = 0;
	unchain_all();
	for (auto &l : m_lean) l.second.state = 0;
	m_page_lean.clear();
	m_lean_high.clear();
	lean_ram = nullptr;
	lean_recheck = 1;
	clear_fast_slots();
}

void Mips3::code_page_written(uint32_t ppage)
{
	if (auto l = m_page_lean.find(ppage); l != m_page_lean.end())
	{
		for (const uint8_t *c : l->second) lean_unknown(m_lean[c]);
		m_page_lean.erase(l);
		lean_recheck = 1;
		if (m_page_blocks.find(ppage) == m_page_blocks.end() && m_wfast_saved[ppage]) { wfast[ppage] = m_wfast_saved[ppage]; m_wfast_saved[ppage] = nullptr; fast_ppage(ppage); }
	}
	auto it = m_page_blocks.find(ppage);
	if (it == m_page_blocks.end()) return;
	for (uint32_t bpc : it->second)
	{
		auto b = m_blocks.find(bpc);
		if (b != m_blocks.end())
			for (BlockRef *ref = &b->second; ref; ref = ref->alt >= 0 ? &m_alt[size_t(ref->alt)] : nullptr)
			{
				ref->state = 0;
				if (ref->b->chain && s_chain_owner == this) *ref->b->chain = 0;
			}
		FastSlot &slot = m_fast[(bpc >> 2) & (kFastSlots - 1)];
		if ((slot.pc & ~3u) == bpc) slot = FastSlot{ ~0u, nullptr };
	}
	m_page_blocks.erase(it);
	if (m_wfast_saved[ppage]) { wfast[ppage] = m_wfast_saved[ppage]; m_wfast_saved[ppage] = nullptr; fast_ppage(ppage); }
}

} // namespace mips
