// The game program for Android, made for the Arcade1Up Ridge Racer cabinet (a MediaTek MT8168: four Cortex-A53s, 32-bit
// Android 10, a 1280x960 panel at 63.65 Hz, a wheel and two pedals) - Cruis'n USA and Cruis'n World. The games' code
// runs as everywhere: the recompiled program of the version, static and strict (tools/recomp; the modules are libraries
// of the APK). The machine's work is spread over the cores as Keisho does it on this cabinet:
//   core 1  the main CPU (this thread)          core 2  the rasteriser (MidVUnit::raster_thread)
//   core 3  the sound CPU, a frame behind        core 0  the system, the picture (GLES 3), the sound output (AAudio)
// The picture is the boards' own software one; the palette is looked up on the GPU (MidVUnit::palette_on_display).
//
// Each game is an APK of its own (assets/game.txt names it; the launch extra `game` = usa | world | offroad overrides).
// Off Road Challenge: START is also the nitro (the game's own button), VIEW its three views as in the Cruis'n games. Its ROM
// set comes with it (assets/roms) and is copied to the app's folder on the first start; the saves (NVRAM, the pedals'
// travel) are kept there too.
//
// Controls on the cabinet (/dev/umidokey3, /dev/umidokey: an app whose targetSdk is 25 may read them): the wheel, gas,
// brake; START start; LIVE a coin; VIEW the next view; the shifter the gears; START + LIVE held 1 s quits; VIEW + LIVE
// held 2 s is the TEST switch. Elsewhere: a game controller (left stick, triggers, A gas, B brake, Start, Select coin,
// X view, shoulders shift) or a keyboard (arrows, 5 coin, 1 start, Q view, A / Z shift, F2 test). Back quits.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/dcs.h"
#include "machine/midvunit.h"
#include "machine/recomp_module.h"
#include "platform/os.h"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "midv", __VA_ARGS__)

namespace {

android_app *g_app = nullptr;
std::atomic<bool> g_quit{false};
std::atomic<bool> g_paused{false};

// ---- small things
std::string intent_option(const char *name)
{
	// (the activity's option(): an extra of the intent that started it, as a string - MidvActivity.java)
	JNIEnv *env = nullptr;
	JavaVM *vm = g_app->activity->vm;
	if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return std::string();
	std::string out;
	jobject act = g_app->activity->clazz;
	jclass cls = env->GetObjectClass(act);
	jmethodID m = env->GetMethodID(cls, "option", "(Ljava/lang/String;)Ljava/lang/String;");
	if (m)
	{
		jstring key = env->NewStringUTF(name);
		auto value = static_cast<jstring>(env->CallObjectMethod(act, m, key));
		if (value)
		{
			const char *c = env->GetStringUTFChars(value, nullptr);
			out = c;
			env->ReleaseStringUTFChars(value, c);
			env->DeleteLocalRef(value);
		}
		env->DeleteLocalRef(key);
	}
	if (env->ExceptionCheck()) env->ExceptionClear();
	env->DeleteLocalRef(cls);
	vm->DetachCurrentThread();
	return out;
}

void make_dirs(const std::string &p)
{
	for (size_t i = 1; i <= p.size(); i++)
		if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755);
}

// copies an asset to `path` unless a file of its size is there
bool copy_asset(const char *asset, const std::string &path)
{
	AAsset *a = AAssetManager_open(g_app->activity->assetManager, asset, AASSET_MODE_STREAMING);
	if (!a) return false;
	const off_t size = AAsset_getLength(a);
	struct stat st{};
	if (stat(path.c_str(), &st) == 0 && st.st_size == size) { AAsset_close(a); return true; }
	make_dirs(path.substr(0, path.find_last_of('/')));
	const std::string tmp = path + ".part";
	FILE *f = std::fopen(tmp.c_str(), "wb");
	bool ok = f != nullptr;
	char buf[1 << 16];
	int n;
	while (ok && (n = AAsset_read(a, buf, sizeof buf)) > 0) ok = std::fwrite(buf, 1, size_t(n), f) == size_t(n);
	if (f) std::fclose(f);
	AAsset_close(a);
	if (ok) ok = std::rename(tmp.c_str(), path.c_str()) == 0;
	LOG("asset %s -> %s: %s", asset, path.c_str(), ok ? "copied" : "failed");
	return ok;
}

