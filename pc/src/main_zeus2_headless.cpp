// Cruis'n Exotica without a window: boots the Zeus 2 board and saves pictures, for comparing with MAME.
//   exotica_headless <crusnexo.zip> [--version exotica-2.4] [--frames N] [--every N] [--out DIR] [--nvram DIR]
//                    [--save-nvram DIR] [--fixed-clock] [--trace-pc] [--dump-ram FROM EVERY DIR] [--inputs FILE] [--dips HEX]
// --dips: the DIP switch block DS1 as MAME's DIPS port (default 0xffff, every switch off; the launcher's [dip] switches_exotica)
// --inputs: what the player does, applied after the frame named (MAME's Lua does the same from its frame callback):
//   <frame> <PORT> <mask hex> <0|1>   a switch of SYSTEM, IN1 or KEYPAD (as MAME names the ports), 1 = pressed
//   <frame> ANALOG<n> <value>         a pedal or the wheel (1 brake, 2 gas, 3 wheel), the value the board reads
// --rom ZIP and --ver V are the same as the first argument and --version (the module maker, tools/recomp, calls it so).
// Environment, as cruisn_headless: SCALE=<1..8> internal resolution, WIDE=<columns> widescreen (86 is 16:9, 192 is 21:9); JIT=1 the main CPU translated, DCSJIT=0 the sound CPU interpreted; RECOMP_OUT=<path>
// the recompiler (RECOMP_NAME, RECOMP_PARTS, RECOMP_DCS_PARTS); RECOMP_DLL=<module> runs the recompiled program, STATIC=1
// static, STATIC=2 strict as well (a block the module lacks stops the run: STOPPED in the report).
// ADJ=1C=1,...: adjustments. LINK=host:<port> | join:<address>:<port>: linked cabinets (the cabinet from --dips); PACE=1 real time; FWLOG=1 the packets.
// FRAMELOG=<file>: a line per frame - the frame, the race flag (RAM 78h), a number made of the picture shown, the page the
//   monitor reads (Zeus register 38h), the player's car (x, z, mph) and the emulated time: the game's own pictures counted.
// NOLOD=1: full detail at any distance (the launcher's no_lod, MidZeus2::apply_no_lod).
// EXPORT=<folder>: every texture drawn into it (zeus2_texrepl.h), as the game program's texture export does.
// AUTOPILOT=<from frame>[,<wheel sense -1>]: the car follows the opponents, menus are passed with START (exotica_pilot.h).
//   MENUWHEEL=<0..255>: the wheel outside a race (128): at the track selection it picks the track (docs/TEXTURES.md).
// POKE=<hex addr>=<hex value>[@<first frame>[-<last frame>]][<<hex limit>][?<hex addr>=<hex value>],...: RAM words written
//   before every frame of that span; with <limit only while the word is below it, with ?addr=value only while that word holds it.
// RASTER_OFF=<frame>: the board's rasteriser off from that frame (below).
// PROFILE=<from>,<to>[,<file>]: the host's time between those frames sampled with the callers (src/profiler.h), into the
//   file (profile.txt), as the game programs' --profile.
#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <thread>

#include "audio/dcs2.h"
#include "machine/midzeus2.h"
#include "video/zeus2.h"
#include "video/zeus2_gpu.h"
#include "machine/exotica_pilot.h"
#include "machine/recomp_module.h"
#include "machine/zeus2_telemetry.h"
#include "input/ffb_modern.h"
#include "input/wheel_shake.h"
#include "video/png_io.h"
#ifdef _WIN32
#include "profiler.h"
#endif
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#endif

