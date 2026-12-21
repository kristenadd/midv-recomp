// The game program everywhere but Windows (macOS first, Android and Linux next): SDL3 for the window, the sound, the
// keyboard and game controllers; the boards' own software renderers for the picture (the same pixels as MAME's). The
// games' code runs as on Windows: the recompiled program of the version, static and strict - nothing is translated or
// interpreted while the game runs (tools/recomp).
//
//   midv [--game usa|world|world24|offroad|exotica|calspeed] [--rom <zip>] [--chd <chd>] [--module <shared library>]
//        [--fullscreen] [--no-fast-boot] [--frames N --shot <png>]   (the last two: run N frames, save the picture, quit)
//        [--autoplay] [--window-shot <png> --window-shot-at F] [--quit-at F]
// --autoplay: coin, start and full throttle by themselves (a test of the whole program, as cruisn_headless --autoplay);
// --window-shot: what the window shows at frame F, read back from the renderer; --quit-at: ends at frame F.
//
// Without --rom the ROM sets are looked for in roms/ beside the program and in the folders above it; without --module the
// module in modules/ beside the program or in the build's modules folder. The saves (NVRAM) go to the user's data folder.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "audio/dcs2.h"
#include "cpu/mips3/mips3.h"
#include "cpu/mips3/mips3_recomp.h"
#include "machine/midvunit.h"
#include "machine/midzeus2.h"
#include "machine/seattle.h"
#include "machine/recomp_module.h"
#include "platform/os.h"
#include "video/png_io.h"

namespace {

bool file_exists(const std::string &p) { struct stat st{}; return stat(p.c_str(), &st) == 0; }
void make_dirs(const std::string &p)
{
	for (size_t i = 1; i <= p.size(); i++)
		if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755);
}

// ---- what the player does, the same for every board: the front end fills it, the board's adapter hands it on
struct Controls
{
	float wheel = 0.0f;        // -1 full left .. 1 full right
	float gas = 0.0f, brake = 0.0f;   // 0..1
	int gear = 1;              // 1..4
	bool coin = false, start = false, test = false, service = false;
	bool view[4] = {};
	bool radio = false, vol_down = false, vol_up = false;
};

// ---- a board, as the front end needs it
class Board
{
public:
	virtual ~Board() = default;
	virtual const char *title() const = 0;
	virtual bool start(std::string &err) = 0;   // ROMs, module, save; the machine reset
	virtual void boot() {}                      // the power-up run before the window shows (fast boot)
	virtual void frame(const Controls &c) = 0;  // one emulated frame
	virtual const uint32_t *picture(int &w, int &h, int &stride) const = 0;   // XRGB8888
	virtual double refresh_hz() const = 0;
	virtual bool stopped(std::string &why) const = 0;   // the static program met an address it has no block for
	virtual void save() = 0;
	// sound: interleaved 16-bit PCM, `channels` of them, at `rate`
	std::function<void(const int16_t *, int frames, int channels, double rate)> on_audio;
};

uint8_t wheel_byte(float w) { return uint8_t(std::clamp(128.0f + w * 112.0f, 16.0f, 240.0f)); }
uint8_t pedal_byte(float p) { return uint8_t(std::clamp(p * 255.0f, 0.0f, 255.0f)); }