// ---- the picture: the frame's palette indices and the palette, handed over by the rasteriser's thread
struct Picture
{
	std::vector<uint16_t> idx;   // w * h
	std::vector<uint32_t> pal;   // 32768, 0x00RRGGBB
	int w = 0, h = 0;
	uint64_t seq = 0;
};
std::mutex g_pic_mx;
Picture g_pic[3];                // the newest, the one being shown, a free one
int g_pic_newest = -1, g_pic_shown = -1;
std::condition_variable g_pic_cv;

void on_frame(const uint32_t *frame, int w, int h, const uint32_t *pal)
{
	// (the rasteriser's thread: into a buffer neither newest nor shown)
	int slot;
	{
		std::lock_guard<std::mutex> g(g_pic_mx);
		slot = 0;
		while (slot == g_pic_newest || slot == g_pic_shown) slot++;
	}
	Picture &p = g_pic[slot];
	p.w = w; p.h = h;
	p.idx.resize(size_t(w) * size_t(h));
	for (int y = 0; y < h; y++)
	{
		const uint32_t *src = frame + size_t(y) * MidVUnit::FRAME_STRIDE;
		uint16_t *dst = &p.idx[size_t(y) * size_t(w)];
		for (int x = 0; x < w; x++) dst[x] = uint16_t(src[x] & 0x7fff);
	}
	p.pal.assign(pal, pal + 32768);
	{
		std::lock_guard<std::mutex> g(g_pic_mx);
		static uint64_t seq = 0;
		p.seq = ++seq;
		g_pic_newest = slot;
	}
	g_pic_cv.notify_one();
}

// ---- the window and GLES 3 (the render thread)
std::mutex g_win_mx;
ANativeWindow *g_window = nullptr;   // (set by the system's commands, used by the render thread)
std::atomic<bool> g_window_changed{false};

const char *kVertex = R"(#version 300 es
out vec2 v_uv;
void main() {
	vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
	v_uv = vec2(p.x, 1.0 - p.y);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";
// bilinear, from four palette lookups (the indices cannot be filtered: the colours are)
const char *kFragment = R"(#version 300 es
precision highp float;
precision highp int;
precision highp usampler2D;
uniform usampler2D u_idx;
uniform sampler2D u_pal;
uniform vec2 u_size;
in vec2 v_uv;
out vec4 o_col;
vec3 px(ivec2 p) {
	p = clamp(p, ivec2(0), ivec2(u_size) - 1);
	uint i = texelFetch(u_idx, p, 0).r & 0x7fffu;
	return texelFetch(u_pal, ivec2(int(i & 255u), int(i >> 8u)), 0).bgr;
}
void main() {
	vec2 t = v_uv * u_size - 0.5;
	ivec2 b = ivec2(floor(t));
	vec2 f = fract(t);
	vec3 c = mix(mix(px(b), px(b + ivec2(1, 0)), f.x), mix(px(b + ivec2(0, 1)), px(b + ivec2(1, 1)), f.x), f.y);
	o_col = vec4(c, 1.0);
})";

GLuint compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, nullptr);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) { char log[1024]; glGetShaderInfoLog(s, sizeof log, nullptr, log); LOG("shader: %s", log); }
	return s;
}

