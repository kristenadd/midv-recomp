// license:BSD-3-Clause
// copyright-holders:Aaron Giles
// Port of MAME's Zeus 2 video device for the PC port (see zeus2_compat.h, zeus2_host.h): the device logic as in
// MAME, the framework around it replaced.
/*************************************************************************

    Midway Zeus2 Video

**************************************************************************/
#ifndef MAME_VIDEO_ZEUS2_H
#define MAME_VIDEO_ZEUS2_H

#pragma once

#include "../cpu/tms320c3x/tms320c3x.h"
#include "zeus2_compat.h"
#include "zeus2_host.h"
#include "../emu/ring_worker.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>


#include <bit>
#include <cassert>


/*************************************
*  Constants
*************************************/
#define ZEUS2_VIDEO_CLOCK     XTAL(66'666'700)

#define DUMP_WAVE_RAM       0
#define TRACK_REG_USAGE     0
#define PRINT_TEX_INFO      0

/*************************************
*  Type definitions
*************************************/

class zeus2_device;

struct zeus2_poly_extra_data
{
	const void *    palbase;
	const uint32_t *texbase;
	uint16_t        solidcolor;
	uint16_t        transcolor;
	uint16_t        texwidth;
	uint16_t        color;
	uint32_t        srcAlpha;
	uint32_t        dstAlpha;
	uint32_t        ctrl_word;
	uint32_t        ucode_src;
	uint32_t        tex_src;
	// Render window latched here because rendering is deferred and mwskins moves it mid-frame
	uint32_t        frame_base;
	uint32_t        frame_shift;
	bool            texture_alpha;
	bool            texture_rgb555;
	bool            solid_enable;
	bool            blend_enable;
	int32_t         zbuf_min;
	bool            depth_min_enable;
	bool            depth_test_enable;

	bool            depth_write_enable;
	bool            depth_clear_enable;
	bool            hd;     // drawn on the display buffer (zeus2_device::set_display): scanlines are its rows
	uint8_t         fmt;    // the texel accessor: 0 4-bit 2x2, 1 8-bit 4x2, 2 8-bit + alpha, 3 RGB555, 4 8-bit 2x2 (zeus2_gpu)

	uint8_t (*get_texel)(zeus2_device &state, const uint32_t *, int, int, int);
	uint8_t (*get_alpha)(zeus2_device &state, const uint32_t *, int, int, int);

	// Exotica's direct shadows disable depth testing but stay on the road
	// when the widescreen HUD moves to the edges.
	// The scrolling sky tiles also bypass the depth test, clearing depth as they go.
	bool hud_candidate(bool flat) const { return !depth_clear_enable && ucode_src != 0x1ba && (!depth_test_enable || flat); }
};

/*************************************
*  Polygon renderer
*************************************/
// What the board draws, told to a GPU renderer as well (the PC version's internal resolution: src/video/zeus2_gpu.cpp).
// The frame buffer is drawn as always; these calls come in the same order.
struct zeus2_gpu_vertex { float x, y, p[5]; };   // render-window pixels; p: z (12.12), u/z, v/z, 1/z, light/z
class zeus2_device;
struct zeus2_gpu_sink
{
	virtual ~zeus2_gpu_sink() = default;
	virtual void poly(zeus2_device &z, const zeus2_poly_extra_data &e, const zeus2_gpu_vertex *v, int n) = 0;
	virtual void clear(zeus2_device &z, uint32_t addr, uint32_t pixels, uint32_t rgb, int32_t depth) = 0;   // frame-buffer pixels
	virtual void host_write(zeus2_device &z, uint32_t addr) = 0;                                            // a pixel the host wrote
	virtual void waveram_write(uint32_t word) = 0;                                                          // waveram 0, 32-bit word
};