#ifdef __ANDROID__
#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include "video/zeus2_gles.h"
// GLES=1 (Android, with THREADS): the pictures drawn by the GPU (video/zeus2_gles.h), without a window; --every saves its
// pictures. GLESTIME=1: every picture waited for, and its time printed at the end.
struct GlesRun
{
	Zeus2Gles gl;
	EGLDisplay dpy = EGL_NO_DISPLAY;
	std::string save;          // (set while the drawing's thread rests)
	double gpu_ms = 0; int timed = 0;
	const bool timing = std::getenv("GLESTIME") != nullptr;
	void picture(MidZeus2 &m)
	{
		if (dpy == EGL_NO_DISPLAY)
		{
			dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
			eglInitialize(dpy, nullptr, nullptr);
			const EGLint ca[] = {EGL_RENDERABLE_TYPE, 0x40, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
			EGLConfig cfg = nullptr; EGLint n = 0;
			eglChooseConfig(dpy, ca, &cfg, 1, &n);
			const EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, pa[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
			EGLSurface s = eglCreatePbufferSurface(dpy, cfg, pa);
			if (!eglMakeCurrent(dpy, s, s, eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa))) std::fprintf(stderr, "no OpenGL ES context (%x)\n", eglGetError());
		}
		const auto t0 = std::chrono::steady_clock::now();
		gl.frame_end(m.zeus(), m.frame_rgb(), MidZeus2::FRAME_STRIDE, m.screen_w(), m.screen_h());
		if (timing) { glFinish(); gpu_ms += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * 1e3; timed++; } else glFlush();
	}
};
#endif

static bool save_png(const MidZeus2 &m, const std::string &path)
{
	// (the picture to show: MAME's, or with SCALE / WIDE the display buffer's)
	const int w = m.display_w(), h = m.display_h();
	std::vector<uint8_t> rgba(size_t(w) * h * 4);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
		{
			const uint32_t p = m.display_rgb()[size_t(y) * m.display_stride() + x];
			uint8_t *d = &rgba[(size_t(y) * w + x) * 4];
			d[0] = uint8_t(p >> 16); d[1] = uint8_t(p >> 8); d[2] = uint8_t(p); d[3] = 255;
		}
	return png_write_rgba(path, w, h, rgba.data());
}

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		std::fprintf(stderr, "usage: exotica_headless <crusnexo.zip> [--version V] [--frames N] [--every N] [--out DIR] [--nvram DIR] [--save-nvram DIR] [--fixed-clock]\n");
		return 2;
	}
	std::string zip, version = "exotica-2.4", out = ".", nvram, save_nvram;
	int frames = 600, every = 60;
	bool fixed = false, trace = false;
	int dump_from = -1, dump_every = 1;
	std::string dump_dir, inputs_file;
	int dips = -1;
	for (int i = 1; i < argc; i++)
	{
		const std::string a = argv[i];
		auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
		if (i == 1 && a.rfind("--", 0) != 0) zip = a;
		else if (a == "--rom") zip = next();
		else if (a == "--version" || a == "--ver") version = next();
		else if (a == "--frames") frames = std::atoi(next().c_str());
		else if (a == "--every") every = std::atoi(next().c_str());
		else if (a == "--out") out = next();
		else if (a == "--nvram") nvram = next();
		else if (a == "--save-nvram") save_nvram = next();
		else if (a == "--fixed-clock") fixed = true;
		else if (a == "--trace-pc") trace = true;
		else if (a == "--inputs") inputs_file = next();
		else if (a == "--dips") dips = int(std::strtoul(next().c_str(), nullptr, 16) & 0xffff);
		else if (a == "--dump-ram") { dump_from = std::atoi(next().c_str()); dump_every = std::max(1, std::atoi(next().c_str())); dump_dir = next(); }
		else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
	}

	struct InputEvent { std::string port; uint32_t mask; int value; };
	std::multimap<int, InputEvent> events;
	if (!inputs_file.empty())
	{
		std::ifstream in(inputs_file);
		if (!in) { std::fprintf(stderr, "cannot read %s\n", inputs_file.c_str()); return 1; }
		std::string line;
		while (std::getline(in, line))
		{
			std::istringstream ls(line);
			int frame; std::string port;
			if (!(ls >> frame >> port) || port[0] == '#') continue;
			InputEvent e{port, 0, 0};
			if (port.rfind("ANALOG", 0) == 0) ls >> e.value;
			else ls >> std::hex >> e.mask >> std::dec >> e.value;
			events.emplace(frame, e);
		}
	}

	if (const char *dll = std::getenv("RECOMP_DLL"))
	{
		std::string why;
		if (!recomp_load_module(dll, why)) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
	}

	MidZeus2 m;
	if (dips >= 0) m.inputs.dips = uint16_t(dips);
	m.fixed_clock = fixed;
	if (std::getenv("NOBLINKFIX")) m.fix_menu_blink = false;
	if (std::getenv("SKIPTESTS")) m.skip_chip_tests = true;   // the power-up without its chip tests (Android)
	if (std::getenv("NOLOD")) m.no_lod = true;
	if (const char *dd = std::getenv("DD")) m.draw_distance = std::atoi(dd);   // DD=<percent>: the draw distance (MidZeus2::draw_distance)
	if (std::getenv("DFADE")) m.distance_fade = true;
	if (const char *sh = std::getenv("SHADOWS")) m.zeus().m_shadow_mode = std::atoi(sh);   // SHADOWS=0|1|2: original, modern, off   // DFADE=1: the fade at the draw distance (MidZeus2::distance_fade)
	// LINK=host:<port> or LINK=join:<address>:<port>: linked cabinets (MidZeus2::link, the room's transport); the cabinet
	// is the DIP switches' (--dips: Link on is bit 2000h clear, Linking I.D. bits 14-15: C000h master ... 0000h slave #4)
	if (const char *lk = std::getenv("LINK"))
	{
		const std::string l = lk;
		std::string err;
		const bool host = l.rfind("host:", 0) == 0;
		std::string addr = "127.0.0.1";
		int port = 7770;
		if (host) port = std::atoi(l.c_str() + 5);
		else if (l.rfind("join:", 0) == 0) { const size_t c = l.find(':', 5); addr = l.substr(5, c - 5); port = std::atoi(l.c_str() + c + 1); }
		m.link.room_cabinets = 4;
		if (!m.link.start(host, addr, port, err)) { std::fprintf(stderr, "link: %s\n", err.c_str()); return 1; }
	}   // full detail at any distance (MidZeus2::apply_no_lod)
	if (std::getenv("NOLIGHT")) m.zeus().m_vertex_light = false;
	if (std::getenv("WIDE") && !std::getenv("NOWCULL")) m.set_wide_cull(std::atoi(std::getenv("WIDE")));   // (NOWCULL=1: the game's own screen test)   // the quads unlit, as MAME draws them   // the game's program as it is (MidZeus2::fix_menu_blink), as MAME runs it
	std::string err;
	// THREADS=1 (or <zeus core>,<sound core>): the sound board and the Zeus on threads (MidZeus2::threads), as on the cabinet
	if (const char *t = std::getenv("THREADS")) { m.threads = std::atoi(t) != 0; std::sscanf(t, "%d,%d", &m.zeus_core, &m.dcs_core); if (!std::strchr(t, ',')) m.zeus_core = -1; }
	if (!m.load_roms(zip, version, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
	// (the cruisn_headless switches: JIT=1 the main CPU translated, DCSJIT=0 the sound CPU interpreted)
	if (std::getenv("NATIVECHECK")) m.cpu_debug().native_check = true;   // every run of the hand-written loop (c3x_native.ipp) compared with the program's code
	if (const char *n = std::getenv("NATIVE"); n && n[0] == '0') m.cpu_debug().native_enabled = false;

	if (const char *e = std::getenv("JIT")) m.cpu_debug().jit_enabled = std::atoi(e) != 0;
	if (const char *e = std::getenv("HUD")) m.set_hud_spread(float(std::atof(e)));   // (HUD spread with WIDE: 1 = screen edges)
	// (the display buffer: SCALE=<1..8> internal resolution, WIDE=<columns> that many more on each side)
	m.set_display(std::getenv("SCALE") ? std::atoi(std::getenv("SCALE")) : 1, std::getenv("WIDE") ? std::atoi(std::getenv("WIDE")) : 0);
	if (const char *e = std::getenv("DCSJIT")) m.dcs()->cpu_debug().jit_enabled = std::atoi(e) != 0;
	// the recompiler (tools/recomp, as cruisn_headless): RECOMP_OUT=<path> writes both programs as C++ after the run,
	// RECOMP_NAME the set's name, RECOMP_PARTS / RECOMP_DCS_PARTS the files for each
	const char *recomp_out = std::getenv("RECOMP_OUT");
	if (recomp_out)
	{
		auto &c = m.cpu_debug();
		c.jit_enabled = true; c.recomp_collect = true; c.recomp_enabled = false;
		auto &d = m.dcs()->cpu_debug();
		d.jit_enabled = true; d.recomp_collect = true; d.recomp_enabled = false;
	}
	if (std::getenv("RECOMP_DLL"))
	{
		m.cpu_debug().jit_enabled = m.cpu_debug().recomp_enabled = true;
		m.dcs()->cpu_debug().jit_enabled = m.dcs()->cpu_debug().recomp_enabled = true;
	}
	if (const char *e = std::getenv("STATIC"))
	{
		const int st = std::atoi(e);
		m.cpu_debug().jit_static = m.dcs()->cpu_debug().jit_static = st >= 1;
		m.cpu_debug().jit_strict = m.dcs()->cpu_debug().jit_strict = st >= 2;
	}
	if (!nvram.empty() && !m.load_nvram(nvram)) std::fprintf(stderr, "no NVRAM in %s: starting fresh\n", nvram.c_str());
	// ADJ=<number>=<value>,...: the game's adjustments (hex numbers, as the launcher's: 1C=1 free play), as the game program sets them
	if (const char *adj = std::getenv("ADJ"))
		for (const char *p = adj; *p; )
		{
			char *e = nullptr;
			const long n = std::strtol(p, &e, 16);
			if (!e || *e != '=') break;
			const long v = std::strtol(e + 1, &e, 0);
			m.set_adjustment(int(n), uint32_t(v));
			p = *e == ',' ? e + 1 : e;
			if (!*e) break;
		}
	m.reset();
	Zeus2Gpu zgpu;
	if (const char *ex = std::getenv("EXPORT"))
	{
		Zeus2TexRepl::Config tc;
		tc.dump = true;
		tc.dump_dir = ex;
		zgpu.texrepl.configure(tc);
		zgpu.texrepl.load(nullptr);
		zgpu.attach(nullptr);
		m.set_gpu(&zgpu);
	}
	// RASTER_OFF=<frame>: from that frame the board's rasteriser draws nothing (zeus2_device::m_draw_pixels; the polygons to
	// the GPU sink without a backend), as in the game program with the GPU renderer - for comparing the machine's state
	// with a run that draws. The pictures saved are then the clears and the host's writes only.
	const int raster_off = std::getenv("RASTER_OFF") ? std::atoi(std::getenv("RASTER_OFF")) : 0;
	if (raster_off > 0 && !std::getenv("EXPORT")) { zgpu.attach(nullptr); m.set_gpu(&zgpu); }
	// AUDIOLOG=<file>: the sound, 16-bit stereo as the board gives it (two runs compared: with and without THREADS)
	static FILE *audio_log = std::getenv("AUDIOLOG") ? std::fopen(std::getenv("AUDIOLOG"), "wb") : nullptr;
	if (audio_log) m.on_audio = [](const int16_t *b, int n, double) { std::fwrite(b, 4, size_t(n), audio_log); };
#ifdef __ANDROID__
	static GlesRun gles;
	static int gles_save = 0;
	if (std::getenv("GLES") && m.threads)
	{
		gles.gl.set_scale(std::max(1, std::atoi(std::getenv("GLES"))));
		if (std::getenv("GLESBEHIND")) gles.gl.set_behind(std::atoi(std::getenv("GLESBEHIND")));
		m.set_gpu(&gles.gl);
		m.on_picture = [&m]() {
			gles.picture(m);
			static int n = 0;
			n++;
			if (gles_save > 0 && n % gles_save == 0)
			{
				std::vector<uint32_t> px; int w = 0, h = 0;
				if (!gles.gl.read(px, w, h)) return;
				std::vector<uint8_t> rgba(px.size() * 4);
				for (size_t i = 0; i < px.size(); i++) { rgba[i * 4] = uint8_t(px[i] >> 16); rgba[i * 4 + 1] = uint8_t(px[i] >> 8); rgba[i * 4 + 2] = uint8_t(px[i]); rgba[i * 4 + 3] = 255; }
				char name[64]; std::snprintf(name, sizeof(name), "/gles_%05d.png", n);
				png_write_rgba(gles.save + name, w, h, rgba.data());
			}
		};
		gles.save = out;
		gles_save = std::getenv("GLESSAVE") ? std::atoi(std::getenv("GLESSAVE")) : 0;
	}
#endif
	struct Poke { uint32_t addr, value; int from, to; uint32_t below = 0, if_addr = 0, if_value = 0; bool has_if = false; };
	std::vector<Poke> pokes;
	if (const char *pk = std::getenv("POKE"))
	{
		std::stringstream ss(pk);
		std::string item;
		while (std::getline(ss, item, ','))
		{
			Poke p{0, 0, 0, 1 << 30};
			// a condition ?<hex addr>=<hex value> (only while that word holds the value) and a limit <<hex>
			// (only while the word itself is below it) may follow: "1038=3c<a?78=1" keeps a race's time up
			const size_t q = item.find('?');
			if (q != std::string::npos)
			{
				unsigned ca = 0, cv = 0;
				if (std::sscanf(item.c_str() + q + 1, "%x=%x", &ca, &cv) == 2) { p.if_addr = ca; p.if_value = cv; p.has_if = true; }
				item.erase(q);
			}
			unsigned a = 0, v = 0;
			int f0 = 0, f1 = 1 << 30;
			const int got = std::sscanf(item.c_str(), "%x=%x@%d-%d", &a, &v, &f0, &f1);
			if (got < 2) continue;
			const size_t lt = item.find('<');
			if (lt != std::string::npos) p.below = uint32_t(std::strtoul(item.c_str() + lt + 1, nullptr, 16));
			p.addr = a; p.value = v; p.from = got >= 3 ? f0 : 0; p.to = got >= 4 ? f1 : 1 << 30;
			pokes.push_back(p);
		}
	}

	const auto t0 = std::chrono::steady_clock::now();
	const bool pace = std::getenv("PACE") != nullptr;   // PACE=1: in real time (57.13 pictures a second), as a game program
#ifdef _WIN32
	if (pace) timeBeginPeriod(1);   // (as the game program: sleeps of a millisecond, not of the default 15.6)
#endif
	for (int f = 1; f <= frames; f++)
	{
		for (const Poke &p : pokes)
			if (f >= p.from && f <= p.to && (!p.has_if || m.peek(p.if_addr) == p.if_value) && (!p.below || m.peek(p.addr) < p.below))
				m.poke(p.addr, p.value);
		static ExoticaPilot pilot;
		static const int pilot_from = std::getenv("AUTOPILOT") ? std::atoi(std::getenv("AUTOPILOT")) : -1;
		static const int pilot_sign = std::getenv("AUTOPILOT") && std::strchr(std::getenv("AUTOPILOT"), ',') ? std::atoi(std::strchr(std::getenv("AUTOPILOT"), ',') + 1) : 1;
		pilot.shift = events.empty();
		static const int menu_wheel = std::getenv("MENUWHEEL") ? std::atoi(std::getenv("MENUWHEEL")) : 128;
		pilot.menu_wheel = uint8_t(std::clamp(menu_wheel, 0, 255));
		if (pilot_from >= 0 && f >= pilot_from) pilot.step(m, pilot_sign);
		if (const char *pu = std::getenv("PUMP"))
		{   // PUMP=<from>,<to>[,<half>]: the gas on and off every <half> frames (30) - the engine revved on the start line
			int a = 0, b = 0, h = 30;
			if (std::sscanf(pu, "%d,%d,%d", &a, &b, &h) >= 2 && f >= a && f < b) m.inputs.gas = ((f - a) / std::max(h, 1)) % 2 ? 0 : 255;
		}
#ifdef _WIN32
		{
			static SampleProfiler sampler;
			static int pf = 0, pt = 0; static char pfile[260] = "profile.txt";
			static const bool pset = std::getenv("PROFILE") && std::sscanf(std::getenv("PROFILE"), "%d,%d,%259s", &pf, &pt, pfile) >= 2;
			if (pset && f == pf) { sampler.stacks = true; sampler.start(); }
			if (pset && f == pt)
				if (FILE *pfp = std::fopen(pfile, "w")) { sampler.stop_and_report(120, pfp); std::fclose(pfp); }
		}
#endif
		if (raster_off > 0 && f == raster_off) m.frame_sync();
		if (raster_off > 0 && f >= raster_off) m.zeus().m_draw_pixels = false;
		const auto tl0 = std::chrono::steady_clock::now();
		const double tlz = m.zeus().split_waited(), tld = m.dcs_waited();
		const uint64_t tls = m.wait_cycles_skipped + m.sort_cycles_skipped;
		m.run_frame();
		// TIMELOG=<file>: a line a frame - race, ms, of them waiting for the Zeus and for the sound, thousands of cycles run
		static FILE *time_log = std::getenv("TIMELOG") ? std::fopen(std::getenv("TIMELOG"), "w") : nullptr;
		static uint64_t idle_was = 0;
		if (time_log)
			std::fprintf(time_log, "%d %u %.2f %.2f %.2f %.0f %llu\n", f, unsigned(m.peek(0x78)), std::chrono::duration<double>(std::chrono::steady_clock::now() - tl0).count() * 1e3,
			             (m.zeus().split_waited() - tlz) * 1e3, (m.dcs_waited() - tld) * 1e3, (30e6 / 57.13 - double(m.wait_cycles_skipped + m.sort_cycles_skipped - tls)) / 1e3,
			             (unsigned long long)(m.dcs()->cpu_debug().wait_skipped - idle_was)), idle_was = m.dcs()->cpu_debug().wait_skipped;
		if (pace) { const double due = double(f) / 57.13; while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < due) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
		zgpu.texrepl.frame_end();
		if (m.cpu_debug().recomp_stopped || m.dcs()->cpu_debug().recomp_stopped)
		{
			std::printf("STOPPED at frame %d: %s CPU at %06X has no block in the module\n", f, m.cpu_debug().recomp_stopped ? "main" : "sound",
			            m.cpu_debug().recomp_stopped ? m.cpu_debug().recomp_stop_pc : m.dcs()->cpu_debug().recomp_stop_pc);
			frames = f;
			break;
		}
		for (auto [it, end] = events.equal_range(f); it != end; ++it)
		{
			const InputEvent &e = it->second;
			auto sw = [&](uint16_t &port) { port = e.value ? uint16_t(port & ~e.mask) : uint16_t(port | e.mask); };
			if (e.port == "SYSTEM") sw(m.inputs.system);
			else if (e.port == "KEYPAD") sw(m.inputs.keypad);
			else if (e.port == "IN1" && (e.mask & 0x0f00))
			{
				// the shifter: one gear at a time
				int gear = 0;
				for (int g = 1; g <= 4; g++) if (e.mask == (0x80u << g)) gear = g;
				if (e.value) m.inputs.gear = gear; else if (m.inputs.gear == gear) m.inputs.gear = 0;
			}
			else if (e.port == "IN1") sw(m.inputs.in1);
			else if (e.port == "ANALOG1") m.inputs.brake = uint8_t(e.value);
			else if (e.port == "ANALOG2") m.inputs.gas = uint8_t(e.value);
			else if (e.port == "ANALOG3") m.inputs.wheel = uint8_t(e.value);
		}
		if (dump_from >= 0 && f >= dump_from && (f - dump_from) % dump_every == 0)
		{
			// the RAM at 0x000000 (0x40000 words), as MAME's Lua reads it, for finding where the two part
			char name[64];
			std::snprintf(name, sizeof(name), "/ram_%05d.bin", f);
			if (FILE *fp = std::fopen((dump_dir + name).c_str(), "wb"))
			{
				std::vector<uint32_t> ram(0x40000);
				for (uint32_t a = 0; a < 0x40000; a++) ram[a] = m.peek(a);
				std::fwrite(ram.data(), 4, ram.size(), fp);
				std::fclose(fp);
			}
		}
		if (trace && f % 10 == 0)
			std::printf("frame %d pc %06x t %.3f s\n", f, m.cpu_debug().pc(), m.emu_seconds());
		if (const char *ll = std::getenv("LINKLOG"))
		{
			// LINKLOG=<every>: for comparing linked cabinets - the host clock (ms), the frame, the race flag (RAM 78h), the
			// place shown (1077h), x, z of the ten cars' records (10C05 + E3h each, this cabinet's player the last) and the
			// place among the linked players (5B6h)
			static const int every = std::max(1, std::atoi(ll));
			if (f % every == 0)
			{
				const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
				std::fprintf(stderr, "LL %lld %d %u %u", ms, f, m.peek(0x78), m.peek(0x1077));
				for (int r = 0; r < 10; r++) std::fprintf(stderr, " %.0f %.0f", ExoticaPilot::word(m, 0x10C05 + r * 0xE3), ExoticaPilot::word(m, 0x10C05 + r * 0xE3 + 2));
				std::fprintf(stderr, " %u\n", m.peek(0x5B6));
			}
		}
		if (std::getenv("SHAKELOG"))
		{   // SHAKELOG=1: per vblank of a race what the cabinet's wheel motor is made of (input/wheel_shake.h) and asked for, weak / normal / strong
			static WheelShake ws[3]; static ShakeStrength st[3]; static const bool named = ShakeStrength::named("weak", st[0]) && ShakeStrength::named("normal", st[1]) && ShakeStrength::named("strong", st[2]); (void)named;
			static ZeusTelemetry zt; Telemetry t; const bool ok = zt.read(m, t); const int motor = int8_t(m.outputs.wheel_motor); float v[3];
			for (int i = 0; i < 3; i++) v[i] = ws[i].tick(st[i], ok, t, motor);
			if (ok) std::fprintf(stderr, "SH %d motor=%d spd=%.0f skid=%.2f on=%X air=%d%d surf=%.2f spin=%d wreck=%d light=%u obj=%u wall=%u animal=%u hard=%u car=%u acc=%.1f/%.1f contact=%d | %.2f %.2f %.2f\n", f, motor, t.speed, t.skid, t.onroad, t.air_front, t.air_rear, t.surf_amp, t.spin, t.wreck,
			                t.hits_light, t.hits_object, t.hits_wall, t.hits_animal, t.hits_hard, t.car_hits, t.lat_acc, t.long_acc, t.contact, v[0], v[1], v[2]);
		}
		if (const char *tl = std::getenv("TLOG"))
		{
			// TLOG=<every>[,<from>]: the car's state the force feedback reads (src/machine/zeus2_telemetry.cpp) and the Modern
			// force it makes of it, as cruisn_headless' TLOG for the V-Unit games
			static ZeusTelemetry zt; static FfbModern fx; static float osum = 0, omin = 1, omax = -1; static int on = 0;
			static const int tl_every = std::atoi(tl), tl_from = std::strchr(tl, ',') ? std::atoi(std::strchr(tl, ',') + 1) : 0;
			Telemetry t; const bool ok = zt.read(m, t);
			fx.frame(ok ? t : Telemetry{}, float(int8_t(m.outputs.wheel_motor)) / 126.0f, (float(m.inputs.wheel) - 128.0f) / 112.0f, float(m.inputs.gas) / 255.0f);
			for (int k = 0; k < 4; k++) { const float o = fx.step(1.0 / 228.5); osum += o; omin = std::min(omin, o); omax = std::max(omax, o); on++; }
			if (ok && tl_every > 0 && f >= tl_from && f % tl_every == 0)
			{
				std::fprintf(stderr, "T f%d whl=%d spd=%.1f turn=%+.4f yrot=%+.4f vrot=%+.4f drot=%+.4f slip=%+.4f skid=%.0f rpm=%.1f gear=%d on=%X d2c=%+.0f air=%d%d spin=%d dy=%.1f/%.1f yv=%.1f/%.1f rot=%d rev=%.3f/%.3f hits car=%u (side %+.0f) hard=%u wall=%u out=%+.3f (%+.2f..%+.2f) vib=%.2f\n",
				             f, m.inputs.wheel, t.speed, t.turn, t.y_rot, t.v_rot, t.d_rot, fx.slip(), t.skid, t.rpm, t.gear, t.onroad, t.dist_to_center, t.air_front, t.air_rear,
				             t.spin, t.susp_dy[1], t.susp_dy[2], t.susp_yv[1], t.susp_yv[2], int(fx.rotating()), fx.rev_kick(), fx.rev_shake(), t.car_hits, t.car_hit_side, t.hits_hard, t.hits_wall, osum / float(std::max(1, on)), omin, omax, fx.vibration());
				osum = 0; on = 0; omin = 1; omax = -1;
			}
		}
		if (const char *fl = std::getenv("FRAMELOG"))
		{
			static FILE *fp = std::fopen(fl, "w");
			if (fp)
			{
				m.frame_sync();
				uint64_t h = 1469598103934665603ull;
				const int w = m.display_w(), hh = m.display_h();
				for (int y = 0; y < hh; y++)
					for (int x = 0; x < w; x++) h = (h ^ (m.display_rgb()[size_t(y) * m.display_stride() + x] & 0xffffff)) * 1099511628211ull;
				const uint32_t rec = ExoticaPilot::kRec + ExoticaPilot::kPlayer * ExoticaPilot::kRecWords;
				std::fprintf(fp, "%d %u %016llX %08X %.3f %.3f %.3f %.6f\n", f, m.peek(ExoticaPilot::kRace), (unsigned long long)h, m.zeus().m_zeusbase[0x38],
				             ExoticaPilot::word(m, rec), ExoticaPilot::word(m, rec + 2), ExoticaPilot::word(m, rec + 0x53), m.emu_seconds());
				if (f == frames) std::fclose(fp);
			}
		}
		static const int every_from = std::getenv("EVERYFROM") ? std::atoi(std::getenv("EVERYFROM")) : 0;   // (EVERYFROM=<frame>: --every's pictures from then on)
		if (every > 0 && f % every == 0 && f >= every_from)
		{
			char name[64];
			std::snprintf(name, sizeof(name), "/frame_%05d.png", f);
			m.frame_sync();
			save_png(m, out + name);
			std::printf("frame %d (%dx%d, %.2f Hz, %.2f s emulated)\n", f, m.screen_w(), m.screen_h(), m.refresh_hz(), m.emu_seconds());
			std::fflush(stdout);
		}
	}
	m.frame_sync();
	const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	if (std::getenv("EXPORT")) { zgpu.texrepl.frame_end(true); std::printf("export: %d pictures written\n", zgpu.texrepl.written()); }
	std::printf("%d frames, %.2f s emulated in %.2f s (%.2fx)\n", frames, m.emu_seconds(), secs, m.emu_seconds() / secs);
	if (const auto &c = m.cpu_debug(); c.native_runs[14] || c.native_runs[15])
		std::printf("hand-written loop: %llu runs, %llu different from the program's code%s\n", (unsigned long long)c.native_runs[14], (unsigned long long)c.native_mismatch, c.native_check ? " (every one checked)" : " (not checked: NATIVECHECK=1)");
	if (m.threads) std::printf("waits skipped: %llu, %.1f Mcycles and %.1f of the sort, of %.1f; the Zeus %s\n", (unsigned long long)m.waits_skipped, double(m.wait_cycles_skipped) / 1e6, double(m.sort_cycles_skipped) / 1e6, m.emu_seconds() * 30, m.zeus().split_in_step() ? "in step" : "OUT OF STEP");
#ifdef __ANDROID__
	if (std::getenv("GLES"))
	{
		const auto &g = gles.gl.stats; const double n = double(std::max<uint64_t>(g.pictures, 1));
		std::printf("GLES: %llu pictures; each %.0f polygons, %.0f corners, %.1f draws, %.1f palettes, %.1f rows of waveram; %.2f ms with the GPU waited for\n", (unsigned long long)g.pictures,
		            g.polygons / n, g.verts / n, g.draws / n, g.palettes / n, g.wave_rows / n, gles.timed ? gles.gpu_ms / gles.timed : 0.0);
	}
#endif
	if (std::getenv("DD"))
		std::printf("draw distance %d %%: sections ahead %d (the game's %d), pool free %d (fewest in a race %d), pool larger by %d, loading held %llu pictures (at the list's end %llu); objects past the 1/z table %llu, past the original far limit %llu, deepest %d; faded in %llu; track effects not made %llu; ring sent early %llu\n",
		            m.draw_distance, m.dd_state.ahead, m.dd_state.game_ahead, m.dd_state.free, m.dd_state.free_min, m.dd_state.pool_extra, (unsigned long long)m.dd_state.held, (unsigned long long)m.dd_state.at_end, (unsigned long long)m.dd_state.past_table, (unsigned long long)m.dd_state.past_far, m.dd_state.depth_max, (unsigned long long)m.dd_state.faded, (unsigned long long)m.dd_state.fx_skipped, (unsigned long long)m.dd_state.ring_sent);
	if (m.cpu_debug().jit_enabled)
		std::printf("main CPU translated: %llu blocks made, %llu blocks run (%llu instructions), %llu one-step blocks\n",
		            (unsigned long long)m.cpu_debug().jit_compiled, (unsigned long long)m.cpu_debug().jit_blocks_run,
		            (unsigned long long)m.cpu_debug().jit_insts_run, (unsigned long long)m.cpu_debug().jit_single_run);
	if (std::getenv("RECOMP_DLL"))
	{
		const auto &c = m.cpu_debug();
		const auto &d = m.dcs()->cpu_debug();
		std::printf("module: main CPU %llu blocks taken, %llu runs of their instructions, %llu blocks translated while running; checked against "
		            "the program in memory: %u words of code, %u without a block\n", (unsigned long long)(c.recomp_used + c.recomp_used_total),
		            (unsigned long long)c.recomp_parts, (unsigned long long)c.recomp_late, c.recomp_checked, c.recomp_unbacked);
		if (c.recomp_unbacked)   // (where: as cruisn_headless lists them)
		{
			std::printf("  words without a block:");
			for (uint32_t i = 0; i < c.recomp_unbacked && i < 8; i++) std::printf(" %06X", c.recomp_unbacked_pc[i]);
			std::printf("\n");
		}
		if (c.recomp_unbacked_patched) std::printf("  of the words the settings changed, %u without a block\n", c.recomp_unbacked_patched);
		std::printf("module: sound CPU %llu blocks taken, %llu runs, %llu blocks translated, %llu instructions interpreted\n",
		            (unsigned long long)d.recomp_used, (unsigned long long)d.recomp_parts, (unsigned long long)d.jit_translated,
		            (unsigned long long)d.jit_interpreted);
	}
	if (recomp_out)
	{
		const char *name = std::getenv("RECOMP_NAME") ? std::getenv("RECOMP_NAME") : version.c_str();
		m.cpu_debug().recomp_follow();
		// (the blocks of the program as the other settings patch it, as cruisn_headless does: MidZeus2::patch_images)
		static std::vector<std::vector<uint32_t>> images;
		images = m.patch_images();
		m.cpu_debug().recomp_variable = m.patch_sites();
		m.cpu_debug().recomp_images = &images;
		m.dcs()->cpu_debug().recomp_follow();
		if (!m.cpu_debug().recomp_write(recomp_out, name, std::getenv("RECOMP_PARTS") ? std::atoi(std::getenv("RECOMP_PARTS")) : 8))
		{ std::fprintf(stderr, "recompiler: nothing written to %s\n", recomp_out); return 3; }
		if (!m.dcs()->cpu_debug().recomp_write((std::string(recomp_out) + "_dcs").c_str(), name, std::getenv("RECOMP_DCS_PARTS") ? std::atoi(std::getenv("RECOMP_DCS_PARTS")) : 2))
		{ std::fprintf(stderr, "recompiler: no sound program written to %s_dcs\n", recomp_out); return 3; }
	}
	if (std::getenv("LINK")) std::printf("link: cabinet %d, %d on the bus, packets out %llu in %llu, bus resets %llu, peers %d; slaves' blocks given %llu, state only %llu, joined %llu, lost %llu; places sent %llu, taken %llu\n", m.link_cabinet(), m.link_nodes(), (unsigned long long)m.fw_packets_out, (unsigned long long)m.fw_packets_in, (unsigned long long)m.fw_bus_resets, m.link.peers(), (unsigned long long)m.fw_blocks_given, (unsigned long long)m.fw_blocks_state, (unsigned long long)m.fw_blocks_joined, (unsigned long long)m.fw_blocks_dropped, (unsigned long long)m.link_places_sent, (unsigned long long)m.link_places_used);
	if (!save_nvram.empty()) m.save_nvram(save_nvram);
	return 0;
}