void render_thread()
{
	os::pin_thread_to_core(0);   // (the emulation's threads have cores 1-3)
	EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(dpy, nullptr, nullptr);
	const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, 0x40 /* EGL_OPENGL_ES3_BIT */, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
	                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
	EGLConfig cfg;
	EGLint n = 0;
	eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n);
	const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
	EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	EGLSurface surf = EGL_NO_SURFACE;
	GLuint prog = 0, tex_idx = 0, tex_pal = 0, vao = 0;
	GLint u_size = -1;
	int sw = 0, sh = 0;
	uint64_t shown_seq = 0;
	int tw = 0, th = 0;
	while (!g_quit.load())
	{
		if (g_window_changed.exchange(false))
		{
			std::lock_guard<std::mutex> g(g_win_mx);
			if (surf != EGL_NO_SURFACE) { eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroySurface(dpy, surf); surf = EGL_NO_SURFACE; }
			if (g_window)
			{
				surf = eglCreateWindowSurface(dpy, cfg, g_window, nullptr);
				eglMakeCurrent(dpy, surf, surf, ctx);
				eglSwapInterval(dpy, 1);
				eglQuerySurface(dpy, surf, EGL_WIDTH, &sw);
				eglQuerySurface(dpy, surf, EGL_HEIGHT, &sh);
				if (!prog)
				{
					prog = glCreateProgram();
					glAttachShader(prog, compile(GL_VERTEX_SHADER, kVertex));
					glAttachShader(prog, compile(GL_FRAGMENT_SHADER, kFragment));
					glLinkProgram(prog);
					glUseProgram(prog);
					glUniform1i(glGetUniformLocation(prog, "u_idx"), 0);
					glUniform1i(glGetUniformLocation(prog, "u_pal"), 1);
					u_size = glGetUniformLocation(prog, "u_size");
					glGenVertexArrays(1, &vao);
					glGenTextures(1, &tex_idx);
					glGenTextures(1, &tex_pal);
					glActiveTexture(GL_TEXTURE1);
					glBindTexture(GL_TEXTURE_2D, tex_pal);
					glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256, 128);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
					glActiveTexture(GL_TEXTURE0);
				}
				LOG("display %dx%d", sw, sh);
			}
		}
		if (surf == EGL_NO_SURFACE) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
		// the newest picture, if there is a new one (else the last one again: the panel's 63.65 Hz)
		int slot = -1;
		{
			std::unique_lock<std::mutex> lk(g_pic_mx);
			g_pic_cv.wait_for(lk, std::chrono::milliseconds(20), [&] { return (g_pic_newest >= 0 && g_pic[g_pic_newest].seq != shown_seq) || g_quit.load(); });
			if (g_pic_newest >= 0 && g_pic[g_pic_newest].seq != shown_seq) { slot = g_pic_newest; g_pic_shown = slot; }
		}
		if (slot >= 0)
		{
			const Picture &p = g_pic[slot];
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, tex_idx);
			if (p.w != tw || p.h != th)
			{
				glDeleteTextures(1, &tex_idx);
				glGenTextures(1, &tex_idx);
				glBindTexture(GL_TEXTURE_2D, tex_idx);
				glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16UI, p.w, p.h);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				tw = p.w; th = p.h;
			}
			glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p.w, p.h, GL_RED_INTEGER, GL_UNSIGNED_SHORT, p.idx.data());
			glActiveTexture(GL_TEXTURE1);
			glBindTexture(GL_TEXTURE_2D, tex_pal);
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 128, GL_RGBA, GL_UNSIGNED_BYTE, p.pal.data());
			glActiveTexture(GL_TEXTURE0);
			shown_seq = p.seq;
			{
				std::lock_guard<std::mutex> g(g_pic_mx);
				g_pic_shown = -1;   // (copied to the GPU: free again)
			}
		}
		// the arcade monitor's 4:3 in the middle (the cabinet's panel is 4:3 itself)
		int vw = sw, vh = sw * 3 / 4;
		if (vh > sh) { vh = sh; vw = sh * 4 / 3; }
		glViewport(0, 0, sw, sh);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		if (tw > 0)
		{
			glViewport((sw - vw) / 2, (sh - vh) / 2, vw, vh);
			glUseProgram(prog);
			glUniform2f(u_size, float(tw), float(th));
			glBindVertexArray(vao);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		}
		eglSwapBuffers(dpy, surf);
	}
	if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
	eglDestroyContext(dpy, ctx);
	eglTerminate(dpy);
}

