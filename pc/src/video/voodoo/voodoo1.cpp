// voodoo1_device (voodoo1.h): MAME's voodoo_1_device with its screen and the owner's hooks, and the draw sink's calls.
#include "voodoo1.h"
#include "voodoo.h"
#include "../../emu/ring_worker.h"

namespace mvd {

//-------------------------------------------------
//  the draw sink's calls (declared in voodoo.h by the port script)
//-------------------------------------------------

void voodoo_1_device::sink_state(::voodoo_draw_state &st)
{
	st.fbi_regs = m_reg.subset(0);
	st.tmu_regs[0] = BIT(m_chipmask, 1) ? m_tmu[0].regs().subset(0) : nullptr;
	st.tmu_regs[1] = BIT(m_chipmask, 2) ? m_tmu[1].regs().subset(0) : nullptr;
	st.fbram = m_fbram;
	st.fbmask = m_fbmask;
	// texture RAM follows the frame buffer (device_start: separate frame buffer and texture RAM, Voodoo 1)
	u8 *const tmu0 = m_fbram + m_fbmem_in_mb * 1024 * 1024;
	st.tmu_ram[0] = BIT(m_chipmask, 1) ? tmu0 : nullptr;
	st.tmu_mask[0] = m_tmumem0_in_mb * 1024 * 1024 - 1;
	st.tmu_ram[1] = BIT(m_chipmask, 2) ? tmu0 + m_tmumem0_in_mb * 1024 * 1024 : nullptr;
	st.tmu_mask[1] = m_tmumem1_in_mb ? m_tmumem1_in_mb * 1024 * 1024 - 1 : 0;
	u32 const drawbuf = m_reg.fbz_mode().draw_buffer();
	st.draw_offset = (drawbuf == 0) ? m_rgboffs[m_frontbuf] : (drawbuf == 1) ? m_rgboffs[m_backbuf] : ~0u;
	st.aux_offset = m_auxoffs;
	st.rowpixels = m_renderer->rowpixels();
	st.yorigin = m_renderer->yorigin();
	st.frontbuf = m_frontbuf;
	st.backbuf = m_backbuf;
	for (int i = 0; i < 3; i++)
		st.rgb_offset[i] = m_rgboffs[i];
	st.fogblend = m_renderer->fogblend();
	st.fogdelta = m_renderer->fogdelta();
	st.fogdelta_mask = m_renderer->fogdelta_mask();
	st.bilinear_mask = m_renderer->bilinear_mask();
	st.clut = reinterpret_cast<const u32 *>(m_clut.data());
}

// the texture of a TMU as the rasterizer decoded it
static void sink_texture(::voodoo_triangle_setup::tmu_setup &t, voodoo::rasterizer_texture const *tex)
{
	t.lookup = reinterpret_cast<const uint32_t *>(tex->sink_lookup());
	for (int i = 0; i < 9; i++)
		t.lodoffset[i] = tex->sink_lodoffset()[i];
	t.ram_mask = tex->sink_mask();
	tex->sink_lod(t.lodmin, t.lodmax, t.lodbias, t.lodmask, t.wmask, t.hmask);
	tex->sink_detail(t.detailscale, t.detailmax, t.detailbias);
}

void voodoo_1_device::sink_triangle(voodoo::poly_data const &poly, voodoo::voodoo_renderer::vertex_t const *vert)
{
	::voodoo_draw_state st;
	sink_state(st);
	::voodoo_triangle_setup s;
	for (int i = 0; i < 3; i++)
	{
		s.vx[i] = vert[i].x;
		s.vy[i] = vert[i].y;
	}
	s.ax = poly.ax; s.ay = poly.ay;
	s.startr = poly.startr; s.startg = poly.startg; s.startb = poly.startb; s.starta = poly.starta;
	s.drdx = poly.drdx; s.dgdx = poly.dgdx; s.dbdx = poly.dbdx; s.dadx = poly.dadx;
	s.drdy = poly.drdy; s.dgdy = poly.dgdy; s.dbdy = poly.dbdy; s.dady = poly.dady;
	s.startz = poly.startz; s.dzdx = poly.dzdx; s.dzdy = poly.dzdy;
	s.startw = poly.startw; s.dwdx = poly.dwdx; s.dwdy = poly.dwdy;
	s.tmu[0] = { poly.tex0 != nullptr, poly.starts0, poly.startt0, poly.startw0, poly.ds0dx, poly.dt0dx, poly.dw0dx, poly.ds0dy, poly.dt0dy, poly.dw0dy };
	s.tmu[1] = { poly.tex1 != nullptr, poly.starts1, poly.startt1, poly.startw1, poly.ds1dx, poly.dt1dx, poly.dw1dx, poly.ds1dy, poly.dt1dy, poly.dw1dy };
	if (!s.tmu[0].enabled)
		s.tmu[0] = {};
	else
		sink_texture(s.tmu[0], poly.tex0);
	if (!s.tmu[1].enabled)
		s.tmu[1] = {};
	else
		sink_texture(s.tmu[1], poly.tex1);
	for (int t = 0; t < 2; t++)
	{
		// (the register if something else has written it since: the float is what was cut off to it)
		auto exact = [](float f, s64 reg) { const double v = double(f) * 4294967296.0; return std::fabs(v - double(reg)) < 1.0 ? v : double(reg); };
		auto &u = s.tmu[t];
		u.exact_startw = exact(m_sink_w[t][0], u.startw); u.exact_dwdx = exact(m_sink_w[t][1], u.dwdx); u.exact_dwdy = exact(m_sink_w[t][2], u.dwdy);
	}
	s.color0 = poly.color0; s.color1 = poly.color1; s.chromakey = poly.chromakey; s.chromarange = poly.chromarange;
	s.fogcolor = poly.fogcolor; s.zacolor = poly.zacolor; s.stipple = poly.stipple; s.alpharef = poly.alpharef;
	s.clipleft = poly.clipleft; s.clipright = poly.clipright; s.cliptop = poly.cliptop; s.clipbottom = poly.clipbottom;
	s.generic = poly.raster.generic();
	s.fbzcp = poly.raster.fbzcp().raw();
	s.alphamode = poly.raster.alphamode().raw();
	s.fogmode = poly.raster.fogmode().raw();
	s.fbzmode = poly.raster.fbzmode().raw();
	s.texmode0 = poly.raster.texmode0().raw();
	s.texmode1 = poly.raster.texmode1().raw();
	m_draw_sink->triangle(st, s);
}

void voodoo_1_device::sink_fastfill(voodoo::poly_data const &poly)
{
	::voodoo_draw_state st;
	sink_state(st);
	m_draw_sink->fastfill(st, poly.raster.fbzmode().raw(), poly.clipleft, poly.clipright, poly.cliptop, poly.clipbottom, poly.color1, poly.zacolor);
}

void voodoo_1_device::sink_lfb_write(offs_t offset, u32 data, u32 mem_mask)
{
	::voodoo_draw_state st;
	sink_state(st);
	m_draw_sink->lfb_write(st, offset, data, mem_mask);
}

void voodoo_1_device::sink_texture_write(offs_t offset, u32 data)
{
	::voodoo_draw_state st;
	sink_state(st);
	m_draw_sink->texture_write(st, BIT(offset, 19, 2), offset, data);
}

void voodoo_1_device::sink_texture_dest(int tmu, u8 const *dest, u32 bytes)
{
	const u8 *base = m_fbram + (m_fbmem_in_mb + (tmu ? m_tmumem0_in_mb : 0)) * 1024 * 1024;
	if (dest >= base) m_draw_sink->texture_written(tmu, u32(dest - base), bytes);
}

void voodoo_1_device::sink_swap()
{
	::voodoo_draw_state st;
	sink_state(st);
	m_draw_sink->swap(st);
}

} // namespace mvd


