// California Speed for Android, made for the Arcade1Up cabinet (four Cortex-A53s, 32-bit Android 10, 1280x960 at 63.65 Hz,
// a wheel and two pedals): the window, the clock, the controls, the sound and the files around the game.
//   core 1  the game and its drawing (this thread)     core 0  the system, the sound (AAudio), the controls
//   core 2  the disk's reader
//
// The disk image: calspeed.chd in the app's folder on the memory card, /storage/<card>/Android/data/<package>/files/ (or
// the launch extra `disk`). The settings and the best times are kept in the app's internal folder.
//
// Controls (/dev/umidokey3, /dev/umidokey, as src/main_android.cpp): wheel, gas, brake; START start; LIVE a coin, in a
// race the radio; VIEW the next view; the lever the gears; START + LIVE held 1 s quits. Elsewhere a game controller or a
// keyboard (arrows, 1 start, 5 coin, Q view, R radio, A / Z shift). Back quits.
//
// Launch extras: free_play (0, 1), difficulty (1 easiest to 6 hardest), fps (60, or the board's 30 on the road),
// resolution (1, 2 times the board's 512x384, or native: the screen's, as without it): also when the launcher comes back to a
// running game with others; volume (percent); rumble (off, weak, normal, strong): the wheel's motor. For tests: size=<w>x<h> the picture's, inputs=<file>, track, drive, noclock, trace, stats=1,
// shot=<ticks>, fresh=1 (nothing kept is read or written), finish=1 (waits for the GPU, to time it).
#include "game/calls.h"
#include "game/gfx.h"
#include "game/host.h"
#include "game/names.h"
#include "gl.h"
#include "input/wheel_relay_android.h"
#include "input/wheel_shake.h"
#include "platform/os.h"
#include "video/png_io.h"
#include <EGL/egl.h>
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <csignal>
#include <ctime>
#include <dlfcn.h>
#include <map>
#include <ucontext.h>
#include <unistd.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "calspeed", __VA_ARGS__)

