// What MAME's Zeus 2 video device (zeus2.cpp, BSD-3-Clause, copyright-holders: Aaron Giles) takes from MAME's framework,
// written out for the port: the polygon manager's triangle rasterizer and near-plane clip (src/devices/video/poly.h,
// BSD-3-Clause, copyright-holders: Ville Linde, Aaron Giles), rgb_t's arithmetic (src/lib/util/palette.h), the SSE2
// bilinear filter (src/emu/video/rgbutil.cpp, BSD-3-Clause, copyright-holders: Vas Crabb, Ryan Holtz), a rectangle.
// The rasterizer draws at once, on the calling thread: MAME queues the work for its threads and waits before anything
// that would change what a queued polygon reads (the palette, the microcode, the end of a frame), so a pixel ends up the
// same either way.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#if defined(__SSE2__) || defined(_M_X64)
#define ZEUS2_SSE2 1
#include <emmintrin.h>
#else
#define ZEUS2_SSE2 0
#endif
#include "bilinear_exact.h"

namespace zeus2c {

struct rectangle
{
	int min_x = 0, max_x = 0, min_y = 0, max_y = 0;
	rectangle() = default;
	rectangle(int minx, int maxx, int miny, int maxy) : min_x(minx), max_x(maxx), min_y(miny), max_y(maxy) {}
	int left() const { return min_x; }
	int right() const { return max_x; }
	int top() const { return min_y; }
	int bottom() const { return max_y; }
	int width() const { return max_x + 1 - min_x; }
	int height() const { return max_y + 1 - min_y; }
	bool contains(int x, int y) const { return x >= min_x && x <= max_x && y >= min_y && y <= max_y; }
	void set_origin(int x, int y) { max_x += x - min_x; max_y += y - min_y; min_x = x; min_y = y; }
};

// rgb_t of palette.h: 0xAARRGGBB with clamped arithmetic
class rgb_t
{
public:
	constexpr rgb_t() : m_data(0) {}
	constexpr rgb_t(uint32_t data) : m_data(data) {}
	constexpr rgb_t(uint8_t a, uint8_t r, uint8_t g, uint8_t b) : m_data((uint32_t(a) << 24) | (uint32_t(r) << 16) | (uint32_t(g) << 8) | b) {}
	constexpr operator uint32_t() const { return m_data; }
	constexpr uint8_t a() const { return m_data >> 24; }
	constexpr uint8_t r() const { return m_data >> 16; }
	constexpr uint8_t g() const { return m_data >> 8; }
	constexpr uint8_t b() const { return m_data >> 0; }
	rgb_t &scale8(uint8_t scale) { m_data = rgb_t(clamphi((a() * scale) >> 8), clamphi((r() * scale) >> 8), clamphi((g() * scale) >> 8), clamphi((b() * scale) >> 8)); return *this; }
	rgb_t &operator=(uint32_t rhs) { m_data = rhs; return *this; }
	rgb_t &operator+=(const rgb_t &rhs) { m_data = uint32_t(*this + rhs); return *this; }
	constexpr rgb_t operator+(const rgb_t &rhs) const { return rgb_t(clamphi(a() + rhs.a()), clamphi(r() + rhs.r()), clamphi(g() + rhs.g()), clamphi(b() + rhs.b())); }
	static constexpr uint8_t clamphi(int32_t value) { return (value > 255) ? 255 : value; }
private:
	uint32_t m_data;
};

#if ZEUS2_SSE2
// rgbaint_t::bilinear_filter as MAME builds it for x64 (SSE2)
struct rgbaint_t
{
	static __m128i scale_factor(uint8_t index)
	{
		alignas(16) static const struct Table
		{
			int16_t t[256][8];
			Table() { for (int i = 0; i < 256; i++) for (int j = 0; j < 8; j += 2) { t[i][j] = int16_t(i); t[i][j + 1] = int16_t(256 - i); } }
		} table;
		return *reinterpret_cast<const __m128i *>(&table.t[index][0]);
	}
	static uint32_t bilinear_filter(uint32_t rgb00, uint32_t rgb01, uint32_t rgb10, uint32_t rgb11, uint8_t u, uint8_t v)
	{
		__m128i color00 = _mm_cvtsi32_si128(int(rgb00));
		__m128i color01 = _mm_cvtsi32_si128(int(rgb01));
		__m128i color10 = _mm_cvtsi32_si128(int(rgb10));
		__m128i color11 = _mm_cvtsi32_si128(int(rgb11));
		color01 = _mm_unpacklo_epi8(color01, color00);
		color11 = _mm_unpacklo_epi8(color11, color10);
		color01 = _mm_unpacklo_epi8(color01, _mm_setzero_si128());
		color11 = _mm_unpacklo_epi8(color11, _mm_setzero_si128());
		color01 = _mm_madd_epi16(color01, scale_factor(u));
		color11 = _mm_madd_epi16(color11, scale_factor(u));
		color01 = _mm_slli_epi32(color01, 15);
		color11 = _mm_srli_epi32(color11, 1);
		color01 = _mm_max_epi16(color01, color11);
		color01 = _mm_madd_epi16(color01, scale_factor(v));
		color01 = _mm_srli_epi32(color01, 15);
		color01 = _mm_packs_epi32(color01, _mm_setzero_si128());
		color01 = _mm_packus_epi16(color01, _mm_setzero_si128());
		return uint32_t(_mm_cvtsi128_si32(color01));
	}
};

#else
// the same result in plain C++ on every other processor (bilinear_exact.h)
struct rgbaint_t
{
	static uint32_t bilinear_filter(uint32_t rgb00, uint32_t rgb01, uint32_t rgb10, uint32_t rgb11, uint8_t u, uint8_t v)
	{
		return bilinear_exact::filter(rgb00, rgb01, rgb10, rgb11, u, v);
	}
};
#endif

// poly_manager<float, ObjectType, MaxParams>: the parts zeus2.cpp uses
template <class Owner, class ObjectType, int MaxParams>
class poly_manager
{
public:
	struct vertex_t
	{
		vertex_t() {}
		vertex_t(float _x, float _y) { x = _x; y = _y; }
		float x, y;
		std::array<float, MaxParams> p;
	};
	struct extent_t
	{
		struct param_t { float start, dpdx; };
		int16_t startx, stopx;
		std::array<param_t, MaxParams> param;
		void *userdata;
	};
	using render_fn = void (Owner::*)(int32_t, const extent_t &, const ObjectType &, int);
	struct render_delegate
	{
		render_fn fn; Owner *owner;
		render_delegate(render_fn f, Owner *o) : fn(f), owner(o) {}
	};