//-------------------------------------------------
//  voodoo1_device
//-------------------------------------------------

struct voodoo1_device::impl : public mvd::voodoo_1_device
{
	impl(uint32_t clock) : voodoo_1_device(m_config, "voodoo", nullptr, clock) {}

	static inline mvd::machine_config m_config;

	using voodoo_1_device::device_start;
	using voodoo_1_device::device_reset;
	using voodoo_1_device::m_draw_sink;
	using voodoo_1_device::renderer;
	using voodoo_1_device::sink_state;
	using voodoo_1_device::m_fbram;
	using voodoo_1_device::m_fbmem_in_mb;
	using voodoo_1_device::m_tmumem0_in_mb;
	using voodoo_1_device::m_tmumem1_in_mb;
	using voodoo_1_device::m_chipmask;
	using voodoo_1_device::m_reg;
	using voodoo_1_device::m_regtable;
	using voodoo_1_device::operation_pending;
	using voodoo_1_device::flush_fifos;

	bool picture = true;

	// (split) how many writes from now on certainly cannot stall the CPU (add_to_fifo), whatever the chip's time
	int credit() const
	{
		if (int(m_stall_state) != 0) return 0;
		if (!m_reg.fbi_init0().stall_pcie_for_hwm()) return 1 << 30;
		const int pci = m_pci_fifo.items() / 2, pci_left = m_pci_fifo.space() / 2 - int(m_reg.fbi_init0().pci_fifo_lwm()) - 1;
		if (!m_reg.fbi_init0().enable_memory_fifo()) return std::max(pci_left, 0);
		const int left = int(memory_fifo_free()) - 32 * int(m_reg.fbi_init0().memory_fifo_hwm()) - pci - 1;
		// (everything may go on to the memory FIFO, and does before the PCI FIFO is that full)
		if (m_reg.fbi_init0().lfb_to_memory_fifo() && m_reg.fbi_init0().texmem_to_memory_fifo() && m_reg.fbi_init4().memory_fifo_lwm() > m_reg.fbi_init0().pci_fifo_lwm())
			return std::max(left, 0);
		return std::max(std::min(left, pci_left), 0);
	}
};