// ---- the sound: the board's mono at its rate, taken to the device's 48 kHz stereo in AAudio's callback
struct Sound
{
	static constexpr uint32_t kRing = 1 << 16;   // source samples
	std::vector<int16_t> ring = std::vector<int16_t>(kRing);
	std::atomic<uint32_t> head{0}, tail{0};       // (written by the emulation, by the callback)
	std::atomic<double> src_rate{0.0};
	double pos = 0.0;                             // (the callback's) fraction between tail and tail + 1
	AAudioStream *stream = nullptr;
	int out_rate = 48000;

	void push(const int16_t *b, int n, double rate)
	{
		src_rate.store(rate);
		uint32_t h = head.load(std::memory_order_relaxed);
		for (int i = 0; i < n; i++)
		{
			if (h - tail.load(std::memory_order_acquire) >= kRing - 1) break;   // (full: the rest dropped)
			ring[h & (kRing - 1)] = b[i];
			h++;
		}
		head.store(h, std::memory_order_release);
	}
	double queued_seconds() const
	{
		const double r = src_rate.load();
		return r > 0 ? double(head.load() - tail.load()) / r : -1.0;
	}
	static aaudio_data_callback_result_t callback(AAudioStream *, void *user, void *data, int32_t frames)
	{
		auto *s = static_cast<Sound *>(user);
		auto *out = static_cast<int16_t *>(data);
		const double r = s->src_rate.load();
		uint32_t t = s->tail.load(std::memory_order_relaxed);
		const uint32_t h = s->head.load(std::memory_order_acquire);
		const double step = r > 0 ? r / double(s->out_rate) : 0.0;
		for (int32_t i = 0; i < frames; i++)
		{
			int16_t v = 0;
			if (step > 0 && h - t >= 2)
			{
				const double a = s->ring[t & (kRing - 1)], b = s->ring[(t + 1) & (kRing - 1)];
				v = int16_t(a + (b - a) * s->pos);
				s->pos += step;
				while (s->pos >= 1.0 && h - t >= 2) { s->pos -= 1.0; t++; }
			}
			out[2 * i] = out[2 * i + 1] = v;
		}
		s->tail.store(t, std::memory_order_release);
		return AAUDIO_CALLBACK_RESULT_CONTINUE;
	}
	bool open()
	{
		AAudioStreamBuilder *b = nullptr;
		if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
		AAudioStreamBuilder_setSampleRate(b, out_rate);
		AAudioStreamBuilder_setChannelCount(b, 2);
		AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
		AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
		AAudioStreamBuilder_setDataCallback(b, &Sound::callback, this);
		const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream);
		AAudioStreamBuilder_delete(b);
		if (r != AAUDIO_OK) { LOG("sound: %s", AAudio_convertResultToText(r)); stream = nullptr; return false; }
		out_rate = AAudioStream_getSampleRate(stream);
		AAudioStream_requestStart(stream);
		LOG("sound: %d Hz, buffer %d frames", out_rate, AAudioStream_getBufferSizeInFrames(stream));
		return true;
	}
	void close() { if (stream) { AAudioStream_requestStop(stream); AAudioStream_close(stream); stream = nullptr; } }
};
Sound g_sound;

// ---- the cabinet's controls
constexpr uint16_t RAW_START = 0x0020, RAW_SHIFT_UP = 0x0040, RAW_VIEW = 0x0080, RAW_LIVE = 0x0200, RAW_SHIFT_DOWN = 0x4000;
constexpr int PEDAL_REST = 255, PEDAL_DEAD = 6;
std::atomic<int> g_raw_wheel{128}, g_raw_gas{PEDAL_REST}, g_raw_brake{PEDAL_REST}, g_raw_buttons{0};
bool g_cabinet = false;
int g_gas_floor = 96, g_brake_floor = 96;
bool g_floors_changed = false;
std::string g_floors_path;

void cabinet_reader()
{
	const int analog = open("/dev/umidokey3", O_RDONLY), buttons = open("/dev/umidokey", O_RDONLY);
	while (!g_quit.load())
	{
		uint8_t b[8];
		if (read(analog, b, sizeof b) >= 3) { g_raw_brake.store(b[0]); g_raw_gas.store(b[1]); g_raw_wheel.store(b[2]); }
		if (read(buttons, b, sizeof b) >= 2) g_raw_buttons.store(b[0] | b[1] << 8);
		usleep(4000);
	}
	close(analog);
	close(buttons);
}

