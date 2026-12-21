// GPU video backend interface (OpenGL / Vulkan).
//
// The V-Unit video hardware is a list of textured/flat quads drawn into two 512x512 paletted
// pages. The backends render those quads at an N x internal resolution, resolving the
// palette at draw time, and present the display page scaled to the window.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// the window a backend draws into: a Win32 window on Windows, the SDL window elsewhere
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
using NativeWindow = HWND;
#else
using NativeWindow = void *;
#endif

#include "bezel.h"

// One hardware quad, exactly as the shader wants it (20 words, used as instance data).
struct GpuQuad
{
	float p[8];              // x0 y0 x1 y1 x2 y2 x3 y3: 1x pixel coordinates (unshifted, integer values)
	float t[8];              // u0 v0 .. u3 v3: texel coordinates at the vertices (texel centre = +0.5)
	uint32_t flags;          // DMA word 0 (mode bits)
	uint32_t pixdata;        // DMA word 1 (palette base)
	uint32_t texbase;        // DMA word 14 (texture base in 256-byte rows); bits 16 to 25: a picture with a checkerboard of its own,
	                         // which draw() blends (the board at half strength, kQuadFrag)
	uint32_t edge;           // texture replacement (TexRepl), 0 = none: layer + 1 (8 bits), bit 31: key by the original texels (an opaque export), and the row offset of the picture's
	                         // run in the layer + 16384 (15 bits); the top two bits of texbase hold the pack's scale as a power of two
	float zp[4];             // draw_depth: the quad's depth as a plane over the page, a * (x - x0) + b * (y - y0) + c
	                         // (0..1, larger = nearer). draw: nearest depth / depth of each corner, all four times the
	                         // fade at the end of the draw distance (0..1] - the texture's perspective; 0: no depth known
};
static_assert(sizeof(GpuQuad) == 96, "GpuQuad layout");

// Cruis'n Exotica's Zeus 2 (src/video/zeus2_gpu.cpp): one corner of a triangle, in arcade pixels of the page, with the
// values the hardware interpolates across the screen (z, u/z, v/z, 1/z: MAME's rasterizer, linear in screen space) and the
// polygon's state repeated at each corner.
struct GpuZeusVert
{
	float x, y;              // page position, arcade pixels (the margin included)
	float z;                 // depth, 0..0xffffff (MAME's 12.12 value)
	float upz, vpz, ooz;     // u/z and v/z in 8.8 texels, 1/z
	uint32_t texbase;        // texture start, 32-bit word in waveram 0
	uint32_t tex;            // bits 0-3 format (0 4-bit 2x2, 1 8-bit 4x2, 2 8-bit + alpha, 3 RGB555, 4 8-bit 2x2), bits 8-19 width,
	                         // bits 20-28 the transparent index (0x100 none)
	uint32_t pal;            // palette row (GpuZeus palette rows)
	uint32_t solid;          // solid colour 0x00RRGGBB
	uint32_t alpha;          // source factor | destination factor << 16 (0x100 = 1)
	uint32_t flags;          // 1 solid fill, 2 blend, 4 depth to far (depth clear), 8 depth floored at zmin, 16 soft edges
	                         // (a modern shadow), bits 8-23 their radius in 1/16 texels
	int32_t zmin;            // the floor (render reg 0x15)
	float lpz;               // the corner light / z (1 = lit as the texture is)
	uint32_t repl;           // a replacement picture: its layer + 1 (0 none; zeus2_texrepl.h)
	uint32_t rows;           // ...and the texture's rows it stands for: first | count << 16
};
static_assert(sizeof(GpuZeusVert) == 64, "GpuZeusVert layout");
struct GpuZeusBatch
{
	bool depth_test = true, depth_write = true;
	int clip_x0 = 0, clip_y0 = 0, clip_x1 = 0, clip_y1 = 0;   // arcade pixels of the page, inclusive
};