// the chip's thread (voodoo1_device::set_thread)
struct voodoo1_device::split : voodoo_thread_port
{
	alignas(64) impl &dev;                                  // (the thread's: apart from what the caller writes)
	const int64_t cycle;                                    // attoseconds
	alignas(64) thread_stats st;
	bool remap = false;

	split(impl &d, msched::exec_device &c, int core) : voodoo_thread_port(c, core, [this](const uint64_t &it) { run(it); }), dev(d), cycle(c.cycles_to_attotime(1).m_attoseconds)
	{
		for (uint32_t r = 0; r < 256; r++) postable[r] = dev.m_regtable[r].is_fifo();
		remap = !dev.m_reg.fbi_init3().tri_register_remap();
		refresh();
	}

	// (the thread's)
	void run(uint64_t it)
	{
		const uint32_t offset = uint32_t(it) >> 10, since = uint32_t(it) & 1023, data = uint32_t(it >> 32);
		msched::attotime &t = dev.machine().worker_time;
		int64_t more = since;
		if (offset == kSpecial)
		{
			if (since == 0) { t = bases[data]; return; }
			more = data;
		}
		t.m_attoseconds += more * cycle;                    // (as exec_device::cycles_to_attotime for less than a second)
		if (t.m_attoseconds >= msched::ATTOSECONDS_PER_SECOND) { t.m_attoseconds -= msched::ATTOSECONDS_PER_SECOND; t.m_seconds++; }
		if (offset == kSpecial) return;
		dev.machine().worker = true;
		dev.write(offset, data, 0xffffffffu);
	}
	// (the caller's, the thread idle) what the next writes may do
	void refresh()
	{
		credit = dev.credit();
		if (const bool r = dev.m_reg.fbi_init3().tri_register_remap(); r != remap)
		{
			remap = r;
			for (uint32_t i = 0; i < 256; i++) postable[256 + i] = dev.m_regtable[r ? mvd::voodoo::voodoo_regs::alias(i) : i].is_fifo();
		}
	}
	void settle()
	{
		if (idle) return;
		st.waits++;
		ring.sync();
		dev.machine().worker = false;
		idle = true;
		refresh();
	}
};