// ---- the Midway V-Unit: Cruis'n USA, Cruis'n World, Off Road Challenge (main_win.cpp is the Windows program of it)
class VUnitBoard : public Board
{
public:
	VUnitBoard(std::string rom, std::string version, std::string module, std::string save_dir)
		: m_rom(std::move(rom)), m_version(std::move(version)), m_module(std::move(module)), m_save_dir(std::move(save_dir)) {}
	const char *title() const override { return m_offroad ? "Off Road Challenge" : m_world ? "Cruis'n World" : "Cruis'n USA"; }
	bool start(std::string &err) override
	{
		m_world = m_version.rfind("world-", 0) == 0;
		m_offroad = m_version.rfind("offroad", 0) == 0;
		if (!recomp_load_module(m_module, err)) { err = "the recompiled program: " + err; return false; }
		m = std::make_unique<MidVUnit>();
		if (!m->load_roms(m_rom, m_version, err)) return false;
		// the defaults of the Windows program's settings (config/settings.h), the software renderer's choices
		const int schedule = m_offroad ? (m->native_schedule_ready() ? 3 : 0) : (m_world || m->usa_label("MWAIT0")) ? 3 : 1;
		m->rom_patches.cruise_leg_rate = !m_world && !m_offroad;
		m->steady_cadence = schedule;
		m->rom_patches.world_garage_timeout = true;
		m->cpu_debug().jit_enabled = true;
		m->reset();
		if (m_offroad) m->steady_cadence = m->native_schedule_ready() ? 3 : 0;   // (the reset's hooks find Off Road's waits)
		// static and strict, as the game programs run (main_win.cpp)
		m->cpu_debug().jit_static = m->cpu_debug().jit_strict = true;
		if (m->dcs()) m->dcs()->cpu_debug().jit_static = m->dcs()->cpu_debug().jit_strict = true;
		m_nv = m_save_dir + "/" + m_version + ".nv";
		if (!m->load_nvram(m_nv)) m->load_default_nvram();   // (the factory values, calibrated)
		m_dsw = m_offroad ? 0xfffd : m_world ? 0xf9ec : 0xf9bf;
		m->inputs.dsw = m_dsw;
		m->on_audio = [this](const int16_t *b, int n, double rate) { if (on_audio) on_audio(b, n, 1, rate); };
		return true;
	}
	void boot() override
	{
		// the power-up tests run without a picture until the attract mode draws (main_win.cpp, boot_to_attract)
		auto keep = m->on_audio;
		m->on_audio = nullptr;
		m->gpu_hidden = true;
		for (int f = 0; f < 6000; f++)
		{
			m->inputs = MachineInputs{};
			m->inputs.dsw = m_dsw;
			m->run_frame();
			if ((m_world || f > 400) && m->quads_last_frame > 50) break;
		}
		m->gpu_show();
		m->on_audio = keep;
	}
	void frame(const Controls &c) override
	{
		MachineInputs &in = m->inputs;
		in = MachineInputs{};
		in.dsw = m_dsw;
		if (c.coin) in.in0 &= ~in0bit::COIN1;
		if (c.start) in.in0 &= ~in0bit::START;
		if (c.test) in.in0 &= ~in0bit::TEST;
		if (c.service) in.in0 &= ~in0bit::SERVICE;
		if (c.vol_down) in.in0 &= ~in0bit::VOLDN;
		if (c.vol_up) in.in0 &= ~in0bit::VOLUP;
		if (c.view[0]) in.in1 &= ~in1bit::VIEW1;
		if (c.view[1]) in.in1 &= ~in1bit::VIEW2;
		if (c.view[2]) in.in1 &= ~in1bit::VIEW3;
		if (c.radio) in.in1 &= ~in1bit::RADIO;
		in.wheel = wheel_byte(c.wheel);
		in.accel = pedal_byte(c.gas);
		in.brake = pedal_byte(c.brake);
		in.gear = c.gear;
		m->run_frame();
	}
	const uint32_t *picture(int &w, int &h, int &stride) const override
	{
		w = m->screen_w(); h = m->screen_h(); stride = MidVUnit::FRAME_STRIDE;
		return m->frame_rgba();
	}
	double refresh_hz() const override { return m->refresh_hz(); }
	bool stopped(std::string &why) const override
	{
		auto &c = m->cpu_debug();
		if (c.recomp_stopped) { char t[96]; std::snprintf(t, sizeof t, "main CPU at %06X", c.recomp_stop_pc); why = t; return true; }
		if (m->dcs() && m->dcs()->cpu_debug().recomp_stopped) { char t[96]; std::snprintf(t, sizeof t, "sound CPU at %04X", m->dcs()->cpu_debug().recomp_stop_pc); why = t; return true; }
		return false;
	}
	void save() override { make_dirs(m_save_dir); m->save_nvram(m_nv); }

private:
	std::string m_rom, m_version, m_module, m_save_dir, m_nv;
	std::unique_ptr<MidVUnit> m;
	bool m_world = false, m_offroad = false;
	uint16_t m_dsw = 0xf9bf;
};

// whether a picture has colour in it - a tenth of its pixels clearly coloured, red or blue the strongest: the power-up's
// test screens are grey and white (main_zeus2_win.cpp, z_colourful; main_seattle_win.cpp)
bool colourful(const uint32_t *px, int w, int h, int stride)
{
	if (w <= 0 || h <= 0) return false;
	int coloured = 0, n = 0;
	for (int y = 0; y < h; y += 4)
		for (int x = 0; x < w; x += 4, n++)
		{
			const uint32_t p = px[size_t(y) * stride + x];
			const int r = int(p >> 16) & 0xff, g = int(p >> 8) & 0xff, b = int(p) & 0xff;
			if (std::max({r, g, b}) - std::min({r, g, b}) > 60 && g < std::max(r, b)) coloured++;
		}
	return coloured * 10 > n;
}