void start_cabinet()
{
	const int probe = open("/dev/umidokey3", O_RDONLY);
	if (probe < 0) return;
	uint8_t b[8];
	g_cabinet = read(probe, b, sizeof b) >= 3;
	close(probe);
	if (!g_cabinet) return;
	if (FILE *f = std::fopen(g_floors_path.c_str(), "r"))
	{
		if (std::fscanf(f, "%d %d", &g_gas_floor, &g_brake_floor) != 2) g_gas_floor = g_brake_floor = 96;
		std::fclose(f);
	}
	std::thread(cabinet_reader).detach();
	LOG("reading the cabinet's wheel, pedals and buttons");
}

void save_floors()
{
	if (!g_floors_changed) return;
	if (FILE *f = std::fopen(g_floors_path.c_str(), "w")) { std::fprintf(f, "%d %d\n", g_gas_floor, g_brake_floor); std::fclose(f); g_floors_changed = false; }
}

// a pedal's travel (255 at rest, the floor fully pressed) as the game's 0-255; the floor learns the lowest seen
int pedal(int raw, int &floor)
{
	if (raw < floor) { floor = raw; g_floors_changed = true; }
	if (raw >= PEDAL_REST - PEDAL_DEAD) return 0;
	return std::clamp((PEDAL_REST - PEDAL_DEAD - raw) * 255 / std::max(1, PEDAL_REST - PEDAL_DEAD - floor), 0, 255);
}

// the keyboard and game controllers
bool g_keys[AKEYCODE_PROFILE_SWITCH + 1];
float g_stick_x = 0, g_trig_gas = 0, g_trig_brake = 0;

int32_t on_input(android_app *, AInputEvent *e)
{
	if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY)
	{
		const int32_t code = AKeyEvent_getKeyCode(e);
		const bool down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
		if (code == AKEYCODE_VOLUME_UP || code == AKEYCODE_VOLUME_DOWN || code == AKEYCODE_VOLUME_MUTE) return 0;
		if (code == AKEYCODE_BACK && !down) g_quit.store(true);
		if (code >= 0 && code < int32_t(sizeof g_keys)) g_keys[code] = down;
		return 1;
	}
	if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION && (AInputEvent_getSource(e) & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK)
	{
		g_stick_x = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0);
		g_trig_gas = std::max(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0));
		g_trig_brake = std::max(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0));
		return 1;
	}
	return 0;
}

void on_command(android_app *app, int32_t cmd)
{
	switch (cmd)
	{
	case APP_CMD_INIT_WINDOW:
	case APP_CMD_TERM_WINDOW:
	{
		std::lock_guard<std::mutex> g(g_win_mx);
		g_window = cmd == APP_CMD_INIT_WINDOW ? app->window : nullptr;
		g_window_changed.store(true);
		break;
	}
	case APP_CMD_PAUSE: g_paused.store(true); break;
	case APP_CMD_RESUME: g_paused.store(false); break;
	case APP_CMD_DESTROY: g_quit.store(true); break;
	default: break;
	}
}

void read_events(bool block)
{
	int events;
	android_poll_source *src;
	while (ALooper_pollOnce(block ? 50 : 0, nullptr, &events, reinterpret_cast<void **>(&src)) >= 0)
	{
		if (src) src->process(g_app, src);
		if (g_app->destroyRequested) { g_quit.store(true); return; }
		block = false;
	}
}

// the V-Unit's inputs from the cabinet, the controllers and the keyboard
struct Controls
{
	int wheel = 128;          // 0..255, 128 centre (the keyboard's turns and returns)
	int gear = 1;
	bool up_was = false, down_was = false, view_was = false;
	int view_next = 0, view_hold = 0;
	int quit_held = 0, test_held = 0;
	uint16_t prev_buttons = 0;