voodoo1_device::voodoo1_device(int fbmem_mb, int tmu0_mb, int tmu1_mb, uint32_t clock)
	: m(std::make_unique<impl>(clock))
{
	m->set_fbmem(fbmem_mb);
	m->set_tmumem(tmu0_mb, tmu1_mb);
}

voodoo1_device::~voodoo1_device() = default;

void voodoo1_device::set_scheduler(msched::scheduler *sched, msched::exec_device *cpu)
{
	m->machine().sched = sched;
	m->machine().cpu = cpu;
}

void voodoo1_device::set_status_cycles(uint32_t cycles) { m->set_status_cycles(cycles); }
void voodoo1_device::set_vretrace_cycles(uint32_t cycles) { m->set_vretrace_cycles(cycles); }
void voodoo1_device::set_pixel_time(uint32_t num, uint32_t den) { settle(); m->set_pixel_time(num, den); }
void voodoo1_device::set_work_time(uint32_t num, uint32_t den) { settle(); m->set_work_time(num, den); }

void voodoo1_device::set_screen_defaults(int width, int height, uint32_t refresh_hz)
{
	m_scr_w = width;
	m_scr_h = height;
	m_scr_hz = refresh_hz;
}

void voodoo1_device::device_start()
{
	auto &machine = m->machine();
	machine.log = [this](const char *text) { if (log_cb) log_cb(text); };

	// the hooks: forwarders, so the owner's functions can change later
	m->vblank_callback().set([this](int state) { if (vblank_cb) vblank_cb(state); });
	m->pciint_callback().set([this](int state) { if (pciint_cb) pciint_cb(state); });
	if (stall_cb)
		m->stall_callback().set([this](int state) { if (stall_cb) stall_cb(state); });

	// the screen first (MAME: SCREEN with set_refresh_hz / set_size / set_visarea), then the device
	auto &screen = m->screen();
	screen.configure_cb = [this]() { if (screen_changed_cb) screen_changed_cb(); };
	screen.frame_cb = [this]() { if (frame_cb) frame_cb(); };
	screen.update_fn = [this](mvd::bitmap_rgb32 &bitmap, const mvd::rectangle &cliprect) -> uint32_t
	{
		if (!m->picture)
		{
			// (what the update does to the device, without the picture)
			if (!m->m_reg.fbi_init1().software_blank() && m->operation_pending()) m->flush_fifos(m->machine().time());
			return mvd::UPDATE_HAS_NOT_CHANGED;
		}
		// voodoo_pci_device::screen_update
		return m->update(bitmap, cliprect) ? 0 : mvd::UPDATE_HAS_NOT_CHANGED;
	};
	screen.start(m_scr_w, m_scr_h, mvd::rectangle(0, m_scr_w - 1, 0, m_scr_h - 1), msched::attotime(0, msched::HZ_TO_ATTOSECONDS(m_scr_hz)));

	m->device_start();
}

void voodoo1_device::device_reset() { settle(); m->device_reset(); if (m_split) m_split->refresh(); }

uint32_t voodoo1_device::read(uint32_t offset, uint32_t mem_mask)
{
	settle();
	const uint32_t v = m->read(offset, mem_mask);
	if (m_split) m_split->refresh();
	return v;
}
void voodoo1_device::write(uint32_t offset, uint32_t data, uint32_t mem_mask)
{
	if (m_split)
	{
		if (mem_mask == 0xffffffffu)
		{
			if (m_split->post(offset, data)) return;
			if (m_split->credit <= 0) { settle(); if (m_split->post(offset, data)) return; }
		}
		settle();
		m_split->st.direct++;
		m->write(offset, data, mem_mask);
		m_split->refresh();
		return;
	}
	m->write(offset, data, mem_mask);
}
void voodoo1_device::set_init_enable(uint32_t value) { settle(); m->set_init_enable(value); }