// ---- the Zeus 2 board: Cruis'n Exotica (main_zeus2_win.cpp)
class Zeus2Board : public Board
{
public:
	Zeus2Board(std::string rom, std::string version, std::string module, std::string save_dir)
		: m_rom(std::move(rom)), m_version(std::move(version)), m_module(std::move(module)), m_nv_dir(std::move(save_dir) + "/" + m_version) {}
	const char *title() const override { return "Cruis'n Exotica"; }
	bool start(std::string &err) override
	{
		if (!recomp_load_module(m_module, err)) { err = "the recompiled program: " + err; return false; }
		m = std::make_unique<MidZeus2>();
		if (!m->load_roms(m_rom, m_version, err)) return false;
		for (auto *c : {&m->cpu_debug().jit_enabled, &m->cpu_debug().recomp_enabled, &m->cpu_debug().jit_static, &m->cpu_debug().jit_strict}) *c = true;
		auto &d = m->dcs()->cpu_debug();
		d.jit_enabled = d.recomp_enabled = d.jit_static = d.jit_strict = true;
		m->set_display(1, 0);
		m->inputs.dips = 0xfbff;   // (settings.h dsw_exotica)
		const bool have_save = m->load_nvram(m_nv_dir);
		m->reset();
		if (!have_save)
		{
			// a new cabinet's calibration (main_zeus2_win.cpp kFirstCalibration): TEST, the wheel centred, left, right, the
			// gas and the brake at their ends - then the board tests itself; the save holds what the game wrote
			struct Step { int frame; int what; int value; };   // what: 0 TEST held (value 1/0), 1..3 ANALOG<n>
			static const Step cal[] = {
				{1000, 0, 1}, {1010, 0, 0}, {1050, 3, 16}, {1100, 0, 1}, {1110, 0, 0}, {1150, 3, 240}, {1200, 0, 1}, {1210, 0, 0},
				{1250, 3, 128}, {1250, 2, 255}, {1300, 0, 1}, {1310, 0, 0}, {1350, 2, 0}, {1350, 1, 255}, {1400, 0, 1}, {1410, 0, 0}, {1450, 1, 0}};
			bool test = false;
			int analog[4] = {0, 0, 0, 128};
			for (int f = 1; f <= 2400; f++)
			{
				m->run_frame();
				for (const Step &s : cal) if (s.frame == f) { if (s.what == 0) test = s.value != 0; else analog[s.what] = s.value; }
				ZeusInputs &zi = m->inputs;
				zi.system = test ? uint16_t(0xffff & ~0x0010) : 0xffff;
				zi.in1 = 0xffff; zi.keypad = 0xffff; zi.gear = 0;
				zi.wheel = uint8_t(analog[3]); zi.gas = uint8_t(analog[2]); zi.brake = uint8_t(analog[1]);
			}
			make_dirs(m_nv_dir);
			m->save_nvram(m_nv_dir);
			m->load_nvram(m_nv_dir);
			m->reset();
		}
		m->on_audio = [this](const int16_t *b, int n, double rate) { if (on_audio) on_audio(b, n, 2, rate); };
		return true;
	}
	void boot() override
	{
		auto keep = m->on_audio;
		m->on_audio = nullptr;
		for (int f = 0; f < 4000; f++)
		{
			idle_inputs();
			m->run_frame();
			int w, h, s;
			const uint32_t *px = picture(w, h, s);
			if (f > 300 && colourful(px, w, h, s)) break;
		}
		m->on_audio = keep;
	}
	void frame(const Controls &c) override
	{
		ZeusInputs &zi = m->inputs;
		idle_inputs();
		auto low = [](uint16_t &w, bool on, uint16_t bit) { if (on) w &= uint16_t(~bit); };
		low(zi.system, c.coin, 0x0001);
		low(zi.system, c.start, 0x0004);
		low(zi.system, c.test, 0x0010);
		low(zi.system, c.service, 0x0040);
		low(zi.system, c.vol_down, 0x0800);
		low(zi.system, c.vol_up, 0x1000);
		low(zi.in1, c.radio, 0x0002);
		low(zi.in1, c.view[0], 0x0010);
		low(zi.in1, c.view[1], 0x0020);
		low(zi.in1, c.view[2], 0x0040);
		zi.gear = c.gear;
		zi.wheel = wheel_byte(c.wheel);
		zi.gas = pedal_byte(c.gas);
		zi.brake = pedal_byte(c.brake);
		m->run_frame();
	}
	const uint32_t *picture(int &w, int &h, int &stride) const override
	{
		w = m->display_w(); h = m->display_h(); stride = m->display_stride();
		return m->display_rgb();
	}
	double refresh_hz() const override { return m->refresh_hz(); }
	bool stopped(std::string &why) const override
	{
		if (m->cpu_debug().recomp_stopped) { char t[96]; std::snprintf(t, sizeof t, "main CPU at %06X", m->cpu_debug().recomp_stop_pc); why = t; return true; }
		if (m->dcs()->cpu_debug().recomp_stopped) { char t[96]; std::snprintf(t, sizeof t, "sound CPU at %04X", m->dcs()->cpu_debug().recomp_stop_pc); why = t; return true; }
		return false;
	}
	void save() override { make_dirs(m_nv_dir); m->save_nvram(m_nv_dir); }

private:
	void idle_inputs()
	{
		ZeusInputs &zi = m->inputs;
		zi.system = 0xffff; zi.in1 = 0xffff; zi.keypad = 0xffff; zi.gear = 1;
		zi.wheel = 0x80; zi.gas = 0; zi.brake = 0;
	}
	std::string m_rom, m_version, m_module, m_nv_dir;
	std::unique_ptr<MidZeus2> m;
};