// California Speed's Voodoo 1 (src/video/voodoo_gpu.cpp): the triangles as the Voodoo's rasterizer receives them, drawn
// by kVoodooFrag with the rules of MAME's (src/video/voodoo/voodoo_render.cpp). A triangle is kVoodooTriWords words, a
// texture it reads kVoodooTexWords (the layouts: voodoo_gpu.cpp, VoodooTri / VoodooTex); both go to the shader as
// storage buffers. The state the fixed-function stages take is the batch's.
struct GpuVoodooBatch
{
	int clip_x0 = 0, clip_y0 = 0, clip_x1 = 0, clip_y1 = 0;   // page pixels at 1x, the margin included; x1, y1 exclusive
	int depth_func = 7;          // fbzMode's depth function (0 never .. 7 always), on the 16-bit depth the shader writes
	bool depth_write = false;    // the aux buffer holds depth and takes it
	bool rgb_write = true;       // fbzMode's RGB buffer mask
	bool alpha_write = false;    // the aux buffer holds alpha (alpha planes) and takes it: kept in the page's alpha
	bool blend = false;          // alphaMode's blend and its factors as the Voodoo numbers them (src 15: saturate, dst 15:
	int src_rgb = 4, dst_rgb = 0, src_a = 4, dst_a = 0;   // the colour before fog, the shader's second output)
	bool dst_alpha = false;      // the destination alpha is the page's (alpha planes); without them it is 255
	// a blended batch: the shader blends (MAME's alpha_blend) and reads the page from a copy of this rectangle (page pixels
	// at 1x as the clip; x1, y1 exclusive), made before the draw; its triangles do not overlap (not part of the state)
	int dst_x0 = 0, dst_y0 = 0, dst_x1 = 0, dst_y1 = 0;
	bool operator==(const GpuVoodooBatch &o) const
	{
		return clip_x0 == o.clip_x0 && clip_y0 == o.clip_y0 && clip_x1 == o.clip_x1 && clip_y1 == o.clip_y1 && depth_func == o.depth_func &&
		       depth_write == o.depth_write && rgb_write == o.rgb_write && alpha_write == o.alpha_write && blend == o.blend &&
		       src_rgb == o.src_rgb && dst_rgb == o.dst_rgb && src_a == o.src_a && dst_a == o.dst_a && dst_alpha == o.dst_alpha;
	}
};

struct VideoOptions
{
	int  scale = 2;              // internal resolution multiplier, 1..16 (above 8: supersampling, see main_win.cpp)
	bool vsync = true;
	bool filter_textures = false;   // bilinear texture filtering (off = authentic point sampling)
	int wide_margin = 0;            // extra arcade pixels on each side of the 512 px wide page (widescreen)
	int look = 0;                   // the finished picture: 0 as rendered, 1 modern (a glow around what is bright, fuller colours), 2 picture tube (scanlines, mask)
	float look_strength = 0.5f;     // ...how much of it, 0..1
	bool smooth_output = true;      // linear filtering when scaling the final image to the window
	bool integer_scale = false;
	bool keep_aspect = true;
	float aspect = 4.0f / 3.0f;     // arcade monitor aspect ratio (display area)
	float shadow_strength = 0.55f;  // darkness of modern shadows (0..1)
	float shadow_soft = 3.0f;       // penumbra radius in arcade (1x) pixels
	bool frame_ahead_limit = true;  // the GPU must have finished the frame before this one before this one is swapped (OpenGL)
	bool interpolate = false;       // a third page (2) for the pictures in between (MidVUnit::interpolate)
};

class IVideoBackend
{
public:
	virtual ~IVideoBackend() = default;

	virtual const char *name() const = 0;
	virtual bool init(NativeWindow hwnd, const VideoOptions &opt, std::string &err) = 0;
	virtual void shutdown() = 0;
	virtual void resize(int width, int height) = 0;
	virtual void set_options(const VideoOptions &opt) = 0;   // live changes (filtering, vsync, aspect)

	// state uploads (inclusive first/last indices)
	virtual void upload_palette(const uint32_t *argb32768, int first, int last) = 0;
	// optional texture replacement pack: `layers` pages of w x h, selected per polygon by GpuQuad::edge (layer + 1)
	// (the pages are BC7 blocks, w * h bytes each, followed by `mips` - 1 smaller levels, each half the one before;
	// ref_w x ref_h RGBA8 pages of reference colours go with them)
	virtual bool init_replacements(int w, int h, int layers, bool bc7, int ref_w, int ref_h, int mips) = 0;
	virtual void upload_replacement(int layer, const uint8_t *data) = 0;
	virtual void upload_reference(int layer, const uint8_t *rgba) = 0;
	virtual void upload_texture_rows(const uint8_t *ram4mb, int first_row, int last_row) = 0;   // 256-byte rows
	// CPU-drawn pixels (index | 0x8000 marks a valid pixel) composited into a page
	// where the CPU-drawn layer (HUD text and gauges) is placed on the wide page, as extra pixels from the page's left edge for the
	// left / centre / right third of the 512 px picture
	virtual void set_overlay_offsets(int left, int centre, int right) = 0;
	static constexpr int kHudBandTop = 110, kHudBandBottom = 290;   // rows: above / below these the HUD thirds are placed separately
	virtual void upload_overlay(int page, const uint16_t *layer512, int first_row, int last_row) = 0;