void profile_write(); extern volatile int s_ats; extern int s_profile;
namespace {
android_app *s_app; std::atomic<bool> s_quit{false}, s_paused{false}, s_away{false}, s_settings{false};
std::string s_folder, s_card, s_kept_file;
cs::Disk s_disk;

std::string option(const char *name)                               // an extra of the intent (MidvActivity.java)
{
	JNIEnv *env = nullptr; JavaVM *vm = s_app->activity->vm; std::string out;
	if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return out;
	jobject act = s_app->activity->clazz; jclass cls = env->GetObjectClass(act);
	if (jmethodID m = env->GetMethodID(cls, "option", "(Ljava/lang/String;)Ljava/lang/String;"))
	{
		jstring key = env->NewStringUTF(name);
		if (auto v = static_cast<jstring>(env->CallObjectMethod(act, m, key))) { const char *c = env->GetStringUTFChars(v, nullptr); out = c; env->ReleaseStringUTFChars(v, c); }
	}
	if (env->ExceptionCheck()) env->ExceptionClear();
	vm->DetachCurrentThread(); return out;
}

// ---- the window; the context stays when the window goes ----
EGLDisplay s_dpy; EGLConfig s_cfg; EGLContext s_ctx; EGLSurface s_surf = EGL_NO_SURFACE, s_none = EGL_NO_SURFACE; int s_sw = 0, s_sh = 0;
bool open_display()
{
	s_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY); if (!eglInitialize(s_dpy, nullptr, nullptr)) return false;
	const EGLint a[] = {EGL_RENDERABLE_TYPE, 0x40, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_NONE};
	EGLint n = 0; if (!eglChooseConfig(s_dpy, a, &s_cfg, 1, &n) || !n) return false;
	const EGLint c[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, p[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
	s_ctx = eglCreateContext(s_dpy, s_cfg, EGL_NO_CONTEXT, c); s_none = eglCreatePbufferSurface(s_dpy, s_cfg, p);
	return s_ctx != EGL_NO_CONTEXT && eglMakeCurrent(s_dpy, s_none, s_none, s_ctx);
}
void window_gone() { eglMakeCurrent(s_dpy, s_none, s_none, s_ctx); if (s_surf != EGL_NO_SURFACE) eglDestroySurface(s_dpy, s_surf); s_surf = EGL_NO_SURFACE; }
void window_here(ANativeWindow *w)
{
	if (!s_ctx) return;
	EGLint f = 0; eglGetConfigAttrib(s_dpy, s_cfg, EGL_NATIVE_VISUAL_ID, &f); ANativeWindow_setBuffersGeometry(w, 0, 0, f);
	s_surf = eglCreateWindowSurface(s_dpy, s_cfg, w, nullptr);
	if (s_surf == EGL_NO_SURFACE || !eglMakeCurrent(s_dpy, s_surf, s_surf, s_ctx)) { LOG("no window surface: %x", eglGetError()); window_gone(); return; }
	eglSwapInterval(s_dpy, 1); eglQuerySurface(s_dpy, s_surf, EGL_WIDTH, &s_sw); eglQuerySurface(s_dpy, s_surf, EGL_HEIGHT, &s_sh);
	LOG("window %dx%d, %s", s_sw, s_sh, reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
}

// ---- the sound: 31250 a second, taken to the device's rate in the callback ----
AAudioStream *s_sound; std::atomic<int> s_sound_us{0}, s_sound_worst{0};
aaudio_data_callback_result_t sound_out(AAudioStream *st, void *, void *data, int32_t n)
{
	static thread_local bool placed = false; if (!placed) { placed = true; os::pin_thread_to_core(0); }
	static int16_t b[482]; static int at = 0, have = 0; static double pos = 0; int16_t *o = static_cast<int16_t *>(data);
	if (s_paused) { std::memset(o, 0, size_t(n) * 4); return AAUDIO_CALLBACK_RESULT_CONTINUE; }
	const double step = 31250.0 / AAudioStream_getSampleRate(st), t = os::seconds();
	for (int i = 0; i < n; i++, o += 2)
	{
		while (at + 1 >= have) { b[0] = have ? b[(have - 1) * 2] : 0; b[1] = have ? b[(have - 1) * 2 + 1] : 0; at -= have ? have - 1 : 0; game::snd_render(b + 2); have = 241; }
		const int16_t *p = b + at * 2; o[0] = int16_t(p[0] + (p[2] - p[0]) * float(pos)); o[1] = int16_t(p[1] + (p[3] - p[1]) * float(pos));
		pos += step; while (pos >= 1) pos -= 1, at++;
	}
	const int us = int((os::seconds() - t) * 1e6); s_sound_us += us; if (us > s_sound_worst) s_sound_worst = us;
	return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
void open_sound()
{
	AAudioStreamBuilder *b = nullptr; if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
	AAudioStreamBuilder_setSampleRate(b, 48000); AAudioStreamBuilder_setChannelCount(b, 2); AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
	AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY); AAudioStreamBuilder_setDataCallback(b, sound_out, nullptr);
	const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s_sound); AAudioStreamBuilder_delete(b);
	if (r != AAUDIO_OK) { LOG("sound: %s", AAudio_convertResultToText(r)); s_sound = nullptr; return; }
	AAudioStream_setBufferSizeInFrames(s_sound, AAudioStream_getFramesPerBurst(s_sound) * 4); AAudioStream_requestStart(s_sound);
	LOG("sound: %d Hz, %d frames a burst, %d queued", AAudioStream_getSampleRate(s_sound), AAudioStream_getFramesPerBurst(s_sound), AAudioStream_getBufferSizeInFrames(s_sound));
}

// ---- the controls ----
constexpr uint16_t RAW_START = 0x0020, RAW_LEVER_UP = 0x0040, RAW_VIEW = 0x0080, RAW_LIVE = 0x0200, RAW_LEVER_DOWN = 0x4000;
std::atomic<int> s_raw_wheel{128}, s_raw_gas{255}, s_raw_brake{255}, s_raw_buttons{0}; bool s_cabinet = false, s_floor_new = false; int s_floor[2] = {96, 96};
std::string s_floor_file; bool s_keys[AKEYCODE_PROFILE_SWITCH + 1]; float s_stick = 0, s_trig[2] = {0, 0};
WheelRelay s_wheel; ShakeStrength s_strength{}; bool s_shaking = false;   // (the wheel's motor)
void cabinet_reader()
{
	os::pin_thread_to_core(0);
	const int a = open("/dev/umidokey3", O_RDONLY), d = open("/dev/umidokey", O_RDONLY);
	for (;;)
	{
		uint8_t b[8];
		if (read(a, b, sizeof b) >= 3) { s_raw_brake = b[0]; s_raw_gas = b[1]; s_raw_wheel = b[2]; }
		if (read(d, b, sizeof b) >= 2) s_raw_buttons = b[0] | b[1] << 8;
		usleep(4000);
	}
}
void start_cabinet()
{
	const int f = open("/dev/umidokey3", O_RDONLY); if (f < 0) return;
	uint8_t b[8]; s_cabinet = read(f, b, sizeof b) >= 3; close(f); if (!s_cabinet) return;
	if (FILE *p = std::fopen(s_floor_file.c_str(), "r")) { if (std::fscanf(p, "%d %d", &s_floor[0], &s_floor[1]) != 2) s_floor[0] = s_floor[1] = 96; std::fclose(p); }
	std::thread(cabinet_reader).detach(); s_wheel.start(s_app->activity); LOG("reading the cabinet's wheel, pedals and buttons");
}
int pedal(int raw, int &floor)                                     // 0..100; the travel learns the lowest seen
{
	if (raw < floor) { floor = raw; s_floor_new = true; }
	return raw >= 249 ? 0 : std::clamp((249 - raw) * 100 / std::max(1, 249 - floor), 0, 100);
}
enum class Device { other, umidokey2, robot };                     // (the cabinet's second copy of its controls, as key presses)
Device device_of(int32_t id)
{
	static std::map<int32_t, Device> known; if (const auto it = known.find(id); it != known.end()) return it->second;
	std::string name; JNIEnv *env = nullptr; JavaVM *vm = s_app->activity->vm; if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return Device::other;
	jclass cls = env->FindClass("android/view/InputDevice"); jmethodID get = cls ? env->GetStaticMethodID(cls, "getDevice", "(I)Landroid/view/InputDevice;") : nullptr;
	jmethodID nm = get ? env->GetMethodID(cls, "getName", "()Ljava/lang/String;") : nullptr; jobject dev = nm ? env->CallStaticObjectMethod(cls, get, jint(id)) : nullptr;
	if (dev && !env->ExceptionCheck()) if (auto v = static_cast<jstring>(env->CallObjectMethod(dev, nm))) { const char *c = env->GetStringUTFChars(v, nullptr); name = c; env->ReleaseStringUTFChars(v, c); }
	if (env->ExceptionCheck()) env->ExceptionClear();
	vm->DetachCurrentThread(); return known[id] = name == "umidokey2" ? Device::umidokey2 : name == "robot" ? Device::robot : Device::other;
}
int32_t on_input(android_app *, AInputEvent *e)
{
	const Device d = device_of(AInputEvent_getDeviceId(e)); if (d == Device::umidokey2) return 1;
	if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY)
	{
		const int32_t c = AKeyEvent_getKeyCode(e); const bool down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
		if (c == AKEYCODE_VOLUME_UP || c == AKEYCODE_VOLUME_DOWN || c == AKEYCODE_VOLUME_MUTE) return 0;
		if (c == AKEYCODE_BACK && !down) s_quit = true;
		if (d == Device::robot && s_cabinet) return 1;
		if (c >= 0 && c < int32_t(sizeof s_keys)) s_keys[c] = down;
		return 1;
	}
	if ((AInputEvent_getSource(e) & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK)
	{
		auto ax = [&](int a) { return AMotionEvent_getAxisValue(e, a, 0); };
		s_stick = ax(AMOTION_EVENT_AXIS_X); s_trig[0] = std::max(ax(AMOTION_EVENT_AXIS_RTRIGGER), ax(AMOTION_EVENT_AXIS_GAS)); s_trig[1] = std::max(ax(AMOTION_EVENT_AXIS_LTRIGGER), ax(AMOTION_EVENT_AXIS_BRAKE));
		return 1;
	}
	return 0;
}

// ---- time, and the system's messages ----
double s_zero = 0; int s_tick = 0; bool s_fresh = false;
uint64_t micros() { return uint64_t((os::seconds() - s_zero) * 1e6); }
void keep()
{
	if (!s_fresh)
	{
		cs::Bytes b; game::kept(b); const std::string t = s_kept_file + ".new";
		{ std::ofstream f(t, std::ios::binary); f.write(reinterpret_cast<const char *>(b.data()), long(b.size())); if (!f) return; }
		std::rename(t.c_str(), s_kept_file.c_str());
	}
	if (s_floor_new) if (FILE *f = std::fopen(s_floor_file.c_str(), "w")) { std::fprintf(f, "%d %d\n", s_floor[0], s_floor[1]); std::fclose(f); s_floor_new = false; }
}
void on_command(android_app *app, int32_t c)
{
	if (c == APP_CMD_INIT_WINDOW && app->window) window_here(app->window);
	else if (c == APP_CMD_TERM_WINDOW) window_gone();
	else if (c == APP_CMD_PAUSE) { s_paused = s_away = true; if (s_tick) keep(); }
	else if (c == APP_CMD_RESUME) s_paused = s_away = false, s_settings = true;
	else if (c == APP_CMD_DESTROY) s_quit = true;
}
void poll(int ms)
{
	int ev; android_poll_source *src;
	while (ALooper_pollOnce(ms, nullptr, &ev, reinterpret_cast<void **>(&src)) >= 0) { if (src) src->process(s_app, src); ms = 0; if (s_app->destroyRequested) s_quit = true; }
}
void leave()                                                       // (the process ends with the game, once the activity has left the front)
{
	if (s_tick) keep();
	s_paused = true; ANativeActivity_finish(s_app->activity);
	for (int i = 0; i < 40 && !s_away && !s_app->destroyRequested; i++) poll(50);
	_exit(0);
}
void events()
{
	poll(0);
	if (!s_quit && (s_paused || s_surf == EGL_NO_SURFACE))          // the game stands still, its clock too
	{
		const double t = os::seconds(); while (!s_quit && (s_paused || s_surf == EGL_NO_SURFACE)) poll(100);
		s_zero += os::seconds() - t;
	}
	if (s_quit) leave();
}

// ---- 60 times a second ----
std::multimap<int, std::pair<std::string, std::pair<uint32_t, int>>> s_script; uint32_t s_sys = 0, s_in1 = 0; int s_pots[3] = {0, 0, 0}; bool s_no_clock = false;
int &cell(uint32_t a) { return *reinterpret_cast<int *>(game::host(a)); }
void input()
{
	s_tick++;
	if (s_tick % 60 == 0 && game::kept_dirty()) keep();
	for (auto [it, end] = s_script.equal_range(s_tick); it != end; ++it)
	{
		const auto &[port, v] = it->second; const auto &[mask, value] = v;
		if (port == "ANALOG0") s_pots[0] = (value - 128) * 100 / 127; else if (port == "ANALOG1") s_pots[1] = value * 100 / 255; else if (port == "ANALOG2") s_pots[2] = value * 100 / 255;
		else { uint32_t &p = port == "SYSTEM" ? s_sys : s_in1; if (value) { if (port == "SYSTEM" && (mask & 3) && !(p & mask)) game::coin(mask & 1 ? 0 : 1); p |= mask; } else p &= ~mask; }
	}
	if (s_no_clock && cell(game::k_Game) == 12) cell(0x80701d88) = 3600;
	uint32_t sys = s_sys, in1 = s_in1; int wheel = s_pots[0], gas = s_pots[1], brake = s_pots[2];
	auto key = [](int c) { return s_keys[c]; }; const int raw = s_cabinet ? s_raw_buttons.load() : 0;
	bool start = (raw & RAW_START) || key(AKEYCODE_BUTTON_START) || key(AKEYCODE_1) || key(AKEYCODE_ENTER), live = (raw & RAW_LIVE) || key(AKEYCODE_BUTTON_SELECT) || key(AKEYCODE_5);
	static int held = 0; if ((raw & RAW_START) && (raw & RAW_LIVE)) { start = live = false; if (++held > 60) s_quit = true; } else held = 0;
	const int state = cell(game::k_Game); const bool race = state >= 10 && state <= 12; static bool live_was = false;
	if (live && !live_was && !race) game::coin(0);
	if ((live && race) || key(AKEYCODE_R) || key(AKEYCODE_BUTTON_Y)) in1 |= 2;
	live_was = live; if (start) sys |= 4;
	if (key(AKEYCODE_MINUS)) sys |= 0x800;
	if (key(AKEYCODE_EQUALS)) sys |= 0x1000;
	const bool view = (raw & RAW_VIEW) || key(AKEYCODE_BUTTON_X) || key(AKEYCODE_Q); static bool view_was = false; static int next = 0, view_hold = 0;
	if (view && !view_was) next = (next + 1) % 3, view_hold = 6;
	view_was = view; if (view_hold > 0) view_hold--, in1 |= 0x10u << next;
	// (the cabinet's lever: pulled down it shifts up, pushed up it shifts down)
	const bool up = (raw & RAW_LEVER_DOWN) || key(AKEYCODE_BUTTON_R1) || key(AKEYCODE_A), down = (raw & RAW_LEVER_UP) || key(AKEYCODE_BUTTON_L1) || key(AKEYCODE_Z);
	static bool up_was = false, down_was = false; static int gear = 0;
	if (state == 10) gear = 0;
	if (up && !up_was) gear = std::min(3, gear + 1);
	if (down && !down_was) gear = std::max(0, gear - 1);
	up_was = up; down_was = down; in1 |= 0x1000u << gear;
	if (s_script.empty())
	{
		static int turn = 0; const int to = (key(AKEYCODE_DPAD_RIGHT) - key(AKEYCODE_DPAD_LEFT)) * 80; turn += std::clamp(to - turn, -6, 6);
		if (s_cabinet) wheel = std::clamp((s_raw_wheel - 128) * 100 / 127, -100, 100); else wheel = std::fabs(s_stick) > 0.12f ? int(s_stick * 100) : turn;
		gas = std::max({s_cabinet ? pedal(s_raw_gas, s_floor[0]) : 0, int(s_trig[0] * 100), key(AKEYCODE_DPAD_UP) || key(AKEYCODE_BUTTON_A) ? 100 : 0});
		brake = std::max({s_cabinet ? pedal(s_raw_brake, s_floor[1]) : 0, int(s_trig[1] * 100), key(AKEYCODE_DPAD_DOWN) || key(AKEYCODE_BUTTON_B) ? 100 : 0});
	}
	game::g_host.switches = sys << 16 | in1;
	if (s_shaking)
	{
		static WheelShake shake; Telemetry t; t.valid = true; t.car_hits = game::g_host.bumps;
		s_wheel.set(shake.tick(s_strength, state == 12, t, game::g_host.force_low, game::g_host.force_high)); game::g_host.force_seen();
	}
	*game::host(game::k_ad8val) = uint8_t(int8_t(wheel)); *game::host(0x804919c9) = uint8_t(gas); *game::host(0x804919ca) = uint8_t(brake);
}

// ---- the picture ----
bool s_stats = false, s_finish = false; std::set<int> s_shots; double s_waited = 0;
void idle() { const double t = os::seconds(); usleep(500); events(); s_waited += os::seconds() - t; }
void shot(int n)
{
	std::vector<uint8_t> rgb; int w, h; game::gfx_read(rgb, w, h); std::vector<uint8_t> px(size_t(w * h * 4), 255);
	for (size_t i = 0; i < size_t(w * h); i++) std::memcpy(&px[i * 4], &rgb[i * 3], 3);
	png_write_rgba(s_card + "/cs_" + std::to_string(n) + ".png", w, h, px.data());
}
void settings();
void present(int interval)
{
	static int last = 0, count = 0, missed = 0, from = 0; static double slot = 0, begin = 0, work = 0, worst = 0, gl = 0, stat = 0;
	for (int n = last + 1; n <= s_tick; n++) if (s_shots.count(n)) shot(n);
	last = s_tick;
	const double t0 = os::seconds(); const int pw = std::min(s_sw, s_sh * 4 / 3), ph = pw * 3 / 4;
	game::gfx_shown(pw, ph);
	if (s_surf != EGL_NO_SURFACE) game::gfx_present((s_sw - pw) / 2, (s_sh - ph) / 2, pw, ph);
	if (s_finish) glFinish();
	const double t1 = os::seconds();
	if (begin > 0) { const double w = t1 - begin - s_waited; work += w; gl += t1 - t0; worst = std::max(worst, w); if (w > 1.0 / 60) { missed++; if (s_stats) LOG("late: tick %d %.1f ms, end %.1f, reading %d us, textures %d us", s_tick, w * 1000, (t1 - t0) * 1000, int(game::g_gfx.read_us), int(game::g_gfx.bind_us)); } }
	{ static int mark = 0; if (s_profile == 2 && begin > 0 && t1 - begin - s_waited < 0.025) s_ats = mark; mark = s_ats; }  // profile=2: only the late ones
	game::g_gfx.read_us = game::g_gfx.bind_us = 0;
	if (s_surf != EGL_NO_SURFACE) eglSwapBuffers(s_dpy, s_surf);
	events(); if (s_settings) { s_settings = false; settings(); }
	const double now = os::seconds(), step = 1.0 / 60; if (interval > 0) { if (now > slot + 4 * step) slot = now; slot += step; if (slot > now + 0.0015) usleep(useconds_t((slot - now - 0.001) * 1e6)); }
	count++; if (stat == 0) stat = now, from = s_tick;
	if (now - stat >= 5)
	{
		profile_write();
		if (s_stats) LOG("state %d tick %d: %.1f pictures and %.1f ticks a second; %.2f ms a picture, worst %.1f, %d over; end %.2f; %d triangles, %d draws, %d uploads; sound %.1f%% of a core, worst %.1f ms", cell(game::k_Game), s_tick,
			count / (now - stat), (s_tick - from) / (now - stat), work * 1000 / count, worst * 1000, missed, gl * 1000 / count, game::g_gfx.triangles / count, game::g_gfx.draws / count, game::g_gfx.uploads, s_sound_us.exchange(0) / (now - stat) / 1e4, s_sound_worst.exchange(0) / 1000.0);
		game::g_gfx = {}; count = missed = 0; work = worst = gl = 0; stat = now; from = s_tick;
	}
	s_waited = 0; begin = os::seconds();
}
// the launcher's settings: at the start, and again when it comes back to the running game (its new intent: MidvActivity.java)
void settings()
{
	static int free_play = -1, difficulty = -1;
	auto number = [](const char *n, int lo, int hi) { const std::string s = option(n); const int v = s.empty() ? -1 : std::atoi(s.c_str()); return v >= lo && v <= hi ? v : -1; };
	const int f = number("free_play", 0, 1), d = number("difficulty", 1, 6), fps = number("fps", 30, 60);
	game::operator_settings(f != free_play ? f : -1, d != difficulty ? d : -1);
	if (f >= 0) free_play = f;
	if (d >= 0) difficulty = d;
	if (fps >= 0) game::g_host.board_pace = fps < 60;
	// (times the board's 512 x 384, or as large as it is shown)
	const std::string r = option("resolution"); const int by = r.empty() ? 0 : std::atoi(r.c_str()), shown = std::min(s_sw, s_sh * 4 / 3);
	if (by == 1 || by == 2) game::gfx_resize(512 * by, 384 * by); else if (r == "native" && shown > 0) game::gfx_resize(shown, shown * 3 / 4);
	if (!r.empty()) LOG("resolution %s", r.c_str());
	const std::string rumble = option("rumble"); s_shaking = ShakeStrength::named(rumble.c_str(), s_strength);
	LOG("wheel feedback %s", rumble.empty() ? "normal" : rumble.c_str());
	LOG("free play %d, difficulty %d, %d pictures a second", f, d, game::g_host.board_pace ? 30 : 60);
}
void log(int line, const char *t) { if (s_stats) LOG("[%d] %d: %s", s_tick, line, t); }

std::string find_disk()
{
	const std::string given = option("disk"); if (!given.empty()) return given;
	for (const std::string &d : {s_card, s_folder}) { struct stat st{}; if (stat((d + "/calspeed.chd").c_str(), &st) == 0) return d + "/calspeed.chd"; }
	return "";
}
}   // namespace

// profile=1: where the game's thread is, 100 times or so a second (what the kernel allows), in races; written to the log with the statistics.
static uint32_t s_at[60000], s_by[60000]; volatile int s_ats = 0; int s_profile = 0;
static void profile_hit(int, siginfo_t *, void *c)
{
	const int n = s_ats; if (n >= 60000 || cell(game::k_Game) < 11 || cell(game::k_Game) > 12) return;
#ifdef __arm__
	const auto &m = ((ucontext_t *)c)->uc_mcontext; s_at[n] = uint32_t(m.arm_pc); s_by[n] = uint32_t(m.arm_lr);
#endif
	s_ats = n + 1;
}
static void profile_start()
{
	struct sigaction a = {}; a.sa_sigaction = profile_hit; a.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGPROF, &a, nullptr);
	sigevent e = {}; e.sigev_notify = SIGEV_THREAD_ID; e.sigev_signo = SIGPROF; e._sigev_un._tid = gettid();
	timer_t t; if (timer_create(CLOCK_THREAD_CPUTIME_ID, &e, &t)) { LOG("no profile"); return; }
	itimerspec i = {{0, 1000000}, {0, 1000000}}; timer_settime(t, 0, &i, nullptr);
}
void profile_write()
{
	static bool done = false; if (done || s_ats < (s_profile == 2 ? 6 : 1100)) return;
	done = true; const int n = s_ats; std::map<std::string, int> h; Dl_info d;
	for (int i = 0; i < n; i++)
	{
		// (elsewhere: with the place in the game it was called from, where that is known)
		std::string t;
		for (const uint32_t at : {s_at[i], s_by[i]})
		{
			const char *f = dladdr((void *)uintptr_t(at), &d) && d.dli_fname ? strrchr(d.dli_fname, '/') : nullptr; const bool ours = f && strstr(f, "calspeed"); char b[200];
			snprintf(b, sizeof b, ours ? "%s %x" : "%s", f ? f + 1 : "?", ours ? unsigned(at - uint32_t(uintptr_t(d.dli_fbase))) & ~3u : 0); t += (t.empty() ? "" : " < ") + std::string(b); if (ours) break;
		}
		h[t]++;
	}
	FILE *f = fopen((s_card + "/profile.txt").c_str(), "w"); if (!f) { LOG("profile: no file"); return; }
	for (auto &x : h) fprintf(f, "%d %s\n", x.second, x.first.c_str()); fclose(f); LOG("profile written");
}
void android_main(android_app *app)
{
	s_app = app; app->onAppCmd = on_command; app->onInputEvent = on_input;
	os::pin_thread_to_core(1); os::thread_raise_priority();
	s_folder = app->activity->internalDataPath ? app->activity->internalDataPath : "/data/local/tmp"; s_kept_file = s_folder + "/kept"; s_floor_file = s_folder + "/pedals.txt";
	std::string pkg = s_folder.substr(0, s_folder.rfind("/files")); pkg = pkg.substr(pkg.find_last_of('/') + 1);
	if (DIR *d = opendir("/storage")) { while (dirent *e = readdir(d)) { struct stat st{}; const std::string p = std::string("/storage/") + e->d_name + "/Android/data/" + pkg + "/files"; if (e->d_name[0] != '.' && std::strcmp(e->d_name, "self") && std::strcmp(e->d_name, "emulated") && std::strncmp(e->d_name, "sdcard", 6) && stat(p.c_str(), &st) == 0) s_card = p; } closedir(d); }
	if (s_card.empty()) s_card = "/storage/emulated/0/Android/data/" + pkg + "/files";
	const std::string disk = find_disk(); std::string err; const double t0 = os::seconds();
	if (disk.empty() || !s_disk.open(disk, err)) { LOG("no disk image (%s): put calspeed.chd in %s", err.c_str(), s_card.c_str()); leave(); }
	LOG("disk %s, %.1f s", disk.c_str(), os::seconds() - t0);
	auto number = [](const char *n, int none) { const std::string s = option(n); return s.empty() ? none : std::atoi(s.c_str()); };
	int w = 1280, h = 960; if (const std::string s = option("size"); !s.empty()) std::sscanf(s.c_str(), "%dx%d", &w, &h);
	s_stats = number("stats", 0); s_finish = number("finish", 0); s_no_clock = number("noclock", 0); s_fresh = number("fresh", 0);
	if (const std::string s = option("shot"); !s.empty()) { std::istringstream in(s); for (std::string n; std::getline(in, n, ',');) s_shots.insert(std::atoi(n.c_str())); }
	if (const std::string f = option("inputs"); !f.empty())
	{
		std::ifstream in(f); std::string l;
		while (std::getline(in, l)) { std::istringstream s(l); int t, v = 0; std::string p; uint32_t m = 0; if (!(s >> t >> p) || p[0] == '#') continue; if (p.rfind("ANALOG", 0) == 0) s >> v; else s >> std::hex >> m >> std::dec >> v; s_script.emplace(t, std::make_pair(p, std::make_pair(m, v))); }
		LOG("%zu inputs", s_script.size());
	}
	if (!open_display()) { LOG("no OpenGL ES 3"); leave(); }
	if (!game::gfx_init(w, h, err)) { LOG("%s", err.c_str()); leave(); }
	if (app->window && s_surf == EGL_NO_SURFACE) window_here(app->window);
	start_cabinet();
	while (!s_quit && s_surf == EGL_NO_SURFACE) poll(100);
	game::g_ram = static_cast<uint8_t *>(std::calloc(game::kRamSize, 1));
	game::Host &g = game::g_host; g.disk = &s_disk; g.micros = micros; g.input = input; g.idle = idle; g.log = log; g.present = present;
	s_profile = number("profile", 0); if (s_profile) profile_start(); g.reader_start = [] { os::pin_thread_to_core(2); }; g.track = number("track", -1); g.drive = number("drive", 0); g.trace = number("trace", 0);
	if (!game::load_program()) { LOG("no program on the disk"); leave(); }
	cs::Bytes kept; if (!s_fresh) { std::ifstream f(s_kept_file, std::ios::binary); kept.assign(std::istreambuf_iterator<char>(f), {}); }
	game::eer_init(kept.empty() ? nullptr : &kept);
	if (const int v = number("volume", -1); v >= 0 && v <= 100) { uint8_t *p = game::host(0x80485978); p[0] = uint8_t(v * 255 / 100); p[1] = uint8_t(v * 195 / 100); }
	s_settings = false; settings();
	s_zero = os::seconds(); open_sound();
	game::game_main(); leave();
}