// A flat 2D polygon over the whole render window (a fade to black, a flash, a panel; candidate: its hud_candidate) is
// drawn over the widescreen margins too (m columns each side): the corners at its left and right edges move out, and its
// values (texture, light) go on as they run across it - they are linear in x and y on a flat polygon. Returns whether
// it did. (Without it, at 21:9 a fade darkened only the 4:3 middle of the picture.)
template <class V> bool zeus2_widen_whole(V *v, int n, const zeus2c::rectangle &c, float m, bool candidate)
{
	if (!candidate || m <= 0.0f || n < 3) return false;
	float lo = 1e9f, hi = -1e9f, top = 1e9f, bottom = -1e9f;
	for (int i = 0; i < n; i++) { lo = std::min(lo, v[i].x); hi = std::max(hi, v[i].x); top = std::min(top, v[i].y); bottom = std::max(bottom, v[i].y); }
	if (!(lo <= float(c.min_x) + 1 && hi >= float(c.max_x) - 1 && top <= float(c.min_y) + 1 && bottom >= float(c.max_y) - 1)) return false;
	// each value's change per column, from three corners that span an area
	int a = 0, b = -1, d = -1;
	float det = 0.0f;
	for (int i = 1; i < n && b < 0; i++)
		for (int j = i + 1; j < n; j++)
		{
			const float t = (v[i].x - v[a].x) * (v[j].y - v[a].y) - (v[j].x - v[a].x) * (v[i].y - v[a].y);
			if (std::fabs(t) > 1.0f) { b = i; d = j; det = t; break; }
		}
	if (b < 0) return false;
	float ddx[5];
	for (int k = 0; k < 5; k++)
		ddx[k] = ((v[b].p[k] - v[a].p[k]) * (v[d].y - v[a].y) - (v[d].p[k] - v[a].p[k]) * (v[b].y - v[a].y)) / det;
	for (int i = 0; i < n; i++)
	{
		const float to = v[i].x <= lo + 0.5f ? v[i].x - m : v[i].x >= hi - 0.5f ? v[i].x + m : v[i].x;
		for (int k = 0; k < 5; k++) v[i].p[k] += ddx[k] * (to - v[i].x);
		v[i].x = to;
	}
	return true;
}

class zeus2_renderer : public zeus2c::poly_manager<zeus2_renderer, zeus2_poly_extra_data, 5>
{
public:
	zeus2_renderer(zeus2_device *state);

	void render_poly_8bit(int32_t scanline, const extent_t& extent, const zeus2_poly_extra_data& object, int threadid);

	void zeus2_draw_quad(const uint32_t *databuffer, uint32_t texdata, int logit);
	void zeus2_draw_direct_quad(const uint32_t *data, int logit);
	void zeus2_draw_mesh_vertex(const uint32_t *databuffer, uint32_t texdata, uint8_t cmd, int logit);

private:
	void zeus2_transform_vertex(vertex_t &vert, float fScale, uint32_t texdata, int logit);
	void zeus2_render_poly(vertex_t *vert, int numverts, uint32_t texdata, int logit);
	void draw_wide(const vertex_t *clipvert, int numverts, zeus2_poly_extra_data &extra);

	zeus2_device *m_state;
	vertex_t m_meshvert[3];   // pm3dli microcode vertex slots D, E and F
};

/*************************************
*  Zeus2 Video Device
*************************************/
class zeus2_device : public zeus2_host
{
public:
	zeus2_device();

	// the picture: rows [y0, y1] of what the CRTC shows, into dst (stride in pixels); false before the board is set up
	bool screen_update(uint32_t *dst, int stride, int y0, int y1, int x0, int x1);
	uint32_t zeus2_r(offs_t offset);
	void zeus2_w(offs_t offset, uint32_t data);
	uint32_t front_words(const uint32_t *w, uint32_t n);   // FIFO words in one go, as many as only go into the ring; how many
	void front_words_last();                               // ... with the processor's clock at the last one
		void vsync_stop(int32_t param = 0);
	void vsync_start(int32_t param = 0);
	std::function<void(int)> m_vsync;
	std::function<void(int)> m_irq;