	virtual void draw(int page, const GpuQuad *quads, int count) = 0;
	// The quads of ONE object (a car) whose parts are to hide each other by their depth (GpuQuad::zp) instead of by the
	// order they come in; among quads of equal depth the later one wins. Against everything else on the page they are
	// painted like any other quads, at this place in the order.
	// With occluders (MidVUnit::scene_depth): quads painted earlier that lie in front of part of the object - their
	// depth as a plane on the object's own scale, like the object's quads. They are not painted again: where one of
	// them is nearer than the object, the object is not painted. own_depth false: the object's parts do not hide each
	// other, they are painted in the order they come in (and only tested against the occluders). announced: how many
	// of the quads announced with occlude() the object's quads are (their places are passed over).
	virtual void draw_depth(int page, const GpuQuad *quads, int count, const GpuQuad *occluders = nullptr, int occluder_count = 0,
	                        bool own_depth = true, int announced = 0) = 0;
	// announces the quads of the draw calls that follow (in this order, in one or several calls, shadow passes in between):
	// a backend can use it to find what the later ones hide before the earlier ones are painted
	virtual void occlude(int page, const GpuQuad *quads, int count) { (void)page; (void)quads; (void)count; }
	// `quads` painted like draw(), but only where one of `mask` covers the page (its outline) and none of `cover` does
	// for certain (as in occlude: large opaque quads, a little inside their outline). Between two batches: no quads may
	// be announced (occlude) and not drawn yet.
	// For the pictures in between (MidVUnit::interp_draw): what the new picture has where the picture before had
	// something too, laid under the moved polygons, so that a gap between them does not show the backdrop. `cover` is
	// those moved polygons: what they hide anyway is not shaded.
	// `quads` painted like draw(), over what is on the page, in the middle of a batch: the places announced for the batch
	// (occlude) stay as they are. For the pictures in between: a piece of ground painted before the car that stands on it.
	virtual void draw_over(int page, const GpuQuad *quads, int count) { draw(page, quads, count); }
	virtual void draw_where(int page, const GpuQuad *mask, int mask_count, const GpuQuad *cover, int cover_count, const GpuQuad *quads, int count)
	{ (void)page; (void)mask; (void)mask_count; (void)cover; (void)cover_count; (void)quads; (void)count; }
	// the game's shadow quads (flat dithered triangles): rendered as a soft blended shadow instead
	virtual void draw_shadows(int page, const GpuQuad *quads, int count) = 0;
	// Shadow quads that cover no pixel: all four corners in one row or in one column (the shadow of a car at the end of
	// the draw distance, a point on the horizon - Cruis'n World at 400 % sends some fifty a picture). The mask's
	// scanline walk (kShadowMaskFrag's scan) finds no span for them, the mask stays empty and the page as it is: a
	// backend need not run its three passes for a batch of nothing else.
	static bool shadows_empty(const GpuQuad *q, int count)
	{
		for (int i = 0; i < count; i++)
		{
			const float *p = q[i].p;
			const bool row = p[1] == p[3] && p[1] == p[5] && p[1] == p[7], col = p[0] == p[2] && p[0] == p[4] && p[0] == p[6];
			if (!row && !col) return false;
		}
		return true;
	}
	// announces the shadow batches draw_shadows will be called with next, in this order and with these pointers
	// (`runs`: first and count in `quads`, a count of 0 for a batch that will not come); n 0 ends it. A backend can
	// then make the masks of several batches in one go (ShadowPlan) instead of changing its target three times a batch.
	virtual void shadows_ahead(int page, const GpuQuad *quads, const std::pair<int, int> *runs, int n) { (void)page; (void)quads; (void)runs; (void)n; }
	// The announced shadow batches, and which of them can be prepared together so that every one comes out as it does
	// alone. A batch alone: its quads into the mask (cleared in `rm`), the mask blurred into the second mask in `rb`,
	// the second mask laid on the page in `rp` (rp inside rb inside rm, and what the blur reads inside rm). Together:
	// there are several pairs of masks ("layers"); a batch goes into a layer where its `rm` touches no batch that is
	// prepared there and not on the page yet. Then each layer's mask takes the quads of all its batches at once and
	// each batch is blurred into the layer's second mask - the same primitives and the same rectangles as alone, with
	// two changes of target a layer instead of three a batch (the change is what costs: Cruis'n World at 8x and 400 %
	// draw distance, 170 batches a picture, 163 frames a second unpaced against 226 without shadows). The page gets the
	// batches one by one, in the game's order, between the polygons.
	struct ShadowPlan
	{
		struct Batch { const GpuQuad *q; int count; int rm[4], rb[4], rp[4]; int layer; bool live; };   // rects x0 y0 x1 y1; layer -1: not prepared
		std::vector<Batch> b;
		size_t next = 0;
		// the three rectangles of a batch (false: nothing of it on the page). radius in arcade pixels, ms / sc the masks'
		// and the page's multiple of the arcade's size.
		static bool rects(const GpuQuad *q, int count, float radius, int ms, int mw, int mh, float sc, int pw, int ph, int rm[4], int rb[4], int rp[4])
		{
			float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
			for (int i = 0; i < count; i++)
				for (int k = 0; k < 4; k++)
				{
					minx = std::min(minx, q[i].p[k * 2]); maxx = std::max(maxx, q[i].p[k * 2]);
					miny = std::min(miny, q[i].p[k * 2 + 1]); maxy = std::max(maxy, q[i].p[k * 2 + 1]);
				}
			auto rect = [&](float g, float k, int w, int h, int r[4]) {
				r[0] = std::clamp(int(std::floor((minx - radius * g - 1) * k)), 0, w); r[2] = std::clamp(int(std::ceil((maxx + radius * g + 1) * k)), 0, w);
				r[1] = std::clamp(int(std::floor((miny - radius * g - 1) * k)), 0, h); r[3] = std::clamp(int(std::ceil((maxy + radius * g + 1) * k)), 0, h);
				return r[2] > r[0] && r[3] > r[1];
			};
			if (!rect(2, float(ms), mw, mh, rm) || !rect(1, float(ms), mw, mh, rb) || !rect(1, sc, pw, ph, rp)) return false;
			// (the page's rectangle stays inside what the blur writes, see the backends' draw_shadows)
			const int lim[4] = {0, 0, mw, mh};
			for (int k = 0; k < 2; k++)
			{
				if (rb[k] > lim[k]) rp[k] = std::max(rp[k], int(std::ceil((float(rb[k]) + 0.5f) * sc / float(ms) - 0.5f)));
				if (rb[k + 2] < lim[k + 2]) rp[k + 2] = std::min(rp[k + 2], int(std::floor((float(rb[k + 2]) - 0.5f) * sc / float(ms) - 0.5f)) + 1);
			}
			return rp[2] > rp[0] && rp[3] > rp[1];
		}
		void clear() { b.clear(); next = 0; }
		void set(const GpuQuad *quads, const std::pair<int, int> *runs, int n, float radius, int ms, int mw, int mh, float sc, int pw, int ph)
		{
			clear();
			for (int i = 0; i < n; i++)
			{
				Batch a{quads + runs[i].first, runs[i].second, {}, {}, {}, -1, false};
				a.live = a.count > 0 && !shadows_empty(a.q, a.count) && rects(a.q, a.count, radius, ms, mw, mh, sc, pw, ph, a.rm, a.rb, a.rp);
				b.push_back(a);
			}
		}
		// the announced batch draw_shadows was called with, or -1
		int find(const GpuQuad *q, int count)
		{
			for (size_t i = next; i < b.size(); i++)
				if (b[i].q == q && b[i].count == count) { next = i + 1; return int(i); }
			return -1;
		}
		static bool touch(const int a[4], const int c[4]) { return a[0] < c[2] && c[0] < a[2] && a[1] < c[3] && c[1] < a[3]; }
		std::vector<int> held[16];   // (round: the batches in each layer)
		// A round that begins with batch `first`: it and the later batches that find a layer, into `picked` (empty: no
		// layer is free where `first` lies). Not more than max_quads quads in all.
		void round(int first, int layers, size_t max_quads, std::vector<int> &picked)
		{
			picked.clear();
			layers = std::min(layers, 16);
			for (int l = 0; l < layers; l++) held[l].clear();
			for (size_t i = size_t(first); i < b.size(); i++)
				if (b[i].live && b[i].layer >= 0 && b[i].layer < layers) held[b[i].layer].push_back(int(i));
			size_t quads = 0;
			for (size_t i = size_t(first); i < b.size(); i++)
			{
				Batch &a = b[i];
				if (!a.live || a.layer >= 0) continue;
				int layer = -1;
				if (quads + size_t(a.count) <= max_quads)
					for (int l = 0; layer < 0 && l < layers; l++)
					{
						bool is_free = true;
						for (size_t k = 0; is_free && k < held[l].size(); k++) is_free = !touch(a.rm, b[size_t(held[l][k])].rm);
						if (is_free) layer = l;
					}
				if (layer >= 0) { a.layer = layer; held[layer].push_back(int(i)); picked.push_back(int(i)); quads += size_t(a.count); }
				else if (int(i) == first) return;
			}
		}
	};
	static constexpr int kShadowLayers = 16;
	// freeze the given page as the displayed image (what the monitor shows at vblank); draws recorded
	// afterwards (the game already renders the next frame) must not show up
	virtual void latch(int page, int visible_rows) = 0;   // freeze the picture of a page (only the rows the monitor shows are copied)
	// Pictures in between (VideoOptions::interpolate): page 2 takes every draw call like pages 0 and 1 and can be latched.
	virtual void copy_page(int from, int to) { (void)from; (void)to; }   // the whole picture of a page onto another
	// the CPU-drawn layer as it was before upload_overlay calls for page 2: the texture only, nothing is drawn
	virtual void restore_overlay(const uint16_t *layer512) { (void)layer512; }
	virtual void present(int vis_w, int vis_h) = 0;      // draw the latched image to the window

