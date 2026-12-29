// The picture: takes the game's triangles, already on the screen (512 x 384 with 1/w), and draws them with OpenGL in batches.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace game {

bool gfx_init(int w, int h, std::string &err);                     // the size it draws at; the context must be current
void gfx_resize(int w, int h);                                     // between two pictures: what was drawn is gone
void gfx_shown(int w, int h);                                      // the size gfx_present will show it at: 512 x 384's flat pictures are drawn for that
void gfx_present(int x, int y, int w, int h);                      // the picture, with the board's gamma, into the window
void gfx_read(std::vector<uint8_t> &rgb, int &w, int &h);          // what gfx_present would show
void gfx_text(const char *cells, const uint8_t *colours, int columns, int rows);   // the operator's text over the picture
void gfx_textures_from_ram();
struct GfxStats { int64_t read_us = 0, bind_us = 0; int triangles = 0, draws = 0, textures = 0, uploads = 0; };   // (us: the game's thread opening files, making textures)
extern GfxStats g_gfx;
void gfx_ahead(const uint8_t *fxb, size_t size);                   // a texture's file, just read: to have it ready (from any thread)

}   // namespace game
