// The game's textures (.fxb): the chip's own formats, taken apart to RGBA with every level the file has.
#pragma once
#include "disk.h"

namespace cs {

struct Image
{
	int w = 0, h = 0, levels = 0;
	int format = 0;                    // 1 YIQ, 5 palette, 9 YIQ with alpha, 10 565, 11 1555, 12 4444, 14 palette with alpha ...
	bool blended = false;              // its flag: faces with it may go to the sorted, blended list
	bool keyed = false;                // has a key colour: those texels have alpha 0
	int palettes = 1;
	std::vector<std::vector<uint32_t>> level;   // R in the low byte
};
// palette: which of the file's palettes (the cars' colours)
bool decode_fxb(const Bytes &f, Image &out, int palette = 0);

// The pieces: a YIQ table (16 Y, 4 x 3 I, 4 x 3 Q) to 256 colours; texels of one format to RGBA, those of the key colour with alpha 0.
void yiq_table(const uint8_t *q, uint32_t out[256]);
bool decode_texels(const uint8_t *t, size_t n, int format, const uint32_t table[256], bool keyed, uint32_t key, uint32_t *out);

}   // namespace cs