	// grab the latched (displayed) image at internal resolution (RGBA8, top-down)
	// widescreen: paint the parts of a page outside the 512 px picture black (screens the CPU draws, e.g. boot text)
	virtual void clear_margins(int page) { (void)page; }
	// widescreen: show only the arcade's 4:3 picture, black bars beside it (menus and 2D screens)
	virtual void set_pillarbox(bool on) { (void)on; }
	// a frame around the picture (video/bezel.h): drawn first, its screen on the rectangle of the picture's shape
	// (VideoOptions::aspect, also while the 4:3 picture is shown in it), the picture over it; nullptr = none
	virtual void set_bezel(const Bezel *b) { (void)b; }
	// something of the application's own drawn over the finished picture, right before the buffer swap (the options menu;
	// OpenGL only: false = not supported)
	virtual bool set_overlay(std::function<void()> draw) { (void)draw; return false; }
	virtual void flush() {}                                // hand everything issued so far to the GPU now (no present follows)
	virtual void set_profiling(bool on) { (void)on; }      // measure GPU and swap time (--perf)
	virtual void set_debug(int flags) { (void)flags; }     // experiments for the profiler. OpenGL: 1 = glFinish before the swap, 2 = glFlush, 64 = extra GPU load (flags >> 8 full-window passes). Vulkan: 16 = two frames in flight
	virtual double last_swap_ms() const { return -1.0; }   // duration of the last buffer swap call
	// Pace by the display (Vulkan with VK_KHR_present_wait, FIFO): present() returns once the picture before this one is on
	// the display, so that the caller runs one frame per refresh, evenly; false if the device cannot. last_shown() is the
	// moment (QueryPerformanceCounter seconds) that picture went up, 0 when not known.
	virtual bool set_pace_by_display(bool on) { (void)on; return false; }
	virtual double last_shown() const { return 0.0; }
	virtual double last_gpu_ms() const { return -1.0; }
	// ...and of that frame by render phase, where the backend measures it (OpenGL): the GPU's time for the phase's own calls
	enum GpuPhase { GpuPolygons, GpuShadows, GpuOverlay, GpuLatch, GpuPresent, GpuUpload, kGpuPhases };
	virtual double last_gpu_phase_ms(int phase) const { (void)phase; return -1.0; }
	// the frame's timeline (profiling, OpenGL): the number the next present will have; when the last swap call began and
	// returned (perf_now_ms); and, a frame or two later, when the GPU had finished everything of a frame
	virtual uint32_t present_index() const { return 0; }
	virtual void swap_times(double &begin_ms, double &end_ms) const { begin_ms = end_ms = 0; }
	virtual bool pop_gpu_done(uint32_t &present_index, double &ms) { (void)present_index; (void)ms; return false; }
	// ...and the GPU's time by phase for exactly that frame (last_gpu_phase_ms is "a recent frame")
	virtual bool pop_gpu_phases(uint32_t &present_index, double ms[kGpuPhases]) { (void)present_index; (void)ms; return false; }   // GPU time of the last finished frame (-1 = not measured)
	virtual bool read_display(std::vector<uint32_t> &out, int &w, int &h) = 0;