// ---- the Seattle board: California Speed (main_seattle_win.cpp)
class SeattleBoard : public Board
{
public:
	SeattleBoard(std::string rom, std::string chd, std::string version, std::string module, std::string save_dir)
		: m_rom(std::move(rom)), m_chd(std::move(chd)), m_version(std::move(version)), m_module(std::move(module)), m_nv_dir(std::move(save_dir) + "/" + m_version) {}
	const char *title() const override { return "California Speed"; }
	bool start(std::string &err) override
	{
		if (!recomp_load_module(m_module, err)) { err = "the recompiled program: " + err; return false; }
		m = std::make_unique<Seattle>();
		if (!m->load(m_rom, m_chd, m_version, err)) return false;
		std::string alog;
		if (!mips::mips3_recomp_attach(m->cpu(), m_version, alog)) { err = "the recompiled program has no MIPS blocks for " + m_version + ": " + alog; return false; }
		m->cpu().strict = true;
		auto &d = m->dcs()->cpu_debug();
		d.jit_enabled = d.recomp_enabled = d.jit_static = d.jit_strict = true;
		m->inputs.dips = 0xffff;   // (settings.h dsw_calspeed)
		m->load_nvram(m_nv_dir);
		m->reset();
		m->on_audio = [this](const int16_t *b, int n, double rate) { if (on_audio) on_audio(b, n, 2, rate); };
		return true;
	}
	void boot() override
	{
		// the boot ROM and the game test the board, load from the disk and calibrate the wheel: until the game's first
		// picture with colour in it
		auto keep = m->on_audio;
		m->on_audio = nullptr;
		for (int f = 0; f < 4000; f++)
		{
			idle_inputs();
			m->run_frame();
			int w, h, s;
			const uint32_t *px = picture(w, h, s);
			if (f > 600 && colourful(px, w, h, s)) break;
		}
		m->on_audio = keep;
	}
	void frame(const Controls &c) override
	{
		SeattleInputs &si = m->inputs;
		idle_inputs();
		auto low = [](uint16_t &w, bool on, uint16_t bit) { if (on) w &= uint16_t(~bit); };
		low(si.system, c.coin, 0x0001);
		low(si.system, c.start, 0x0004);
		low(si.system, c.test, 0x0010);
		low(si.system, c.service, 0x0040);
		low(si.system, c.vol_down, 0x0800);
		low(si.system, c.vol_up, 0x1000);
		low(si.in1, c.radio, 0x0002);
		low(si.in1, c.view[0], 0x0010);
		low(si.in1, c.view[1], 0x0020);
		low(si.in1, c.view[2], 0x0040);
		si.gear = c.gear;
		si.analog[0] = wheel_byte(c.wheel);
		si.analog[1] = pedal_byte(c.gas);
		si.analog[2] = pedal_byte(c.brake);
		m->run_frame();
	}
	const uint32_t *picture(int &w, int &h, int &stride) const override
	{
		w = m->frame_w(); h = m->frame_h(); stride = m->frame_stride();
		return m->frame();
	}
	double refresh_hz() const override { return m->refresh_hz(); }
	bool stopped(std::string &why) const override
	{
		why = m->stopped_reason();
		if (!why.empty()) return true;
		if (m->dcs()->cpu_debug().recomp_stopped) { char t[96]; std::snprintf(t, sizeof t, "sound CPU at %04X", m->dcs()->cpu_debug().recomp_stop_pc); why = t; return true; }
		return false;
	}
	void save() override { make_dirs(m_nv_dir); m->save_nvram(m_nv_dir); }

private:
	void idle_inputs()
	{
		SeattleInputs &si = m->inputs;
		si.system = 0xffff; si.in1 = 0xffff; si.in2 = 0xffff; si.gear = 1;
		si.analog[0] = 0x80; si.analog[1] = 0; si.analog[2] = 0;
	}
	std::string m_rom, m_chd, m_version, m_module, m_nv_dir;
	std::unique_ptr<Seattle> m;
};