	void apply(MidVUnit &m, uint16_t dsw)
	{
		MachineInputs &in = m.inputs;
		in = MachineInputs{};
		in.dsw = dsw;
		auto key = [&](int c) { return c >= 0 && c < int(sizeof g_keys) && g_keys[c]; };
		const uint16_t raw = g_cabinet ? uint16_t(g_raw_buttons.load()) : 0;
		bool start = (raw & RAW_START) || key(AKEYCODE_BUTTON_START) || key(AKEYCODE_1) || key(AKEYCODE_ENTER);
		bool coin = (raw & RAW_LIVE) || key(AKEYCODE_BUTTON_SELECT) || key(AKEYCODE_5);
		const bool view = (raw & RAW_VIEW) || key(AKEYCODE_BUTTON_X) || key(AKEYCODE_Q);
		const bool up = (raw & RAW_SHIFT_UP) || key(AKEYCODE_BUTTON_R1) || key(AKEYCODE_A);
		const bool down = (raw & RAW_SHIFT_DOWN) || key(AKEYCODE_BUTTON_L1) || key(AKEYCODE_Z);
		bool test = key(AKEYCODE_F2);
		// START + LIVE held a second: quit; VIEW + LIVE held two: the TEST switch (neither reaches the game meanwhile)
		if ((raw & RAW_START) && (raw & RAW_LIVE)) { start = coin = false; if (++quit_held > 58) g_quit.store(true); } else quit_held = 0;
		if ((raw & RAW_VIEW) && (raw & RAW_LIVE)) { coin = false; if (++test_held > 116) test = true; } else test_held = 0;
		// the wheel: the cabinet's, a stick, or the keyboard's
		int w = 128;
		if (g_cabinet) w = g_raw_wheel.load();
		else if (std::fabs(g_stick_x) > 0.12f) w = int(128.0f + g_stick_x * 127.0f);
		else
		{
			const bool l = key(AKEYCODE_DPAD_LEFT), r = key(AKEYCODE_DPAD_RIGHT);
			if (l != r) wheel = std::clamp(wheel + (r ? 8 : -8), 0, 255);
			else wheel = wheel < 128 ? std::min(128, wheel + 12) : std::max(128, wheel - 12);
			w = wheel;
		}
		in.wheel = uint8_t(0x10 + std::clamp(w, 0, 255) * 0xe0 / 255);
		int gas = 0, brake = 0;
		if (g_cabinet) { gas = pedal(g_raw_gas.load(), g_gas_floor); brake = pedal(g_raw_brake.load(), g_brake_floor); }
		gas = std::max({gas, int(g_trig_gas * 255.0f), key(AKEYCODE_DPAD_UP) || key(AKEYCODE_BUTTON_A) ? 255 : 0});
		brake = std::max({brake, int(g_trig_brake * 255.0f), key(AKEYCODE_DPAD_DOWN) || key(AKEYCODE_BUTTON_B) ? 255 : 0});
		in.accel = uint8_t(gas);
		in.brake = uint8_t(brake);
		// the shifter: the four gears in turn
		if (up && !up_was) gear = std::min(4, gear + 1);
		if (down && !down_was) gear = std::max(1, gear - 1);
		up_was = up; down_was = down;
		in.gear = gear;
		// VIEW: the cabinet's three view buttons in turn, each held a few frames
		if (view && !view_was) { view_hold = 6; view_next = (view_next + 1) % 3; }
		view_was = view;
		if (view_hold > 0)
		{
			view_hold--;
			in.in1 &= uint16_t(~(view_next == 0 ? in1bit::VIEW1 : view_next == 1 ? in1bit::VIEW2 : in1bit::VIEW3));
		}
		if (coin) in.in0 &= uint16_t(~in0bit::COIN1);
		if (start) in.in0 &= uint16_t(~in0bit::START);
		if (test) in.in0 &= uint16_t(~in0bit::TEST);
	}
};

}