	// The device in two halves (MidZeus2::threads; Cruis'n Exotica only): the registers that time the screen and the
	// interrupts stay with the caller, everything else - waveram, models, polygons, the frame buffer, m_gpu's calls -
	// runs on a thread of its own from a ring of the register writes, in their order. A read of a register that the
	// drawing changes waits for that thread. split_sync() before anything else of the device is looked at.
	void split_start(int core);
	void split_stop() { m_ring.reset(); }
	void split_sync() { if (m_ring) m_ring->sync(); }
	double split_waited() const { return m_ring ? m_ring->waited : 0.0; }   // (seconds the caller has waited for that thread)
	bool split() const { return m_ring != nullptr; }
	void split_rows(int y0, int y1, int x0, int x1) { m_ring->push({kOpRows | uint32_t(x0) << 8 | uint32_t(x1) << 18, uint32_t(y0) | uint32_t(y1) << 16}); }
	void split_hud(bool on) { m_ring->push({kOpHud, on}); }
	void split_frame_end();                                  // (returns once the thread has begun this picture: it is a picture behind at most)
	bool set_up() const { return (m_front[0x10] & 0x20) != 0; }
	bool split_in_step() const { return m_front_left == 0 ? zeus_fifo_words == 0 : zeus_fifo_words != 0; }   // (tests, after split_sync)
	std::function<void(int y0, int y1, int x0, int x1)> on_rows;   // (the thread) rows of the picture to take from the frame buffer
	std::function<void()> on_frame_end;                            // (the thread) the picture is complete

	void set_float_mode(int mode) { m_atlantis = mode; }
	int m_atlantis; // Used to switch to using IEEE754 floating point format for atlantis

	uint32_t m_zeusbase[0x80];
	uint32_t m_renderRegs[0x50];

	std::unique_ptr<zeus2_renderer> poly;

	zeus2c::rectangle zeus_cliprect;

	int m_palSize;
	float zeus_matrix[3][3];
	float zeus_trans[4];
	float zeus_light[3];
	uint32_t zeus_texbase;
	int zeus_quad_size;
	bool m_useZOffset;

	std::unique_ptr<uint32_t[]> m_waveram;
	std::unique_ptr<uint32_t[]> m_frameColor;
	std::unique_ptr<int32_t[]> m_frameDepth;
	uint32_t m_pal_table[0x100];
	uint32_t m_ucode[0x200];
	float m_interpFactor;
	uint32_t m_curUCodeSrc;
	uint32_t m_curPalTableSrc;
	uint32_t m_texmodeReg;

	emu_timer *int_timer;
	emu_timer *vsync_start_timer;
	emu_timer *vsync_stop_timer;
	int yoffs;
	int texel_width;
	float zbase;

	enum system_t { THEGRID, CRUSNEXO, MWSKINS };
	void set_system_type(system_t type) { m_system = type; }
	system_t m_system;
#if PRINT_TEX_INFO
	void check_tex(uint32_t &texmode, float &zObj, float &zMat, float &zOff);
	std::string tex_info(void);
#endif

	uint32_t *WAVERAM_BLOCK0(unsigned blocknum) { return m_waveram.get() + (8 / sizeof(uint32_t)) * (blocknum); }

public:
	void device_start();
	void device_reset();
	void device_stop();

private:
	static constexpr unsigned WAVERAM0_WIDTH    = 1024;
	static constexpr unsigned WAVERAM0_HEIGHT   = 2048;

	static constexpr unsigned WAVERAM1_WIDTH    = 512;
	static constexpr unsigned WAVERAM1_HEIGHT   = 1024;

	// Texel addressing wraps within waveram: crusnexo puts textures near the end of the buffer
	// and addresses rows past it, so a fetch that runs off the end must continue from the start.
	template <typename T, typename U>
	auto WAVERAM_WRAP(U *base, offs_t offset)
	{
		static_assert(std::has_single_bit(sizeof(T)));
		static_assert(sizeof(T) <= sizeof(U));
		constexpr unsigned shift = std::countr_zero(sizeof(T));
		constexpr unsigned scale = std::countr_zero(sizeof(U)) - shift;
		constexpr offs_t mask = (WAVERAM0_WIDTH * WAVERAM0_HEIGHT * 8 - 1) >> shift;
		const offs_t wrapped = (((base - m_waveram.get()) << scale) + offset) & mask;
		if constexpr (sizeof(T) == sizeof(U))
			return reinterpret_cast<T *>(&m_waveram[wrapped]);
		else
			return reinterpret_cast<T *>(m_waveram.get()) + wrapped;
	}

	uint8_t WAVERAM_READ8(const uint32_t *base, offs_t bytenum) { return *WAVERAM_WRAP<uint8_t>(base, bytenum); }
	void WAVERAM_WRITE8(uint32_t *base, offs_t bytenum, uint8_t data) { *WAVERAM_WRAP<uint8_t>(base, bytenum) = data; }