	// one object at a time: it is drawn before the next is made
	struct object_ring { ObjectType obj{}; ObjectType &next() { obj = ObjectType{}; return obj; } };
	object_ring &object_data() { return m_objects; }
	void wait(const char * = nullptr) {}

	static int32_t round_coordinate(float value)
	{
		if (value >= float(std::numeric_limits<int32_t>::max()))
			return std::numeric_limits<int32_t>::max();
		const float ipart = std::floor(value);
		if (ipart < float(std::numeric_limits<int32_t>::min()))
			return std::numeric_limits<int32_t>::min();
		const float fpart = value - ipart;
		return int32_t(ipart) + ((fpart > 0.5f) ? 1 : 0);
	}

	template <int ParamCount>
	int zclip_if_less(int numverts, const vertex_t *v, vertex_t *outv, float clipval)
	{
		bool prevclipped = (v[numverts - 1].p[0] < clipval);
		vertex_t *nextout = outv;
		for (int vertnum = 0; vertnum < numverts; vertnum++)
		{
			bool thisclipped = (v[vertnum].p[0] < clipval);
			if (thisclipped != prevclipped)
			{
				const vertex_t &v1 = v[(vertnum == 0) ? (numverts - 1) : (vertnum - 1)];
				const vertex_t &v2 = v[vertnum];
				float frac = (clipval - v1.p[0]) / (v2.p[0] - v1.p[0]);
				nextout->x = v1.x + frac * (v2.x - v1.x);
				nextout->y = v1.y + frac * (v2.y - v1.y);
				for (int paramnum = 0; paramnum < ParamCount; paramnum++)
					nextout->p[paramnum] = v1.p[paramnum] + frac * (v2.p[paramnum] - v1.p[paramnum]);
				++nextout;
			}
			if (!thisclipped)
				*nextout++ = v[vertnum];
			prevclipped = thisclipped;
		}
		return int(nextout - outv);
	}

