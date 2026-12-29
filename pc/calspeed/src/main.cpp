// California Speed, for the Mac: the window, the clock, the controls and the files around the game.
#include "game/calls.h"
#include "game/gfx.h"
#include "game/host.h"
#include "game/names.h"
#include "gl.h"
#include "input/wheel_shake.h"
#include "video/png_io.h"
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace {
SDL_Window *s_window; SDL_GLContext s_gl;
cs::Disk s_disk;
std::string s_out = ".", s_kept_file; bool s_native = false; int s_free_play = -1, s_difficulty = -1;
std::multimap<int, std::pair<std::string, std::pair<uint32_t, int>>> s_script;
std::set<int> s_shots;
int s_tick = 0, s_frames = 0, s_shot_every = 0, s_pictures = 0, s_ram_at = -1; bool s_virtual = false, s_stats = false; int s_shown = 0;   // (--shown <width>: 1x as on a screen this wide, for the pictures of --shot)
uint64_t s_time = 0, s_zero = 0, s_slot = 0;
bool s_no_clock = false;                                           // (for tests: time never runs out)
uint32_t s_sys = 0, s_in1 = 0; int s_wheel = 0, s_gas = 0, s_brake = 0;

uint64_t micros() { return s_virtual ? s_time++ : (SDL_GetTicksNS() - s_zero) / 1000; }
void (*s_at_end)() = nullptr;
void keep()                                                        // the settings and the best times: written beside, then put in place
{
	if (s_kept_file.empty()) return;
	cs::Bytes b; game::kept(b); const std::string t = s_kept_file + ".new";
	{ std::ofstream f(t, std::ios::binary); f.write(reinterpret_cast<const char *>(b.data()), long(b.size())); if (!f) return; }
	std::rename(t.c_str(), s_kept_file.c_str());
}
void finish()
{
	keep();
	std::printf("%d ticks, %d pictures\n", s_tick, s_pictures);
	if (s_at_end) s_at_end();
	std::exit(0);
}
void shot(int n)
{
	std::vector<uint8_t> rgb; int w, h; game::gfx_read(rgb, w, h);
	char name[512]; std::snprintf(name, sizeof name, "%s/cs_%05d.png", s_out.c_str(), n);
	std::vector<uint8_t> px(size_t(w * h * 4), 255); for (size_t i = 0; i < size_t(w * h); i++) std::memcpy(&px[i * 4], &rgb[i * 3], 3);
	png_write_rgba(name, w, h, px.data());
}
void events()
{
	SDL_Event e;
	while (SDL_PollEvent(&e))
	{
		if (e.type == SDL_EVENT_QUIT) finish();
		if (e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) continue;
		if (e.key.key == SDLK_ESCAPE) finish();
		if (e.key.key == SDLK_5) game::coin(0);
		if (e.key.key == SDLK_F12) shot(s_tick);
	}
}
cs::Bytes s_wav; std::string s_wav_file; int64_t s_sound = 0;
void sound_by_tick()                                               // counted time: as many samples as the ticks have
{
	int16_t b[480]; for (; s_sound * 60 < int64_t(s_tick) * 31250; s_sound += 240) { game::snd_render(b); if (!s_wav_file.empty()) s_wav.insert(s_wav.end(), reinterpret_cast<uint8_t *>(b), reinterpret_cast<uint8_t *>(b + 480)); }
}
void SDLCALL sound_out(void *, SDL_AudioStream *st, int more, int) { int16_t b[480]; for (; more > 0; more -= int(sizeof b)) { game::snd_render(b); SDL_PutAudioStreamData(st, b, sizeof b); } }
void write_wav()
{
	std::ofstream f(s_wav_file, std::ios::binary); const uint32_t n = uint32_t(s_wav.size()); auto w4 = [&](uint32_t v) { f.write(reinterpret_cast<char *>(&v), 4); };
	f.write("RIFF", 4); w4(36 + n); f.write("WAVEfmt ", 8); w4(16); w4(2 << 16 | 1); w4(31250); w4(125000); w4(16 << 16 | 4); f.write("data", 4); w4(n); f.write(reinterpret_cast<const char *>(s_wav.data()), n);
}
void input()                                                       // 60 times a second
{
	s_tick++; if (s_virtual) sound_by_tick();
	if (s_tick % 60 == 0 && game::kept_dirty()) keep();
	for (auto [it, end] = s_script.equal_range(s_tick); it != end; ++it)
	{
		const auto &[port, v] = it->second; const auto &[mask, value] = v;
		if (port == "ANALOG0") s_wheel = (value - 128) * 100 / 127;
		else if (port == "ANALOG1") s_gas = value * 100 / 255;
		else if (port == "ANALOG2") s_brake = value * 100 / 255;
		else { uint32_t &p = port == "SYSTEM" ? s_sys : s_in1; if (value) { if (port == "SYSTEM" && (mask & 3) && !(p & mask)) game::coin(mask & 1 ? 0 : 1); p |= mask; } else p &= ~mask; }
	}
	auto cell = [](uint32_t a) -> int & { return *reinterpret_cast<int *>(game::host(a)); };
	if (s_no_clock && cell(game::k_Game) == 12) cell(0x80701d88) = 3600;
	uint32_t sys = s_sys, in1 = s_in1; int wheel = s_wheel, gas = s_gas, brake = s_brake;
	if (!s_virtual)
	{
		const bool *k = SDL_GetKeyboardState(nullptr); static float turn = 0;
		const float to = float(k[SDL_SCANCODE_RIGHT] - k[SDL_SCANCODE_LEFT]) * 80; turn += std::min(std::max(to - turn, -6.0f), 6.0f);
		if (turn != 0) wheel = int(turn);
		if (k[SDL_SCANCODE_UP]) gas = 100;
		if (k[SDL_SCANCODE_DOWN]) brake = 100;
		if (k[SDL_SCANCODE_1] || k[SDL_SCANCODE_RETURN]) sys |= 4;
		if (k[SDL_SCANCODE_F2]) sys |= 0x10;
		if (k[SDL_SCANCODE_MINUS]) sys |= 0x800;
		if (k[SDL_SCANCODE_EQUALS]) sys |= 0x1000;
		if (k[SDL_SCANCODE_R]) in1 |= 2;
		if (k[SDL_SCANCODE_Z]) in1 |= 0x10;
		if (k[SDL_SCANCODE_X]) in1 |= 0x20;
		if (k[SDL_SCANCODE_C]) in1 |= 0x40;
		static int gear = 0; for (int g = 0; g < 4; g++) if (k[SDL_SCANCODE_A + (g == 0 ? 0 : g == 1 ? 18 : g == 2 ? 3 : 5)]) gear = 0x1000 << g;   // A S D F
		in1 |= uint32_t(gear);
	}
	game::g_host.switches = sys << 16 | in1;
	if (s_stats && std::getenv("SHAKELOG"))                        // what the cabinet's wheel motor is made of and asked for (input/wheel_shake.h)
	{
		static WheelShake ws[3]; ShakeStrength st[3]; ShakeStrength::named("weak", st[0]); ShakeStrength::named("normal", st[1]); ShakeStrength::named("strong", st[2]);
		auto &h = game::g_host; const int state = *reinterpret_cast<int *>(game::host(game::k_Game)); Telemetry t; t.valid = true; t.car_hits = h.bumps; float v[3];
		for (int i = 0; i < 3; i++) v[i] = ws[i].tick(st[i], state == 12, t, h.force_low, h.force_high);
		if (state >= 10 && state <= 12) std::printf("SH %d state=%d motor=%d low=%d high=%d car=%u | %.2f %.2f %.2f\n", s_tick, state, h.force, h.force_low, h.force_high, h.bumps, v[0], v[1], v[2]);
		h.force_seen();
	}
	*game::host(game::k_ad8val) = uint8_t(int8_t(wheel)); *game::host(0x804919c9) = uint8_t(gas); *game::host(0x804919ca) = uint8_t(brake);
}
void present(int interval)
{
	s_pictures++;
	if (s_virtual) { if (interval > 0) s_time = (s_time * 60 / 1000000 + 1) * 1000000 / 60 + 1; }
	static int last = 0;
	for (int n = last + 1; n <= s_tick; n++) if (s_shots.count(n) || (s_shot_every && n % s_shot_every == 0)) shot(n);
	if (s_ram_at >= 0 && last < s_ram_at && s_tick >= s_ram_at) { std::ofstream f(s_out + "/ram", std::ios::binary); f.write(reinterpret_cast<char *>(game::g_ram), game::kRamSize); }
	last = s_tick;
	if (s_frames && s_tick >= s_frames) finish();
	if (!s_virtual || s_pictures % 16 == 0)
	{
		int w, h; SDL_GetWindowSizeInPixels(s_window, &w, &h); const int pw = std::min(w, h * 4 / 3), ph = pw * 3 / 4;
		if (!s_shown) game::gfx_shown(pw, ph);
		game::gfx_present((w - pw) / 2, (h - ph) / 2, pw, ph); SDL_GL_SwapWindow(s_window); events();
		if (s_native) game::gfx_resize(pw, ph);
	}
	if (!s_virtual && interval > 0)                                // not more than 60 a second, whatever the display's rate
	{
		const uint64_t slot = 1000000 / 60; uint64_t t = micros(); if (t > s_slot + 4 * slot) s_slot = t;
		s_slot += slot; if (s_slot > t + 1500) SDL_DelayNS((s_slot - t - 1500) * 1000);
	}
	if (s_stats && s_pictures % 60 == 0) std::printf("tick %d state %d lap/part %d place %.0f %.0f: %d triangles, %d draws, %d uploads\n", s_tick, *reinterpret_cast<int *>(game::host(game::k_Game)), *game::host(*reinterpret_cast<uint32_t *>(game::host(game::k_driver)) + 0x46e), *reinterpret_cast<float *>(game::host(*reinterpret_cast<uint32_t *>(game::host(game::k_driver)) + 0x10)), 0.0, game::g_gfx.triangles / 60, game::g_gfx.draws / 60, game::g_gfx.uploads), game::g_gfx = {};
}
void idle() { if (s_virtual) s_time += 500; else { SDL_DelayNS(500000); events(); } }
void log(int line, const char *t) { std::printf("[%d] %d: %s\n", s_tick, line, t); std::fflush(stdout); }

}   // namespace