	uint16_t WAVERAM_READ16(const uint32_t *base, offs_t wordnum) { return *WAVERAM_WRAP<uint16_t>(base, wordnum); }
	void WAVERAM_WRITE16(uint32_t *base, offs_t wordnum, uint16_t data) { *WAVERAM_WRAP<uint16_t>(base, wordnum) = data; }

	uint32_t WAVERAM_READ32(const uint32_t *base, offs_t dwordnum) { return *WAVERAM_WRAP<uint32_t>(base, dwordnum); }
	void WAVERAM_WRITE32(uint32_t *base, offs_t dwordnum, uint32_t data) { *WAVERAM_WRAP<uint32_t>(base, dwordnum) = data; }

		void int_timer_callback(int32_t param = 0);
	attotime time_until_line(uint32_t line, const attotime &fallback) const;
	void rearm_vsync();
	void zeus2_register32_w(offs_t offset, uint32_t data, int logit);
	void zeus2_register_update(offs_t offset, uint32_t oldval, int logit);
	bool zeus2_fifo_process(const uint32_t *data, int numwords);
	void zeus2_pointer_write(uint8_t which, uint32_t value, int logit);
	void load_pal_table(void *wavePtr, uint32_t ctrl, int type, int logit);
	void load_ucode(void *wavePtr, uint32_t ctrl, int logit);
	void zeus2_draw_model(uint32_t baseaddr, uint16_t count, int logit);
	void log_fifo_command(const uint32_t *data, int numwords, const char *suffix);
	void print_fifo_command(const uint32_t *data, int numwords, const char *suffix);
	void log_render_info(uint32_t texdata);

	/*************************************
	*  Member variables
	*************************************/
	uint8_t log_fifo;

	struct RingItem { uint32_t op, data; };                 // op: a register (below 80h) and its data, or one of these
	enum : uint32_t { kOpVblank = 0x80, kOpHud = 0x81, kOpFrame = 0x82, kOpRows = 0x83 };
	std::unique_ptr<RingWorker<RingItem>> m_ring;
	uint32_t m_front[0x80] = {};                            // (the caller's half) the registers as written
	int m_front_scale = 0;                                  // ... and m_yScale
	uint32_t m_front_cmd = 0, m_front_left = 0;             // ... the FIFO command being written, the words it still lacks
	uint32_t m_frame_mark = 0;
	bool m_int_armed = false;
	attotime m_int_at;
	msched::exec_device *m_int_exec = nullptr;   // (or, the usual case: the CPU that wrote the last word and its cycle count then)
	uint64_t m_int_cycles = 0;
	void split_run(const RingItem &it);
	void front_write(offs_t offset, uint32_t data);
	void front_register(uint32_t offset, uint32_t data);
	void arm_int();
	void configure_screen(const uint32_t *regs, int scale);
	void picture_vblank();
	const uint32_t *timing_regs() const { return m_ring ? m_front : m_zeusbase; }
	int timing_scale() const { return m_ring ? m_front_scale : m_yScale; }

	uint32_t zeus_fifo[20];
	uint8_t zeus_fifo_words;

	uint32_t m_fill_color;
	int32_t m_fill_depth;

	int m_yScale;

#if PRINT_TEX_INFO
	std::map<uint32_t, std::string> tex_map;
#endif

#if TRACK_REG_USAGE
	struct reg_info
	{
		struct reg_info *next;
		uint32_t value;
	};

	reg_info *regdata[0x80];
	int regdata_count[0x80];
	int regread_count[0x80];
	int regwrite_count[0x80];
	reg_info *subregdata[0x100];
	int subregdata_count[0x80];
	int subregwrite_count[0x100];
#endif
public:
	/*************************************
	*  Inlines for block addressing
	*************************************/
	float convert_float(uint32_t val)
	{
		if (m_atlantis)
			return reinterpret_cast<float&>(val);
		else
			return tms320c3x_device::fp_to_float(val);
	}

	uint32_t frame_row_shift() const { return 9 + m_yScale; }

