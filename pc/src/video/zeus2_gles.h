// Cruis'n Exotica's Zeus 2 drawn by an OpenGL ES 3.2 GPU: the renderer of the Android program, made for the Arcade1Up
// cabinet's small Mali-G52. The rules are those of the desktop's (zeus2_gpu.cpp with shader_src.h, kZeusFrag), without
// its extras (widescreen, replacement pictures, soft shadows); what differs is how it is handed to the GPU:
//  - a picture's polygons, palettes and clears are gathered, and go to the GPU in one piece at its end: one vertex buffer,
//    one palette texture, one pass over a page - a tile based GPU keeps the page in its tile memory meanwhile;
//  - a polygon's depth is the hardware's own where the Zeus' rules allow it (the test before the shader), else the shader's;
//  - the destination's factor is the alpha the shader puts out (no dual-source blending on this GPU; it is always grey);
//  - texture memory the game writes goes to the GPU only when a polygon reads it. In a race it writes its palettes into
//    16 MB that the GPU is reading, and the driver would copy all of it for each picture.
#pragma once

#include "zeus2.h"

#include <vector>

class Zeus2Gles final : public zeus2_gpu_sink
{
public:
	// The picture gathered is drawn, on the thread whose context is current. Where the host drew pixels itself (menus of the
	// power-up) the board's own picture `rgb` is put over it.
	void frame_end(zeus2_device &z, const uint32_t *rgb, int stride, int vis_w, int vis_h);
	void present(int x, int y, int w, int h);         // the page the monitor shows, over that part of the bound framebuffer
	bool read(std::vector<uint32_t> &rgb, int &w, int &h);   // (tests) that page, 0x00RRGGBB
	double fence_waited = 0.0;                          // seconds spent waiting for the GPU to have drawn a picture before
	void set_scale(int s) { m_scale = s; }             // (before the first picture) the pages' resolution
	bool ok() const { return m_ok; }
	// How many pictures the GPU may be behind. Never without a limit: with nothing to hold the emulation (the power-up runs
	// as fast as it can and shows nothing) the driver keeps every picture's buffers and copies of the textures until the GPU
	// has drawn it - the cabinet, with its 935 MB, hung and restarted.
	void set_behind(int n) { m_behind = n < 1 ? 1 : n > kFences ? kFences : n; }
	struct Stats { uint64_t pictures = 0, polygons = 0, draws = 0, verts = 0, palettes = 0, wave_rows = 0; } stats;

	void poly(zeus2_device &z, const zeus2_poly_extra_data &e, const zeus2_gpu_vertex *v, int n) override;
	void clear(zeus2_device &z, uint32_t addr, uint32_t pixels, uint32_t rgb, int32_t depth) override;
	void host_write(zeus2_device &z, uint32_t addr) override { m_host_rows[z.frame_row_of(addr) & 2047] = true; m_host_any = true; }
	void waveram_write(uint32_t word) override;

private:
	static constexpr int kW = 512, kH = 400, kPages = 2, kPalRows = 512, kPalTex = 3;
	static constexpr uint32_t kWaveRow = 1024;         // 32-bit words a row of the texture (4096 texels of a byte)
	static constexpr uint32_t kWaveRows = 4096;
	struct Vert
	{
		float x, y, z, upz, vpz, ooz, lpz;
		uint32_t a;      // texture start (22 bits, 32-bit words), format << 24, flags << 28: 1 solid, 2 blend, 4 far depth, 8 floored
		uint32_t b;      // width (12), transparent index << 12 (9), palette row << 21
		uint32_t c;      // source factor (9), destination factor << 9
		uint32_t solid;  // 0x00RRGGBB
		uint32_t zmin;
	};
	struct Cmd
	{
		enum { Draw, Clear } kind;
		int page;
		uint32_t first, count;                         // Draw: indices
		bool depth_test, depth_write, shader_depth;
		int x0, y0, x1, y1;                            // the clip, inclusive; Clear: rows y0..y1
		uint32_t rgb; int32_t depth;                   // Clear
	};
	bool init();
	bool wait_turn();
	void execute();
	void upload_wave();
	static int page_of(uint32_t row, uint32_t &local) { row %= uint32_t(kH * kPages); local = row % kH; return int(row / kH); }

	// A list that is written in place and keeps its memory (std::vector: a call and a copy for every vertex)
	template <class T> struct List
	{
		std::vector<T> mem;
		size_t n = 0;
		T *grow(size_t k) { if (n + k > mem.size()) mem.resize(std::max<size_t>(4096, (n + k) * 2)); T *p = mem.data() + n; n += k; return p; }
		size_t size() const { return n; }
		bool empty() const { return n == 0; }
		const T *data() const { return mem.data(); }
		void clear() { n = 0; }
	};
	List<Vert> m_verts;
	List<uint32_t> m_idx;
	std::vector<Cmd> m_cmds;
	std::vector<uint32_t> m_pals;                      // rows of 256
	uint32_t m_pal_version = 0;
	bool m_pal_have = false;                           // the palette in use has a row in m_pals
	const uint32_t *m_wave = nullptr;
	std::vector<uint8_t> m_wave_dirty = std::vector<uint8_t>(kWaveRows, 1);   // rows changed since they went to the GPU
	std::vector<uint8_t> m_wave_need = std::vector<uint8_t>(kWaveRows, 0);    // ... and read by a polygon of this picture
	bool m_wave_any_need = false;
	uint32_t m_dirty_lo = 0, m_dirty_hi = kWaveRows;
	std::vector<bool> m_host_rows = std::vector<bool>(2048, false);
	bool m_host_any = false;

	static constexpr int kFences = 8;
	void *m_fence[kFences] = {};                       // (GLsync) the ends of the last pictures
	int m_behind = 2, m_fence_at = 0;
	bool m_tried = false, m_ok = false;
	int m_scale = 1, m_shown = 0;
	unsigned m_prog[2] = {}, m_prog_show = 0, m_fbo[kPages] = {}, m_color[kPages] = {}, m_depth[kPages] = {}, m_tex_wave = 0,
	         m_tex_pal[kPalTex] = {}, m_tex_blit = 0, m_vao = 0, m_vao_none = 0, m_vbo = 0, m_ibo = 0;
	int m_pal_tex = 0, m_u_rect = -1, m_u_uv = -1;
};
