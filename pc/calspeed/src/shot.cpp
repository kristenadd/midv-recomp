// shot <disk> <ram image> <out.png> [w h]: draws the world of a moment of the original (its RAM) with the native renderer, to
// lay beside the original's own picture.
#include "renderer.h"
#include "video/png_io.h"
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstring>
using namespace cs;
static Bytes ram;
static uint32_t W(uint32_t a) { return rd32(&ram[a & 0x7fffff]); }
static float F(uint32_t a) { return rdf(&ram[a & 0x7fffff]); }
static Vec3 V(uint32_t a) { return {F(a), F(a + 4), F(a + 8)}; }
static Mat3 M(uint32_t a) { Mat3 m; for (int i = 0; i < 9; i++) m.m[i] = F(a + 4 * i); return m; }
int main(int c, char **v)
{
	Disk d; std::string err;
	if (c < 4 || !d.open(v[1], err)) { std::printf("%s\n", err.c_str()); return 1; }
	const int w = c > 5 ? atoi(v[4]) : 512, h = c > 5 ? atoi(v[5]) : 384;
	FILE *f = std::fopen(v[2], "rb"); ram.resize(8 << 20); std::fread(ram.data(), 1, ram.size(), f); std::fclose(f);
	SDL_Init(SDL_INIT_VIDEO);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4); SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1); SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
	SDL_Window *win = SDL_CreateWindow("shot", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
	if (!win || !SDL_GL_CreateContext(win)) { std::printf("%s\n", SDL_GetError()); return 1; }
	GLuint fb, col, dep; glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glGenTextures(1, &col); glBindTexture(GL_TEXTURE_2D, col); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, col, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glGenRenderbuffers(1, &dep); glBindRenderbuffer(GL_RENDERBUFFER, dep); glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h); glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, dep);
	Renderer r; Textures tx(d);
	if (!r.init(err)) { std::printf("%s\n", err.c_str()); return 1; }
	const int track = int(W(0x80701e00));
	char folder[32]; std::snprintf(folder, sizeof folder, "%s", reinterpret_cast<const char *>(&ram[(0x800e2ddc + track * 20) & 0x7fffff]));
	std::string path = folder; while (!path.empty() && path.back() == '/') path.pop_back();
	Camera cam; cam.view = M(0x80315518); cam.move = V(0x80315508); cam.slope_x = F(0x806dd538); cam.slope_y = F(0x806dd53c); cam.yaw = F(0x806dd4d0);
	std::printf("track %d %s, camera %.1f %.1f %.1f yaw %.3f, slopes %.3f %.3f, fog %06x, Game %u\n", track, path.c_str(), cam.move.x, cam.move.y, cam.move.z, cam.yaw, cam.slope_x, cam.slope_y, W(0x802f65f8), W(0x80701d80));
	r.begin(w, h, 0x808000);
	r.set_camera(cam); r.set_light(V(0x806dd590), F(0x806dd59c)); r.set_fog(&ram[0x2f65b8], W(0x802f65f8));
	const uint32_t car = W(0x80491740);
	std::vector<std::unique_ptr<GpuModel>> gs;
	const uint32_t g_objs[3] = {0x80491720, 0x80491748, 0x80491794};
	for (int i = 2; i >= 0; i--)
	{
		const uint32_t o = W(g_objs[i]);
		if (!o || !W(o + 0x6c)) continue;
		char n[17] = {}; std::memcpy(n, &ram[(o + 8) & 0x7fffff], 16);
		auto m = std::make_shared<Model>();
		if (!load_s1b(d, path + "/" + n + ".s1b", *m, err)) { std::printf("%s\n", err.c_str()); continue; }
		gs.push_back(r.upload(m, tx));
		Placing p; p.pos = V(o + 0x1c); p.turn = M(o + 0x3c); p.heading = F(o + 0x2c); p.sector = true;
		r.draw(*gs.back(), p);
	}
	auto mt = std::make_shared<Model>();
	if (load_p1(d, path + "/mount.p1", *mt, err)) { gs.push_back(r.upload(mt, tx)); Placing p; p.pos = V(car + 0x6d4); p.pos.y += 14000; p.ambient = 0.5f; mt->radius = 1e9f; r.draw(*gs.back(), p); }
	else std::printf("%s\n", err.c_str());
	r.flush_blended();
	std::vector<uint8_t> px(size_t(w) * h * 4), out(size_t(w) * h * 4);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
	for (int y = 0; y < h; y++) std::memcpy(&out[size_t(y) * w * 4], &px[size_t(h - 1 - y) * w * 4], size_t(w) * 4);
	std::printf("%d triangles, %d draws, gl error %x\n", r.triangles, r.draws, glGetError());
	return png_write_rgba(v[3], w, h, out.data()) ? 0 : 1;
}