	// Cruis'n Exotica (Zeus 2), drawn on the same pages at the internal resolution (src/video/zeus2_gpu.cpp)
	static constexpr int kZeusPalRows = 4096;
	virtual bool zeus_supported() const { return false; }
	virtual void zeus_waveram(const uint32_t *waveram, uint32_t first_word, uint32_t words) { (void)waveram; (void)first_word; (void)words; }   // 4M words
	virtual void zeus_palette(int row, const uint32_t *rgb256) { (void)row; (void)rgb256; }
	virtual void zeus_draw(int page, const GpuZeusBatch &b, const GpuZeusVert *tri, int vertices) { (void)page; (void)b; (void)tri; (void)vertices; }
	// rows [row0, row1) of a page, the margins included, to a colour and a depth (0..0xffffff)
	virtual void zeus_clear(int page, int row0, int row1, uint32_t rgb, int32_t depth) { (void)page; (void)row0; (void)row1; (void)rgb; (void)depth; }
	// a picture the board's host drew pixel by pixel (the power-up's screens): `w` x `h` arcade pixels over the 4:3 part of a page
	virtual void zeus_blit(int page, const uint32_t *rgb, int stride, int w, int h) { (void)page; (void)rgb; (void)stride; (void)w; (void)h; }

	// California Speed (Voodoo 1), drawn at the internal resolution (src/video/voodoo_gpu.cpp) on pages of its own: one per
	// colour buffer of the Voodoo (0..2), the size of the other pages, with one depth buffer for all (the Voodoo's aux buffer)
	static constexpr int kVoodooTriWords = 64, kVoodooTexWords = 24, kVoodooLutRows = 1024;
	virtual bool voodoo_supported() const { return false; }
	// a TMU's texture memory (4 MB at most), rows of 4 KB [first_row, first_row + rows); `ram` is the memory's start
	virtual void voodoo_texram(int tmu, const uint8_t *ram, int first_row, int rows) { (void)tmu; (void)ram; (void)first_row; (void)rows; }
	// a row of 256 values: a texel lookup (0xAARRGGBB, as the rasterizer's) or a fog table (blend | delta << 8)
	virtual void voodoo_lut(int row, const uint32_t *argb256) { (void)row; (void)argb256; }
	virtual void voodoo_draw(int page, const GpuVoodooBatch &b, const uint32_t *tris, int count, const uint32_t *tex, int tex_count)
	{ (void)page; (void)b; (void)tris; (void)count; (void)tex; (void)tex_count; }
	// a fastfill: the rectangle [x0, x1) x [y0, y1) (page pixels at 1x) to a colour (what & 1), the alpha (what & 2: argb's
	// top byte) and the depth (what & 4: 0..0xffff)
	virtual void voodoo_clear(int page, int x0, int y0, int x1, int y1, int what, uint32_t argb, uint32_t depth)
	{ (void)page; (void)x0; (void)y0; (void)x1; (void)y1; (void)what; (void)argb; (void)depth; }
	// pixels the CPU wrote (the linear frame buffer): `w` x `h` arcade pixels over the 4:3 part of a page, those of alpha 0
	// leave the page as it is
	virtual void voodoo_blit(int page, const uint32_t *argb, int stride, int w, int h) { (void)page; (void)argb; (void)stride; (void)w; (void)h; }
	// the page the monitor shows, as latch() does for the other pages; its colours through the lookup row lut_row (the
	// Voodoo's gamma table: r, g, b of the 256 entries) unless it is -1; black_margin > 0: that many columns (the page's,
	// before the scale) on each side of the 512 shown black, after the table (whose black may be a grey)
	virtual void voodoo_latch(int page, int visible_rows, int lut_row, int black_margin = 0) { (void)page; (void)visible_rows; (void)lut_row; (void)black_margin; }
};

std::unique_ptr<IVideoBackend> create_gl_backend();
std::unique_ptr<IVideoBackend> create_vk_backend();
