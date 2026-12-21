// MAME's rgbaint_t::bilinear_filter as its x64 build computes it (SSE2, src/emu/video/rgbsse.cpp), in plain C++: the
// same bits on every processor. MAME's ARM (NEON) and generic versions round differently, by a step here and there; this
// port's pictures are compared with MAME's x64 ones, so every build of it filters the x64 way.
//
// What the SSE2 sequence computes, lane by lane (channel k = byte k of the colour: b, g, r, a):
//   d = c01*u + c00*(256-u), e = c11*u + c10*(256-u)               (_mm_madd_epi16 with the scale table)
//   the 16-bit max of (d << 15) and (e >> 1) leaves the words e>>1 (low) and d>>1 (high) - d, e < 65536
//   ((d>>1)*(256-v) + (e>>1)*v) >> 15                              (_mm_madd_epi16, _mm_srli_epi32)
// which never exceeds 255, so the saturating packs change nothing.
#pragma once

#include <cstdint>

namespace bilinear_exact {

inline uint32_t channel(uint32_t c00, uint32_t c01, uint32_t c10, uint32_t c11, unsigned shift, uint32_t u, uint32_t v)
{
	const uint32_t a00 = (c00 >> shift) & 0xff, a01 = (c01 >> shift) & 0xff, a10 = (c10 >> shift) & 0xff, a11 = (c11 >> shift) & 0xff;
	const uint32_t d = a01 * u + a00 * (256 - u);
	const uint32_t e = a11 * u + a10 * (256 - u);
	return ((d >> 1) * (256 - v) + (e >> 1) * v) >> 15;
}

// the filtered colour, 0xAARRGGBB
inline uint32_t filter(uint32_t rgb00, uint32_t rgb01, uint32_t rgb10, uint32_t rgb11, uint8_t u, uint8_t v)
{
	return channel(rgb00, rgb01, rgb10, rgb11, 0, u, v) | (channel(rgb00, rgb01, rgb10, rgb11, 8, u, v) << 8) |
	       (channel(rgb00, rgb01, rgb10, rgb11, 16, u, v) << 16) | (channel(rgb00, rgb01, rgb10, rgb11, 24, u, v) << 24);
}

}
