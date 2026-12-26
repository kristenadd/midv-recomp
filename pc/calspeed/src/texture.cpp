// The file: +0 width, height, +8 the smallest and +C the largest level (as 256 >> n), +10 the aspect, +14 the format, +18 the
// YIQ table (16 Y bytes, 4 x 3 I and 4 x 3 Q, 9 bits with a sign), +41C the texels' bytes, +420 the key colour (-1 none; a palette's: its number), +424 flags
// (1: blended), +428 the palettes, +42C the colours of each, +430 where they are, from +434 the texels, the largest level first.
#include "texture.h"

#include <algorithm>

namespace cs {
namespace {
uint32_t pack(int r, int g, int b, int a) { return uint32_t(r) | uint32_t(g) << 8 | uint32_t(b) << 16 | uint32_t(a) << 24; }
int s9(const uint8_t *p) { const int v = (p[0] | p[1] << 8) & 511; return v & 256 ? v - 512 : v; }
int c8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
}

void yiq_table(const uint8_t *q, uint32_t out[256])
{
	for (int i = 0; i < 256; i++)
	{
		const int y = q[i >> 4];
		const uint8_t *a = q + 0x10 + 6 * (i >> 2 & 3), *b = q + 0x28 + 6 * (i & 3);
		out[i] = uint32_t(c8(y + s9(a) + s9(b))) << 16 | uint32_t(c8(y + s9(a + 2) + s9(b + 2))) << 8 | uint32_t(c8(y + s9(a + 4) + s9(b + 4)));
	}
}

bool decode_texels(const uint8_t *t, size_t n, int format, const uint32_t table[256], bool keyed, uint32_t key, uint32_t *out)
{
	const bool wide = format >= 8;
	for (; n; n--)
	{
		uint32_t v = *t++;
		if (wide) v |= uint32_t(*t++) << 8;
		uint32_t c = 0;                                                      // as the chip's 00RRGGBB
		int a = 255;
		switch (format)
		{
		case 0: c = uint32_t((v >> 5 & 7) * 255 / 7) << 16 | uint32_t((v >> 2 & 7) * 255 / 7) << 8 | uint32_t((v & 3) * 85); break;
		case 1: case 5: c = table[v] & 0xffffff; break;
		case 2: c = v * 0x010101u; a = int(v); break;
		case 3: c = v * 0x010101u; break;
		case 4: c = (v & 15) * 0x111111u; a = int(v >> 4) * 17; break;
		case 8: c = uint32_t((v >> 5 & 7) * 255 / 7) << 16 | uint32_t((v >> 2 & 7) * 255 / 7) << 8 | uint32_t((v & 3) * 85); a = int(v >> 8); break;
		case 9: case 14: c = table[v & 255] & 0xffffff; a = int(v >> 8); break;
		case 10: c = uint32_t((v >> 11) * 255 / 31) << 16 | uint32_t((v >> 5 & 63) * 255 / 63) << 8 | uint32_t((v & 31) * 255 / 31); break;
		case 11: c = uint32_t((v >> 10 & 31) * 255 / 31) << 16 | uint32_t((v >> 5 & 31) * 255 / 31) << 8 | uint32_t((v & 31) * 255 / 31); a = v & 0x8000 ? 255 : 0; break;
		case 12: c = (v >> 8 & 15) * 0x110000u | (v >> 4 & 15) * 0x1100u | (v & 15) * 0x11u; a = int(v >> 12) * 17; break;
		case 13: c = (v & 255) * 0x010101u; a = int(v >> 8); break;
		default: return false;
		}
		if (keyed && c == (key & 0xffffff)) a = 0;
		*out++ = pack(int(c >> 16 & 255), int(c >> 8 & 255), int(c & 255), a);
	}
	return true;
}

bool decode_fxb(const Bytes &f, Image &o, int palette)
{
	if (f.size() < 0x434) return false;
	const uint8_t *p = f.data();
	o = Image{};
	o.w = int(rd32(p));
	o.h = int(rd32(p + 4));
	const int small = int(rd32(p + 8)), large = int(rd32(p + 12));
	o.format = int(rd32(p + 0x14));
	if (o.w < 1 || o.h < 1 || o.w > 256 || o.h > 256 || small < large || small > 8) return false;
	uint32_t key = rd32(p + 0x420);
	o.keyed = key != 0xffffffffu;
	o.blended = rd32(p + 0x424) & 1;
	const bool wide = o.format >= 8;
	uint32_t pal[256] = {};
	if (o.format == 5 || o.format == 14)
	{
		o.palettes = std::max(1, int(rd32(p + 0x428)));
		const size_t n = rd32(p + 0x42c), at = rd32(p + 0x430) + size_t(std::clamp(palette, 0, o.palettes - 1)) * n * 4;
		for (size_t i = 0; i < n && i < 256 && at + 4 * i + 4 <= f.size(); i++) pal[i] = rd32(p + at + 4 * i);
		if (o.keyed && key < 256) key = pal[key];                                 // (there it is the colour's number)
	}
	uint32_t yiq[256] = {};
	if (o.format == 1 || o.format == 9) yiq_table(p + 0x18, yiq);
	const uint8_t *t = p + 0x434, *end = p + f.size();
	int w = o.w, h = o.h;
	for (int l = large; l <= small; l++, w = std::max(1, w / 2), h = std::max(1, h / 2))
	{
		const size_t n = size_t(w) * h * (wide ? 2 : 1);
		if (size_t(end - t) < n) break;
		std::vector<uint32_t> px(size_t(w) * h);
		if (!decode_texels(t, px.size(), o.format, o.format == 1 || o.format == 9 ? yiq : pal, o.keyed, key, px.data())) return false;
		t += n;
		o.level.push_back(std::move(px));
		o.levels++;
	}
	return o.levels > 0;
}

}   // namespace cs