	// The display buffer, settings of the PC version (not the hardware's): internal resolution and widescreen. The frame
	// buffer stays exactly MAME's; every polygon is drawn a second time, `m_hd_scale` times finer, onto a buffer whose rows
	// are `m_wide_margin` columns longer on each side and whose polygons are clipped that much beyond the render window
	// (during a race the HUD's 2D polygons moved by m_hud_spread). Clears and the host's writes go to both (a 1x pixel to
	// a block). The picture is read from it with screen_update_hd. Scale 1 and margin 0 (the default): not used at all.
	zeus2_gpu_sink *m_gpu = nullptr;   // (zeus2_gpu_sink)
	uint32_t m_pal_version = 0;        // counts the palette loads
	const uint32_t *waveram0() const { return m_waveram.get(); }
	uint32_t frame_row_of(uint32_t addr) const { return (addr & (WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2 - 1)) >> frame_row_shift(); }
	int m_hd_scale = 1;
	int m_wide_margin = 0;
	float m_hud_spread = 0.0f;   // with the margin: 0 = HUD in the 4:3 centre, 1 = at the screen edges
	// The light each corner of a gouraud quad brings (zeus2_draw_quad); off draws them unlit, as MAME does.
	bool m_vertex_light = true;
	// Cruis'n Exotica's car shadows (zeus2_draw_direct_quad: microcode 1ba): 0 as the game draws them (its picture over
	// the road half and half), 1 modern (`m_shadow_strength` dark; on the GPU its edges `m_shadow_soft` arcade pixels
	// soft, zeus2_gpu.cpp), 2 none. ([video] shadows, shadow_strength, shadow_softness)
	int m_shadow_mode = 0;
	float m_shadow_strength = 0.55f, m_shadow_soft = 3.0f;
	bool m_full2d = false, m_full2d_shown = false;   // a 2D picture covered the whole window (this picture, the last)
	// the sky band's repeat (sky_period_update): its tiles since the last vblank (render-window columns and rows, the
	// texture), the repeat found and the tiles' width
	struct SkyTile { float x0, x1, y0, y1; uint32_t tex; };
	std::vector<SkyTile> m_sky_tiles;
	float m_sky_period = 0.0f, m_sky_tile_w = 0.0f;
	void sky_period_update();
	bool m_hud_shown = false;    // the machine says a race is on (so the 2D polygons are the HUD)
	// The board's rasteriser (a switch of the PC version): off, the polygons go to the GPU renderer only (m_gpu), and the
	// frame buffer keeps the clears and the host's writes - three quarters of the machine's time in a race was MAME's
	// rasteriser drawing a picture nobody saw. The game reads its pictures back only in the power-up's tests (frame_read,
	// counted in m_frame_reads; none in the attract mode or a race, 21 Dec 2026): a read switches it on again at once. The
	// game program's rule: main_zeus2_win.cpp.
	bool m_draw_pixels = true;
	uint64_t m_frame_reads = 0;
	static constexpr int HD_COLS = 512;   // frame-buffer columns shown (crusnexo's rows are 512 long)
	struct HdRow { std::unique_ptr<uint32_t[]> c; std::unique_ptr<int32_t[]> z; };
	std::vector<HdRow> m_hd;     // one per frame-buffer row, made when first touched
	int m_hd_w = 0;              // (HD_COLS + 2 margin) * scale
	bool hd_on() const { return m_hd_scale > 1 || m_wide_margin > 0; }
	void set_display(int scale, int margin);
	uint32_t hd_rows() const { return (WAVERAM1_WIDTH * WAVERAM1_HEIGHT * 2) >> frame_row_shift(); }
	HdRow &hd_row(uint32_t row);
	// 1x pixels addr .. addr + n - 1 of the frame buffer: the same colour (and depth) on the display buffer
	void hd_fill(uint32_t addr, uint32_t n, uint32_t color, bool depth, int32_t z);
	bool screen_update_hd(uint32_t *dst, int stride, int y0, int y1);

	uint32_t frame_addr_from_xy(uint32_t x, uint32_t y, bool render)
	{
		uint32_t addr;
		if (render) {
			// Rend XOffset/YOffset place the render window in the frame buffer
			addr = (m_renderRegs[0x4] << frame_row_shift()) + m_renderRegs[0x3];
		}
		else {
			// y.16:x.16 row/col
			// Ignore col for now
			addr = m_zeusbase[0x38] >> (16 - 9 - 2 * m_yScale);
		}
		//uint32_t addr = render ? frame_addr_from_phys_addr(m_renderRegs[0x4] << (15 + m_yScale))
		//  : frame_addr_from_phys_addr((m_zeusbase[0x38] >> 1) << (m_yScale << 1));
		addr += (y << frame_row_shift()) + x;
		return addr;
	}