// ---- finding things
std::string find_upwards(const std::string &start_dir, const std::string &rel)
{
	std::string d = start_dir;
	for (int i = 0; i < 6; i++)
	{
		const std::string p = d + rel;
		if (file_exists(p)) return p;
		if (d.size() <= 1) break;
		const size_t s = d.find_last_of('/', d.size() - 2);
		if (s == std::string::npos) break;
		d = d.substr(0, s + 1);
	}
	return std::string();
}

struct GameInfo { const char *key, *version, *zip; };
const GameInfo kGames[] = {
	{"usa", "4.5", "crusnusa"},
	{"world", "world-2.5", "crusnwld"},
	{"world24", "world-2.4", "crusnwld"},
	{"world13", "world-1.3", "crusnwld"},
	{"offroad", "offroad-1.63", "offroadc"},
	{"exotica", "exotica-2.4", "crusnexo"},
	{"calspeed", "calspeed-2.1a", "calspeed"},
};

#if defined(__APPLE__)
const char *const kModuleExt = ".dylib";
#else
const char *const kModuleExt = ".so";
#endif

// ---- the sound: one SDL stream, made when the board first says at which rate it plays
struct Sound
{
	SDL_AudioStream *stream = nullptr;
	int channels = 0, rate = 0;
	bool failed = false;
	void push(const int16_t *b, int frames, int ch, double r)
	{
		if (failed) return;
		const int ir = int(std::lround(r));
		if (!stream || ch != channels || std::abs(ir - rate) > 1)
		{
			if (stream) SDL_DestroyAudioStream(stream);
			SDL_AudioSpec spec{SDL_AUDIO_S16, ch, ir};
			stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
			if (!stream) { std::fprintf(stderr, "sound: %s\n", SDL_GetError()); failed = true; return; }
			channels = ch; rate = ir;
			SDL_ResumeAudioStreamDevice(stream);
		}
		SDL_PutAudioStreamData(stream, b, frames * ch * int(sizeof(int16_t)));
	}
	// the sound queued and not played yet, in seconds (-1: no sound)
	double queued() const { return stream && rate ? double(SDL_GetAudioStreamQueued(stream)) / double(rate * channels * 2) : -1.0; }
	void clear() { if (stream) SDL_ClearAudioStream(stream); }
	// (before SDL_Quit: a stream destroyed after it reaches for SDL's freed audio state - every exit crashed so)
	void close() { if (stream) SDL_DestroyAudioStream(stream); stream = nullptr; }
	~Sound() { close(); }
};

// ---- the keyboard and the game controllers
struct Input
{
	float key_wheel = 0.0f;
	bool shift_up_was = false, shift_down_was = false;
	SDL_Gamepad *pad = nullptr;

	void open_pads()
	{
		if (pad) return;
		int n = 0;
		SDL_JoystickID *ids = SDL_GetGamepads(&n);
		if (ids && n > 0) pad = SDL_OpenGamepad(ids[0]);
		SDL_free(ids);
		if (pad) std::fprintf(stderr, "controller: %s\n", SDL_GetGamepadName(pad));
	}
	void read(Controls &c, double dt)
	{
		const bool *k = SDL_GetKeyboardState(nullptr);
		// the wheel from the keyboard turns at a steady rate and comes back to the centre by itself
		const int dir = (k[SDL_SCANCODE_RIGHT] ? 1 : 0) - (k[SDL_SCANCODE_LEFT] ? 1 : 0);
		if (dir) key_wheel = std::clamp(key_wheel + float(dir) * float(dt) * 3.0f, -1.0f, 1.0f);
		else key_wheel = key_wheel > 0 ? std::max(0.0f, key_wheel - float(dt) * 5.0f) : std::min(0.0f, key_wheel + float(dt) * 5.0f);
		c.wheel = key_wheel;
		c.gas = k[SDL_SCANCODE_UP] || k[SDL_SCANCODE_X] ? 1.0f : 0.0f;
		c.brake = k[SDL_SCANCODE_DOWN] || k[SDL_SCANCODE_Z] ? 1.0f : 0.0f;
		c.coin = k[SDL_SCANCODE_5] || k[SDL_SCANCODE_C];
		c.start = k[SDL_SCANCODE_1] || k[SDL_SCANCODE_RETURN];
		c.test = k[SDL_SCANCODE_F2];
		c.service = k[SDL_SCANCODE_9];
		c.view[0] = k[SDL_SCANCODE_Q];
		c.view[1] = k[SDL_SCANCODE_W];
		c.view[2] = k[SDL_SCANCODE_E];
		c.view[3] = k[SDL_SCANCODE_T];
		c.radio = k[SDL_SCANCODE_R];
		c.vol_down = k[SDL_SCANCODE_MINUS];
		c.vol_up = k[SDL_SCANCODE_EQUALS];
		bool up = k[SDL_SCANCODE_A] || k[SDL_SCANCODE_SPACE], down = k[SDL_SCANCODE_S];
		for (int g = 0; g < 4; g++) if (k[SDL_SCANCODE_F5 + g]) c.gear = g + 1;   // (F5..F8: a gear directly)
		if (pad)
		{
			const float lx = float(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX)) / 32767.0f;
			if (std::fabs(lx) > 0.08f) c.wheel = std::clamp(lx, -1.0f, 1.0f);
			c.gas = std::max(c.gas, float(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) / 32767.0f);
			c.brake = std::max(c.brake, float(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)) / 32767.0f);
			if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH)) c.gas = 1.0f;
			if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST)) c.brake = 1.0f;
			c.start |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START);
			c.coin |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK);
			c.view[0] |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH);
			c.view[1] |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST);
			c.view[2] |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP);
			c.radio |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
			up |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
			down |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
		}
		// sequential shifting: up and down step through the four gears
		if (up && !shift_up_was) c.gear = std::min(4, c.gear + 1);
		if (down && !shift_down_was) c.gear = std::max(1, c.gear - 1);
		shift_up_was = up; shift_down_was = down;
	}
};

}