	template <int ParamCount>
	uint32_t render_triangle_fan(const rectangle &cliprect, const render_delegate &callback, int numverts, const vertex_t *v)
	{
		uint32_t pixels = 0;
		for (int vertnum = 2; vertnum < numverts; vertnum++)
			pixels += render_triangle<ParamCount>(cliprect, callback, v[0], v[vertnum - 1], v[vertnum]);
		return pixels;
	}

	template <int ParamCount>
	uint32_t render_triangle(const rectangle &cliprect, const render_delegate &callback, const vertex_t &_v1, const vertex_t &_v2, const vertex_t &_v3)
	{
		const vertex_t *v1 = &_v1, *v2 = &_v2, *v3 = &_v3;
		if (v2->y < v1->y) std::swap(v1, v2);
		if (v3->y < v2->y)
		{
			std::swap(v2, v3);
			if (v2->y < v1->y) std::swap(v1, v2);
		}
		const int32_t v1y = round_coordinate(v1->y);
		const int32_t v3y = round_coordinate(v3->y);
		const int32_t v1yclip = std::max(v1y, cliprect.top());
		const int32_t v3yclip = std::min(v3y, cliprect.bottom() + 1);
		if (v3yclip - v1yclip <= 0)
			return 0;

		const float dxdy_v1v2 = (v2->y == v1->y) ? 0.0f : (v2->x - v1->x) / (v2->y - v1->y);
		const float dxdy_v1v3 = (v3->y == v1->y) ? 0.0f : (v3->x - v1->x) / (v3->y - v1->y);
		const float dxdy_v2v3 = (v3->y == v2->y) ? 0.0f : (v3->x - v2->x) / (v3->y - v2->y);

		std::array<float, ParamCount> param_start{}, param_dpdx{}, param_dpdy{};
		if (ParamCount > 0)
		{
			const float a00 = v2->y - v3->y, a01 = v3->x - v2->x, a02 = v2->x * v3->y - v3->x * v2->y;
			const float a10 = v3->y - v1->y, a11 = v1->x - v3->x, a12 = v3->x * v1->y - v1->x * v3->y;
			const float a20 = v1->y - v2->y, a21 = v2->x - v1->x, a22 = v1->x * v2->y - v2->x * v1->y;
			const float det = a02 + a12 + a22;
			if (std::abs(det) < 0.00001f)
			{
				for (int i = 0; i < ParamCount; i++) { param_dpdx[i] = 0.0f; param_dpdy[i] = 0.0f; param_start[i] = v1->p[i]; }
			}
			else
			{
				const float idet = 1.0f / det;
				for (int i = 0; i < ParamCount; i++)
				{
					param_dpdx[i]  = idet * (v1->p[i] * a00 + v2->p[i] * a10 + v3->p[i] * a20);
					param_dpdy[i]  = idet * (v1->p[i] * a01 + v2->p[i] * a11 + v3->p[i] * a21);
					param_start[i] = idet * (v1->p[i] * a02 + v2->p[i] * a12 + v3->p[i] * a22);
				}
			}
		}

		uint32_t pixels = 0;
		extent_t extent;
		extent.userdata = nullptr;
		for (int32_t curscan = v1yclip; curscan < v3yclip; curscan++)
		{
			const float fully = float(curscan) + 0.5f;
			const float startx = v1->x + (fully - v1->y) * dxdy_v1v3;
			const float stopx = (fully < v2->y) ? v1->x + (fully - v1->y) * dxdy_v1v2 : v2->x + (fully - v2->y) * dxdy_v2v3;
			int32_t istartx = round_coordinate(startx);
			int32_t istopx = round_coordinate(stopx);
			if (istartx > istopx) std::swap(istartx, istopx);
			istartx = std::max(istartx, cliprect.left());
			istopx = std::min(istopx, cliprect.right() + 1);
			if (istartx >= istopx) istartx = istopx = 0;
			extent.startx = int16_t(istartx);
			extent.stopx = int16_t(istopx);
			pixels += uint32_t(istopx - istartx);
			const float fullstartx = float(istartx) + 0.5f;
			for (int i = 0; i < ParamCount; i++)
			{
				extent.param[i].start = param_start[i] + fullstartx * param_dpdx[i] + fully * param_dpdy[i];
				extent.param[i].dpdx = param_dpdx[i];
			}
			if (extent.startx < extent.stopx)
				(callback.owner->*callback.fn)(curscan, extent, m_objects.obj, 0);
		}
		return pixels;
	}

private:
	object_ring m_objects;
};

} // namespace zeus2c