void android_main(android_app *app)
{
	g_app = app;
	app->onAppCmd = on_command;
	app->onInputEvent = on_input;
	os::pin_thread_to_core(1);
	const std::string data = app->activity->internalDataPath ? app->activity->internalDataPath : "/data/local/tmp";
	g_floors_path = data + "/pedals.txt";

	// the game: the launch's extra, or the APK's own (assets/game.txt: each game an APK of its own, ports/android/build.sh)
	std::string game = intent_option("game");
	if (game.empty())
		if (AAsset *a = AAssetManager_open(app->activity->assetManager, "game.txt", AASSET_MODE_BUFFER))
		{
			game.assign(static_cast<const char *>(AAsset_getBuffer(a)), size_t(AAsset_getLength(a)));
			while (!game.empty() && (game.back() == '\n' || game.back() == '\r' || game.back() == ' ')) game.pop_back();
			AAsset_close(a);
		}
	if (game.empty()) game = "usa";
	const bool world = game == "world", offroad = game == "offroad";
	const std::string version = world ? "world-2.5" : offroad ? "offroad-1.63" : "4.5";
	const std::string zip = world ? "crusnwld.zip" : offroad ? "offroadc.zip" : "crusnusa.zip";
	LOG("%s: version %s", world ? "Cruis'n World" : offroad ? "Off Road Challenge" : "Cruis'n USA", version.c_str());
	// The ROM set: the launch's extra `rom`, the app's own folder on a memory card or the phone's shared storage
	// (/storage/<volume>/Android/data/<package>/files: no permission needed, and adb can put it there), the app's
	// internal folder - or the APK's own copy (a build with INCLUDE_ROMS=1), copied to the internal folder once.
	std::string rom = intent_option("rom");
	{
		const std::string pkg = [&] { std::string d = data; const size_t e = d.rfind("/files"); d = e == std::string::npos ? d : d.substr(0, e); return d.substr(d.find_last_of('/') + 1); }();
		std::vector<std::string> places;
		if (DIR *st = opendir("/storage"))
		{
			while (dirent *e = readdir(st))
				if (e->d_name[0] != '.' && std::strcmp(e->d_name, "self") != 0)
					places.push_back(std::string("/storage/") + e->d_name + "/Android/data/" + pkg + "/files/" + zip);
			closedir(st);
		}
		places.push_back("/storage/emulated/0/Android/data/" + pkg + "/files/" + zip);
		places.push_back(data + "/roms/" + zip);
		for (const std::string &p : places)
		{
			struct stat st{};
			if (rom.empty() && stat(p.c_str(), &st) == 0) rom = p;
		}
		if (rom.empty() && copy_asset(("roms/" + zip).c_str(), data + "/roms/" + zip)) rom = data + "/roms/" + zip;
		if (rom.empty())
		{
			LOG("no %s: put it in %s (adb push %s %s)", zip.c_str(), places.front().c_str(), zip.c_str(), places.front().c_str());
			rom = data + "/roms/" + zip;
		}
	}
	LOG("ROM set %s", rom.c_str());

	std::thread renderer(render_thread);
	start_cabinet();

	// the recompiled program: a library of the APK (lib/armeabi-v7a, found by its name)
	std::string err;
	if (!recomp_load_module(world ? "libmidv_world.so" : offroad ? "libmidv_offroad.so" : "libmidv_usa.so", err)) { LOG("recompiled program: %s", err.c_str()); g_quit.store(true); }
	auto m = std::make_unique<MidVUnit>();
	if (!g_quit.load() && !m->load_roms(rom, version, err)) { LOG("ROM: %s", err.c_str()); g_quit.store(true); }
	const uint16_t dsw = world ? 0xf9ec : offroad ? 0xfffd : 0xf9bf;   // (config/settings.h dsw_world, dsw_offroad, dsw_usa)
	if (!g_quit.load())
	{
		// as the other game programs (main_win.cpp, main_sdl.cpp): static and strict, the game's own schedule
		const int schedule = offroad ? (m->native_schedule_ready() ? 3 : 0) : (world || m->usa_label("MWAIT0")) ? 3 : 1;
		m->rom_patches.cruise_leg_rate = !world && !offroad;
		m->steady_cadence = schedule;
		m->rom_patches.world_garage_timeout = true;
		m->cpu_debug().jit_enabled = true;
		m->raster_thread = true;
		m->raster_core = 2;
		m->palette_on_display = true;
		m->dcs_thread = 3;
		m->dcs_core = 3;
		m->on_frame_ready = on_frame;
		m->reset();
		// (Off Road Challenge's waits are found by the reset's hooks: its native schedule only now - asked before the
		//  reset, the game ran time-sliced, a fifth slower on the cabinet)
		if (offroad) m->steady_cadence = m->native_schedule_ready() ? 3 : 0;
		LOG("schedule %d", m->steady_cadence);
		m->cpu_debug().jit_static = m->cpu_debug().jit_strict = true;
		if (m->dcs()) m->dcs()->cpu_debug().jit_static = m->dcs()->cpu_debug().jit_strict = true;
		if (!m->load_nvram(data + "/" + version + ".nv")) m->load_default_nvram();
		m->inputs.dsw = dsw;
		// the power-up tests at full speed, no sound, until the attract mode draws (main_win.cpp, boot_to_attract)
		const double t0 = os::seconds();
		int f = 0;
		for (; f < 6000 && !g_quit.load(); f++)
		{
			m->inputs = MachineInputs{};
			m->inputs.dsw = dsw;
			m->run_frame();
			if ((world || f > 400) && m->quads_last_frame > 50) break;
			if (f % 30 == 0) read_events(false);
		}
		LOG("power-up: %d frames in %.1f s", f, os::seconds() - t0);
		m->frame_sync();
		m->on_audio = [](const int16_t *b, int n, double r) { g_sound.push(b, n, r); };
		g_sound.open();
	}

	// The emulation, held to the sound: a frame whenever less than 80 ms of it is queued (the machine's 57.9 Hz on
	// the sound's own clock - the panel's 63.65 Hz shows the newest picture)
	Controls controls;
	// (launch extra autoplay=1, for tests: a coin, START now and then, the throttle down - the game's own course)
	const bool autoplay = intent_option("autoplay") == "1";
	uint64_t played = 0;
	uint64_t frames = 0, slow = 0;
	double stat_t = os::seconds(), stat_emu = 0.0, stat_worst = 0.0;
	while (!g_quit.load())
	{
		read_events(g_paused.load());
		if (g_paused.load()) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
		const double q = g_sound.queued_seconds();
		if (q >= 0.08) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
		controls.apply(*m, dsw);
		if (autoplay)
		{
			const uint64_t f = played++;
			if (f % 600 >= 30 && f % 600 < 40) m->inputs.in0 &= uint16_t(~in0bit::COIN1);
			if (f % 180 >= 100 && f % 180 < 110) m->inputs.in0 &= uint16_t(~in0bit::START);
			if (f > 200) m->inputs.accel = 255;
			if (f > 200) m->inputs.gear = 3;   // (Off Road's manual gearbox: a gear that moves the truck)
		}
		const double t0 = os::seconds();
		m->run_frame();
		const double dt = os::seconds() - t0;
		stat_emu += dt; stat_worst = std::max(stat_worst, dt);
		frames++;
		if (dt > 1.0 / m->refresh_hz()) slow++;
		if (m->cpu_debug().recomp_stopped)
		{
			LOG("the recompiled program has no block for main CPU address %06X: stopped", m->cpu_debug().recomp_stop_pc);
			break;
		}
		if (os::seconds() - stat_t >= 10.0)
		{
			LOG("%llu frames: emulation %.2f ms a frame on average, slowest %.2f ms, %llu over the frame's time; sound queued %.0f ms",
			    (unsigned long long)frames, stat_emu * 1000.0 / double(std::max<uint64_t>(frames, 1)), stat_worst * 1000.0, (unsigned long long)slow, q * 1000.0);
			frames = slow = 0; stat_emu = stat_worst = 0.0; stat_t = os::seconds();
		}
	}
	g_quit.store(true);
	g_sound.close();
	if (m)
	{
		m->frame_sync();
		m->save_nvram(data + "/" + version + ".nv");
	}
	save_floors();
	g_pic_cv.notify_all();
	renderer.join();
	m.reset();
	ANativeActivity_finish(app->activity);
	while (!app->destroyRequested) read_events(true);
}