void voodoo1_device::settle() { if (m_split) m_split->settle(); }
void voodoo1_device::set_thread(int core)
{
	if (m_split) return;
	m_split = std::make_unique<split>(*m, *m->machine().cpu, core);
	m_port = m_split.get();
	m->machine().settle = [this]() { settle(); };
}
voodoo1_device::thread_stats voodoo1_device::stats() const
{
	thread_stats t;
	if (m_split) { t = m_split->st; t.writes = m_split->ring.mark(); t.waited = m_split->ring.waited; }
	return t;
}
bool voodoo1_device::picture() const { return m->picture; }
void voodoo1_device::set_picture(bool on) { settle(); m->picture = on; m->screen().copy_frame = on; }

bool voodoo1_device::screen_update(uint32_t *dst, int stride, int &w, int &h) const
{
	auto const &screen = m->screen();
	if (!screen.frame_valid())
		return false;
	auto const &frame = screen.frame();
	w = frame.width();
	h = frame.height();
	for (int y = 0; y < h; y++)
	{
		uint32_t const *src = &frame.pix(y);
		uint32_t *d = dst + size_t(y) * size_t(stride);
		for (int x = 0; x < w; x++)
			d[x] = src[x] & 0x00ffffff;
	}
	return true;
}

bool voodoo1_device::screen_update_now(uint32_t *dst, int stride, int &w, int &h)
{
	settle();
	auto const &vis = m->screen().visible_area();
	mvd::bitmap_rgb32 bitmap;
	bitmap.allocate(vis.right() + 1, vis.bottom() + 1);
	m->update(bitmap, vis);
	w = vis.width();
	h = vis.height();
	for (int y = 0; y < h; y++)
	{
		uint32_t const *src = &bitmap.pix(vis.min_y + y, vis.min_x);
		uint32_t *d = dst + size_t(y) * size_t(stride);
		for (int x = 0; x < w; x++)
			d[x] = src[x] & 0x00ffffff;
	}
	return true;
}

bool voodoo1_device::frame_changed() const { return m->screen().frame_changed(); }

voodoo_screen_timing voodoo1_device::screen_timing() const
{
	auto const &screen = m->screen();
	auto const &vis = screen.visible_area();
	voodoo_screen_timing t;
	t.width = screen.width();
	t.height = screen.height();
	t.vis_min_x = vis.min_x;
	t.vis_max_x = vis.max_x;
	t.vis_min_y = vis.min_y;
	t.vis_max_y = vis.max_y;
	t.frame_period = screen.frame_period();
	t.refresh_hz = mvd::attotime_hz(t.frame_period);
	return t;
}

int voodoo1_device::vpos() const { return m->screen().vpos(); }
uint64_t voodoo1_device::frame_number() const { return m->screen().frame_number(); }

void voodoo1_device::set_draw_sink(voodoo_draw_sink *sink) { settle(); m->m_draw_sink = sink; }
void voodoo1_device::draw_state(voodoo_draw_state &state) { settle(); m->sink_state(state); }
void voodoo1_device::set_software_raster(bool on) { settle(); m->renderer().draw_pixels = on; }

const uint8_t *voodoo1_device::fbram() const { return m->m_fbram; }
uint32_t voodoo1_device::fbram_size() const { return uint32_t(m->m_fbmem_in_mb) * 1024 * 1024; }
const uint8_t *voodoo1_device::tmuram(int tmu) const
{
	if (!mvd::BIT(uint32_t(m->m_chipmask), 1 + tmu))
		return nullptr;
	return m->m_fbram + (m->m_fbmem_in_mb + (tmu ? m->m_tmumem0_in_mb : 0)) * 1024 * 1024;
}
uint32_t voodoo1_device::tmuram_size(int tmu) const
{
	return uint32_t(tmu ? m->m_tmumem1_in_mb : m->m_tmumem0_in_mb) * 1024 * 1024;
}