int main(int argc, char **argv)
{
	std::string game, rom, chd, module, shot;
	bool fullscreen = false, fast_boot = true, autoplay = false;
	int frames_then_quit = 0, window_shot_at = -1, quit_at = -1;
	std::string window_shot;
	for (int i = 1; i < argc; i++)
	{
		const std::string a = argv[i];
		auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
		if (a == "--game") game = next();
		else if (a == "--rom") rom = next();
		else if (a == "--chd") chd = next();
		else if (a == "--module") module = next();
		else if (a == "--fullscreen") fullscreen = true;
		else if (a == "--no-fast-boot") fast_boot = false;
		else if (a == "--frames") frames_then_quit = std::atoi(next().c_str());
		else if (a == "--shot") shot = next();
		else if (a == "--autoplay") autoplay = true;
		else if (a == "--window-shot") window_shot = next();
		else if (a == "--window-shot-at") window_shot_at = std::atoi(next().c_str());
		else if (a == "--quit-at") quit_at = std::atoi(next().c_str());
		else if (a == "--help" || a == "-h")
		{
			std::printf("midv [--game usa|world|world24|world13|offroad|exotica|calspeed] [--rom zip] [--chd chd] [--module lib] [--fullscreen]\n"
			            "keys: arrows steer/gas/brake (also Z brake, X gas), 5 or C coin, 1 or Enter start, A/Space shift up, S shift down,\n"
			            "      F5-F8 gear 1-4, Q W E T views, R radio, F2 test, 9 service, -/= volume, P pause, F11 or Cmd+F full screen, Esc quit\n");
			return 0;
		}
	}
	if (game.empty() && frames_then_quit == 0)
	{
		// no game named (started from the Finder, say): the player picks one
		if (!SDL_Init(SDL_INIT_VIDEO)) { std::fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
		static const SDL_MessageBoxButtonData buttons[] = {
			{0, 5, "Quit"}, {0, 4, "California Speed"}, {0, 3, "Cruis'n Exotica"}, {0, 2, "Off Road Challenge"},
			{0, 1, "Cruis'n World"}, {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Cruis'n USA"}};
		const SDL_MessageBoxData box{SDL_MESSAGEBOX_INFORMATION, nullptr, "MidV Recomp", "Which game?", int(SDL_arraysize(buttons)), buttons, nullptr};
		int choice = 5;
		if (!SDL_ShowMessageBox(&box, &choice)) choice = 0;
		static const char *const keys[] = {"usa", "world", "offroad", "exotica", "calspeed"};
		if (choice < 0 || choice >= 5) return 0;
		game = keys[choice];
	}
	if (game.empty()) game = "usa";
	const GameInfo *gi = nullptr;
	for (const GameInfo &g : kGames) if (game == g.key) gi = &g;
	if (!gi) { std::fprintf(stderr, "unknown game %s\n", game.c_str()); return 2; }
	const std::string exe = os::exe_dir();
	if (rom.empty()) rom = find_upwards(exe, std::string("roms/") + gi->zip + ".zip");
	if (rom.empty()) { std::fprintf(stderr, "%s.zip not found: give it with --rom\n", gi->zip); return 1; }
	if (module.empty())
	{
		module = find_upwards(exe, std::string("modules/") + gi->version + kModuleExt);
		if (module.empty()) module = find_upwards(exe, std::string("build-mac/modules/") + gi->version + kModuleExt);
	}
	if (module.empty()) { std::fprintf(stderr, "no recompiled program for %s: build it (cmake -DCRUISN_ROMS=...) or give it with --module\n", gi->version); return 1; }

	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) { std::fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
	char *pref = SDL_GetPrefPath("MidVRecomp", "MidVRecomp");
	const std::string save_dir = std::string(pref ? pref : "./") + "nvram";
	SDL_free(pref);

	std::unique_ptr<Board> board;
	if (game == "exotica") board = std::make_unique<Zeus2Board>(rom, gi->version, module, save_dir);
	else if (game == "calspeed")
	{
		// the disk as MAME keeps it: calspeed/calspeed.chd beside the zip
		if (chd.empty()) chd = rom.substr(0, rom.find_last_of('/') + 1) + "calspeed/calspeed.chd";
		if (!file_exists(chd)) { std::fprintf(stderr, "California Speed's disk %s not found: give it with --chd\n", chd.c_str()); return 1; }
		board = std::make_unique<SeattleBoard>(rom, chd, gi->version, module, save_dir);
	}
	else board = std::make_unique<VUnitBoard>(rom, gi->version, module, save_dir);
	std::string err;
	if (!board->start(err)) { std::fprintf(stderr, "%s: %s\n", board->title(), err.c_str()); SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, board->title(), err.c_str(), nullptr); return 1; }
	std::fprintf(stderr, "%s: %s, recompiled program %s\n", board->title(), rom.c_str(), module.c_str());

	const bool headless = frames_then_quit > 0;
	SDL_Window *win = nullptr;
	SDL_Renderer *ren = nullptr;
	SDL_Texture *tex = nullptr;
	if (!headless)
	{
		win = SDL_CreateWindow(board->title(), 1024, 768, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
		ren = win ? SDL_CreateRenderer(win, nullptr) : nullptr;
		if (!ren) { std::fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
		SDL_SetRenderVSync(ren, 1);
		SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
		SDL_RenderClear(ren);
		SDL_RenderPresent(ren);
		SDL_RaiseWindow(win);
	}
	if (fast_boot) board->boot();

	Sound sound;
	if (!headless) board->on_audio = [&sound](const int16_t *b, int n, int ch, double r) { sound.push(b, n, ch, r); };
	Input input;
	input.open_pads();
	Controls controls;
	bool quit = false, paused = false;
	const double hz = board->refresh_hz();
	uint64_t frames = 0, presents = 0;
	const double t_start = os::seconds();
	double emu_time = t_start, last_t = emu_time;
	int tex_w = 0, tex_h = 0;
	std::string why;
	while (!quit)
	{
		SDL_Event ev;
		while (SDL_PollEvent(&ev))
		{
			if (ev.type == SDL_EVENT_QUIT) quit = true;
			else if (ev.type == SDL_EVENT_GAMEPAD_ADDED) input.open_pads();
			else if (ev.type == SDL_EVENT_GAMEPAD_REMOVED && input.pad && ev.gdevice.which == SDL_GetGamepadID(input.pad)) { SDL_CloseGamepad(input.pad); input.pad = nullptr; }
			else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat)
			{
				const SDL_Keycode k = ev.key.key;
				if (k == SDLK_ESCAPE) quit = true;
				else if (k == SDLK_P) { paused = !paused; sound.clear(); emu_time = os::seconds(); }
				else if (k == SDLK_F11 || (k == SDLK_F && (ev.key.mod & SDL_KMOD_GUI)) || (k == SDLK_RETURN && (ev.key.mod & SDL_KMOD_ALT)))
					SDL_SetWindowFullscreen(win, !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN));
			}
		}
		const double now = os::seconds();
		input.read(controls, std::min(0.1, now - last_t));
		last_t = now;
		if (autoplay)
		{
			// a coin, START now and then until a race runs, the throttle down from then on (the game's own course)
			const uint64_t f = frames;
			controls.coin = f % 600 >= 30 && f % 600 < 40;
			controls.start = f % 180 >= 100 && f % 180 < 110;
			controls.gas = f > 200 ? 1.0f : 0.0f;
		}
		if (quit_at >= 0 && int(frames) >= quit_at) quit = true;

		// Pacing: the machine's own clock (57.9 Hz on the V-Unit), held to the sound when there is sound - a frame more
		// when the queue runs low, one less when it grows - so that neither drifts from the other.
		int run = 0;
		if (headless) run = 1;
		else if (!paused)
		{
			while (emu_time <= now && run < 4) { emu_time += 1.0 / hz; run++; }
			if (emu_time < now - 0.25) emu_time = now;   // (far behind, after a stall: no burst to catch up)
			const double q = sound.queued();
			if (q >= 0.0)
			{
				if (q < 0.030 && run == 0) { run = 1; emu_time += 1.0 / hz; }
				else if (q > 0.150 && run > 0) { run--; emu_time -= 1.0 / hz; }
			}
		}
		for (int r = 0; r < run && !quit; r++)
		{
			board->frame(controls);
			frames++;
			if (board->stopped(why))
			{
				const std::string msg = "The recompiled program has no code for an address the game reached (" + why + "). Make the module again for this build.";
				std::fprintf(stderr, "%s\n", msg.c_str());
				if (win) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, board->title(), msg.c_str(), win);
				quit = true;
			}
		}
		if (headless)
		{
			if (int(frames) >= frames_then_quit) quit = true;
			continue;
		}
		int w, h, stride;
		const uint32_t *px = board->picture(w, h, stride);
		if (w != tex_w || h != tex_h)
		{
			if (tex) SDL_DestroyTexture(tex);
			tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
			SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
			tex_w = w; tex_h = h;
		}
		SDL_UpdateTexture(tex, nullptr, px, stride * int(sizeof(uint32_t)));
		int ow = 0, oh = 0;
		SDL_GetCurrentRenderOutputSize(ren, &ow, &oh);
		// the arcade monitor is 4:3, whatever the board's pixel count
		float dw = float(ow), dh = float(ow) * 3.0f / 4.0f;
		if (dh > float(oh)) { dh = float(oh); dw = dh * 4.0f / 3.0f; }
		const SDL_FRect dst{(float(ow) - dw) * 0.5f, (float(oh) - dh) * 0.5f, dw, dh};
		SDL_RenderClear(ren);
		SDL_RenderTexture(ren, tex, nullptr, &dst);
		if (!window_shot.empty() && window_shot_at >= 0 && int(frames) >= window_shot_at)
		{
			// the window's picture as it is presented
			if (SDL_Surface *s = SDL_RenderReadPixels(ren, nullptr))
			{
				if (SDL_Surface *c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888))
				{
					std::vector<uint8_t> rgba(size_t(c->w) * c->h * 4);
					for (int y = 0; y < c->h; y++) std::memcpy(&rgba[size_t(y) * c->w * 4], static_cast<uint8_t *>(c->pixels) + size_t(y) * c->pitch, size_t(c->w) * 4);
					png_write_rgba(window_shot, c->w, c->h, rgba.data());
					std::fprintf(stderr, "window picture %dx%d at frame %llu: %s\n", c->w, c->h, (unsigned long long)frames, window_shot.c_str());
					SDL_DestroySurface(c);
				}
				SDL_DestroySurface(s);
			}
			window_shot_at = -1;
		}
		SDL_RenderPresent(ren);
		presents++;
	}
	board->on_audio = nullptr;
	if (!shot.empty())
	{
		int w, h, stride;
		const uint32_t *px = board->picture(w, h, stride);
		std::vector<uint8_t> rgba(size_t(w) * h * 4);
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
		{
			const uint32_t c = px[size_t(y) * stride + x];
			uint8_t *d = &rgba[(size_t(y) * w + x) * 4];
			d[0] = uint8_t(c >> 16); d[1] = uint8_t(c >> 8); d[2] = uint8_t(c); d[3] = 255;
		}
		png_write_rgba(shot, w, h, rgba.data());
	}
	board->save();
	const double secs = os::seconds() - t_start;
	std::fprintf(stderr, "%llu frames in %.1f s (%.2f a second, the machine's %.2f Hz), %llu pictures shown; sound %s (%d Hz, %d channels, %.0f ms queued at the end); saved to %s\n",
	             (unsigned long long)frames, secs, double(frames) / std::max(secs, 0.001), hz, (unsigned long long)presents,
	             sound.stream ? SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(sound.stream)) : "none", sound.rate, sound.channels,
	             std::max(0.0, sound.queued()) * 1000.0, save_dir.c_str());
	sound.close();
	if (input.pad) SDL_CloseGamepad(input.pad);
	if (tex) SDL_DestroyTexture(tex);
	if (ren) SDL_DestroyRenderer(ren);
	if (win) SDL_DestroyWindow(win);
	SDL_Quit();
	return why.empty() ? 0 : 3;
}