	// Convert 0xRRRRCCCC to frame buffer address
	//uint32_t frame_addr_from_expanded_addr(uint32_t addr)
	//{
	//  return (((addr & 0x3ff0000) >> (16 - 9 + 1)) | (addr & 0x1ff)) << 1;
	//}

	// Convert Physical 0xRRRRCCCC to frame buffer address
	// Based on address reg 51 (no scaling)
	uint32_t frame_addr_from_phys_addr(uint32_t physAddr)
	{
		uint32_t addr = (((physAddr & 0x3ff0000) >> (16 - 9)) | (physAddr & 0x1ff)) << 1;
		return addr;
	}

	// Read from frame buffer
	void frame_read()
	{
		m_frame_reads++;
		m_draw_pixels = true;   // (m_draw_pixels: the pixels read are the rasteriser's)
		uint32_t addr = frame_addr_from_phys_addr(m_zeusbase[0x51]);
		m_zeusbase[0x58] = m_frameColor[addr];
		m_zeusbase[0x59] = m_frameColor[addr + 1];
		m_zeusbase[0x5a] = *(uint32_t*)&m_frameDepth[addr];
		if (m_zeusbase[0x5e] & 0x40)
		{
			m_zeusbase[0x51]++;
			m_zeusbase[0x51] += (m_zeusbase[0x51] & 0x200) << 7;
			m_zeusbase[0x51] &= ~0xfe00;
		}
	}

	// Write to frame buffer
	void frame_write()
	{
		uint32_t addr = frame_addr_from_phys_addr(m_zeusbase[0x51]);
		if (m_zeusbase[0x57] & 0x1)
			m_frameColor[addr] = m_zeusbase[0x58];
		if (m_zeusbase[0x5e] & 0x20) {
			if (m_zeusbase[0x57] & 0x4)
				m_frameColor[addr + 1] = m_zeusbase[0x5a];
		} else
		{
			if (m_zeusbase[0x57] & 0x4)
				m_frameColor[addr + 1] = m_zeusbase[0x59];
			if (m_zeusbase[0x57] & 0x10)
				*(uint32_t*)&m_frameDepth[addr] = m_zeusbase[0x5a];
		}
		if (m_gpu) m_gpu->host_write(*this, addr);
		if (hd_on())
		{
			hd_fill(addr, 1, m_frameColor[addr], true, m_frameDepth[addr]);
			hd_fill(addr + 1, 1, m_frameColor[addr + 1], false, 0);
		}

		if (m_zeusbase[0x5e] & 0x40)
		{
			m_zeusbase[0x51]++;
			m_zeusbase[0x51] += (m_zeusbase[0x51] & 0x200) << 7;
			m_zeusbase[0x51] &= ~0xfe00;
		}
	}

	uint32_t *waveram0_ptr_from_expanded_addr(uint32_t addr)
	{
		uint32_t blocknum = (addr % WAVERAM0_WIDTH) + ((addr >> 16) % WAVERAM0_HEIGHT) * WAVERAM0_WIDTH;
		return WAVERAM_BLOCK0(blocknum);
	}

	[[maybe_unused]] uint32_t *waveram0_ptr_from_texture_addr(uint32_t addr, int width)
	{
		uint32_t blocknum = ((addr & ~1) * width) / 8;
		return WAVERAM_BLOCK0(blocknum);
	}

	/*************************************
	*  Inlines for rendering
	*************************************/
	static constexpr uint32_t conv_rgb555_to_rgb32(uint16_t color)
	{
		return ((color & 0x7c00) << 9) | ((color & 0x3e0) << 6) | ((color & 0x1f) << 3);
	}

	static constexpr uint32_t conv_rgb565_to_rgb32(uint16_t color)
	{
		return ((color & 0x7c00) << 9) | ((color & 0x3e0) << 6) | ((color & 0x8000) >> 5) | ((color & 0x1f) << 3);
	}
	static uint32_t conv_rgb332_to_rgb32(uint8_t color)
	{
		uint32_t result;
		result =  (((color >> 0) & 0xe0) | ((color >> 3) & 0x1c) | ((color >> 6) & 0x03)) << 16;
		result |= (((color << 3) & 0xe0) | ((color >> 0) & 0x1c) | ((color >> 3) & 0x03)) << 8;
		result |= (((color << 6) & 0xc0) | ((color << 4) & 0x30) | ((color << 2) & 0x0c) | ((color << 0) & 0x03)) << 0;
		return result;
	}