int main(int argc, char **argv)
{
	std::string disk, inputs, err, moment; std::vector<std::string> calls; int w = 1280, h = 960;
	for (int i = 1; i < argc; i++)
	{
		const std::string a = argv[i]; auto next = [&] { return i + 1 < argc ? argv[++i] : ""; };
		if (a == "--disk") disk = next(); else if (a == "--resolution") { const std::string r = next(); s_native = r == "native"; if (const int by = std::atoi(r.c_str()); by == 1 || by == 2) w = 512 * by, h = 384 * by; } else if (a == "--size") std::sscanf(next(), "%dx%d", &w, &h);
		else if (a == "--inputs") inputs = next(); else if (a == "--frames") s_frames = std::atoi(next());
		else if (a == "--shot") s_shots.insert(std::atoi(next())); else if (a == "--shot-every") s_shot_every = std::atoi(next());
		else if (a == "--out") s_out = next(); else if (a == "--shown") { s_shown = std::atoi(next()); game::gfx_shown(s_shown, s_shown * 3 / 4); } else if (a == "--virtual") s_virtual = true; else if (a == "--stats") s_stats = true;
		else if (a == "--trace") game::g_host.trace = true; else if (a == "--ram-at") s_ram_at = std::atoi(next()); else if (a == "--keep") s_kept_file = next();
		else if (a == "--track") game::g_host.track = std::atoi(next()); else if (a == "--free-play") s_free_play = std::atoi(next()); else if (a == "--difficulty") s_difficulty = std::atoi(next()); else if (a == "--fps") game::g_host.board_pace = std::atoi(next()) < 60; else if (a == "--soft") game::g_host.sharp = false; else if (a == "--board-pace") game::g_host.board_pace = true; else if (a == "--drive") game::g_host.drive = std::atoi(next()); else if (a == "--no-clock") s_no_clock = true;
		else if (a == "--wav") s_wav_file = next(), s_at_end = write_wav;
		else if (a == "--moment") moment = next(); else if (a == "--call") calls.push_back(next());
	}
	if (!s_disk.open(disk, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
	if (!inputs.empty())
	{
		std::ifstream in(inputs); std::string l;
		while (std::getline(in, l)) { std::istringstream s(l); int f, v = 0; std::string p; uint32_t m = 0; if (!(s >> f >> p) || p[0] == '#') continue; if (p.rfind("ANALOG", 0) == 0) s >> v; else s >> std::hex >> m >> std::dec >> v; s_script.emplace(f, std::make_pair(p, std::make_pair(m, v))); }
	}
	if (!SDL_Init(SDL_INIT_VIDEO | (s_virtual ? 0 : SDL_INIT_AUDIO))) { std::fprintf(stderr, "%s\n", SDL_GetError()); return 1; }
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4); SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE); SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
	s_window = SDL_CreateWindow("California Speed", 1024, 768, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | (s_virtual ? SDL_WINDOW_HIDDEN : 0));
	if (!s_window || !(s_gl = SDL_GL_CreateContext(s_window))) { std::fprintf(stderr, "%s\n", SDL_GetError()); return 1; }
	SDL_GL_SetSwapInterval(s_virtual ? 0 : 1);
	if (!game::gfx_init(w, h, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
	game::g_ram = static_cast<uint8_t *>(std::calloc(game::kRamSize, 1));
	game::g_host.disk = &s_disk;
	if (!game::load_program()) { std::fprintf(stderr, "no program on the disk\n"); return 1; }
	if (s_kept_file.empty() && !s_virtual) if (char *d = SDL_GetPrefPath(nullptr, "CaliforniaSpeed")) { s_kept_file = std::string(d) + "kept"; SDL_free(d); }
	cs::Bytes kept; if (!s_kept_file.empty()) { std::ifstream f(s_kept_file, std::ios::binary); kept.assign(std::istreambuf_iterator<char>(f), {}); }
	game::Host &g = game::g_host;
	g.disk = &s_disk; g.micros = micros; g.input = input; g.idle = idle; g.log = log; g.present = present; g.reader = !s_virtual;
	s_zero = SDL_GetTicksNS();
	if (!moment.empty())                                           // one picture from the original's memory, to compare
	{
		std::ifstream f(moment, std::ios::binary); f.read(reinterpret_cast<char *>(game::g_ram), game::kRamSize);
		game::hold_ticks(true); game::gfx_textures_from_ram(); game::Args x{}; g.trace = true;
		for (const std::string &c : calls) if (const game::Entry *e = game::find(c.c_str())) e->fn(x); else std::fprintf(stderr, "no %s\n", c.c_str());
		shot(0); std::printf("%d triangles, %d draws\n", game::g_gfx.triangles, game::g_gfx.draws); return 0;
	}
	game::eer_init(kept.empty() ? nullptr : &kept); game::operator_settings(s_free_play, s_difficulty);
	if (!s_virtual) { const SDL_AudioSpec spec{SDL_AUDIO_S16LE, 2, 31250}; if (SDL_AudioStream *st = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, sound_out, nullptr)) SDL_ResumeAudioStreamDevice(st); else std::fprintf(stderr, "no sound: %s\n", SDL_GetError()); }
	game::game_main();
	return 0;
}