	[[maybe_unused]] void WAVERAM_plot(int y, int x, uint32_t color)
	{
		if (zeus_cliprect.contains(x, y))
		{
			uint32_t addr = frame_addr_from_xy(x, y, true);
			m_frameColor[addr] = color;
		}
	}

	[[maybe_unused]] void waveram_plot_depth(int y, int x, uint32_t color, int32_t depth)
	{
		if (zeus_cliprect.contains(x, y))
		{
			uint32_t addr = frame_addr_from_xy(x, y, true);
			m_frameColor[addr] = color;
			m_frameDepth[addr] = depth;
		}
	}

	[[maybe_unused]] void waveram_plot_check_depth(int y, int x, uint32_t color, int32_t depth)
	{
		if (zeus_cliprect.contains(x, y))
		{
			uint32_t addr = frame_addr_from_xy(x, y, true);
			int32_t *depthptr = &m_frameDepth[addr];
			if (depth <= *depthptr)
			{
				m_frameColor[addr] = color;
				*depthptr = depth;
			}
		}
	}

	[[maybe_unused]] void waveram_plot_check_depth_nowrite(int y, int x, uint32_t color, int32_t depth)
	{
		if (zeus_cliprect.contains(x, y))
		{
			uint32_t addr = frame_addr_from_xy(x, y, true);
			int32_t *depthptr = &m_frameDepth[addr];
			if (depth <= *depthptr)
				m_frameColor[addr] = color;
		}
	}

	/*************************************
	*  texel accessors
	*************************************/
	// 4x2 block size
	static uint8_t get_texel_4bit_4x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y / 2) * (width * 2) + ((x / 8) << 3) + ((y & 1) << 2) + ((x / 2) & 3);
		return (state.WAVERAM_READ8(base, byteoffs) >> (4 * (x & 1))) & 0x0f;
	}

	static uint8_t get_texel_8bit_4x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y / 2) * (width * 2) + ((x / 4) << 3) + ((y & 1) << 2) + (x & 3);
		return state.WAVERAM_READ8(base, byteoffs);
	}

	// 2x2 block size within 32 bits, 2 2x2 blocks stacked in y in 64 bits
	static uint8_t get_texel_4bit_2x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y / 4) * (width * 4) + ((x / 4) << 3) + ((y & 3) << 1) + ((x / 2) & 1);
		return (state.WAVERAM_READ8(base, byteoffs) >> (4 * (x & 1))) & 0x0f;
	}

	static uint8_t get_texel_8bit_2x2(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y / 4) * (width * 4) + ((x / 2) << 3) + ((y & 3) << 1) + (x & 1);
		return state.WAVERAM_READ8(base, byteoffs);
	}
	// 2x2 block size of texel, alpha in 64 bits
	// 8 Bit texel, 8 bit alpha
	static uint8_t get_texel_8bit_2x2_alpha(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y / 2) * (width * 2) + ((x / 2) << 2) + ((y & 1) << 1) + (x & 1);
		// Only grab RGB value for now
		byteoffs <<= 1;
		return state.WAVERAM_READ8(base, byteoffs + 0);
	}
	static uint8_t get_alpha_8bit_2x2_alpha(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t byteoffs = (y / 2) * (width * 2) + ((x / 2) << 2) + ((y & 1) << 1) + (x & 1);
		// Only grab Alpha value for now
		byteoffs <<= 1;
		return state.WAVERAM_READ8(base, byteoffs + 1);
	}
	// 2x2 block size of r5g5r5 in 64 bits
	static uint32_t get_rgb555(zeus2_device &state, const uint32_t *base, int y, int x, int width)
	{
		uint32_t wordoffs = (y / 2) * (width * 2) + ((x / 2) << 2) + ((y & 1) << 1) + (x & 1);
		uint16_t color = state.WAVERAM_READ16(base, wordoffs);
		return ((color & 0x7c00) << 9) | ((color & 0x3e0) << 6) | ((color & 0x1f) << 3);
	}

};



#endif // MAME_VIDEO_ZEUS2
