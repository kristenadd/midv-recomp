#include <cmath>
// The C library over the game's memory, files, time, coins and settings, and the text the game prints for its operators.
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include "../disk.h"
#include "calls.h"
#include "game.h"
#include "gfx.h"
#include "host.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace game {
// (here, so that the compiler does not join a sine and a cosine into one call that rounds differently)
float sin(float x) { return ::sinf(x); }
float cos(float x) { return ::cosf(x); }
float sinf(float x) { return ::sinf(x); }
float cosf(float x) { return ::cosf(x); }

uint8_t *g_ram = nullptr;
uint32_t g_sp = kStackTop;
Host g_host;

// ---- memory and text ----
P<void> memset(W d, W c, W n) { ::memset(d.p<>(), c.i(), n.u()); return P<void>(d.u()); }
P<void> memcpy(W d, W s, W n) { ::memmove(d.p<>(), s.p<>(), n.u()); return P<void>(d.u()); }
P<void> memmove(W d, W s, W n) { ::memmove(d.p<>(), s.p<>(), n.u()); return P<void>(d.u()); }
int memcmp(W a, W b, W n) { return ::memcmp(a.p<>(), b.p<>(), n.u()); }
P<char> strcpy(W d, W s) { ::memmove(d.p<>(), s.p<>(), ::strlen(s.p<>()) + 1); return P<char>(d.u()); }
P<char> strcat(W d, W s) { ::strcat(d.p<>(), s.p<>()); return P<char>(d.u()); }
P<char> strchr(W s, W c) { const char *q = ::strchr(s.p<>(), c.i() & 0xff); return P<char>(q ? guest(q) : 0u, 0); }
P<char> strrchr(W s, W c) { const char *q = ::strrchr(s.p<>(), c.i() & 0xff); return P<char>(q ? guest(q) : 0u, 0); }
int strcmp(W a, W b) { return ::strcmp(a.p<>(), b.p<>()); }
int strncmp(W a, W b, W n) { return ::strncmp(a.p<>(), b.p<>(), n.u()); }
uint strlen(W s) { return uint(::strlen(s.p<>())); }

void qsort(W base, W n, W size, CodeP less)
{
	const uint32_t z = size.u(), c = n.u();
	std::vector<uint8_t> copy(base.p<uint8_t>(), base.p<uint8_t>() + size_t(z) * c);
	std::vector<uint32_t> at(c);
	for (uint32_t i = 0; i < c; i++) at[i] = i;
	const uint32_t b = base.u();
	std::stable_sort(at.begin(), at.end(), [&](uint32_t i, uint32_t k) { return int((*less)(b + i * z, b + k * z)) < 0; });
	for (uint32_t i = 0; i < c; i++) ::memcpy(base.p<uint8_t>() + i * z, copy.data() + at[i] * z, z);
}

static uint64_t s_seed = 1;
int rand() { s_seed = s_seed * 1103515245 + 12345; return int(s_seed >> 16 & 0x7fff); }
void srand(W seed) { s_seed = seed.u(); }
uint64_t &rand_state() { return s_seed; }

int format(char *out, int size, const char *t, const W *arg, int n)
{
	std::string r; int k = 0;
	while (*t)
	{
		if (*t != '%') { r += *t++; continue; }
		if (t[1] == '%') { r += '%'; t += 2; continue; }
		std::string f = "%"; t++;
		while (*t && ::strchr("-+ #0123456789.*", *t)) { if (*t == '*') { f += std::to_string(k < n ? arg[k++].i() : 0); t++; } else f += *t++; }
		while (*t == 'l' || *t == 'h') t++;
		const char c = *t ? *t++ : 'd'; char b[256];
		const W a = k < n ? arg[k++] : W();
		if (c == 's') { const char *s = a.u() ? a.p<>() : ""; ::snprintf(b, sizeof b, (f + "s").c_str(), s); }
		else if (::strchr("feg", c)) ::snprintf(b, sizeof b, (f + c).c_str(), bits<double>(a.v));
		else ::snprintf(b, sizeof b, (f + c).c_str(), a.i());
		r += b;
	}
	const int m = std::min(int(r.size()), size - 1);
	::memcpy(out, r.data(), size_t(m)); out[m] = 0;
	return m;
}

void message(int kind, int line, W text, const W *arg, int n)
{
	char b[256]; format(b, sizeof b, text.p(), arg, n);
	if (g_host.log) g_host.log(kind >= 2 ? line : -1, b);
}
void text_at(int x, int y, int colour, W text, const W *arg, int n)
{
	char b[256]; format(b, sizeof b, text.p(), arg, n);
	if (g_host.text) g_host.text(x, y, colour, b);
}
void txt_clr_wid(W, W y, W) { if (g_host.text) g_host.text(0, y.i(), 0, nullptr); }
void sst_text2fb(W) { if (g_host.show_text) g_host.show_text(); }
void trap(int) {}

// ---- files: small ones whole in memory, the films and the music from the disk as they are wanted ----
struct Open { cs::Bytes d; cs::Disk::File f; uint32_t at = 0; bool used = false, whole = false, texture = false; };
static Open s_open[32];
static std::string clean(const char *n)
{
	std::string s = n;
	for (char &c : s) if (c == '\\') c = '/';
	const auto k = s.find(':'); if (k != std::string::npos) s = s.substr(k + 1);
	if (s.compare(0, 4, "/d0/") == 0) s = s.substr(4);
	while (!s.empty() && s[0] == '/') s = s.substr(1);
	return s;
}
static int open_file(const char *name)
{
	for (int i = 1; i < 32; i++) if (!s_open[i].used)
	{
		Open &o = s_open[i];
		if (!g_host.disk->find(clean(name), o.f)) { if (g_host.trace) ::fprintf(stderr, "no file %s\n", name); return 0; }
		if (g_host.trace) ::fprintf(stderr, "file %s (%zu)\n", name, size_t(o.f.size));
		{ const size_t l = ::strlen(name); o.texture = l > 4 && !::strcasecmp(name + l - 4, ".fxb"); }
		o.whole = o.f.size <= 2u << 20;                             // (read as one with the first read of it: on the reader's thread, if that asks)
		o.at = 0; o.used = true; return i;
	}
	return 0;
}
static thread_local bool s_reading = false;
static uint32_t read_file(int h, uint8_t *to, uint32_t n)
{
	if (h < 1 || h >= 32) return 0;
	Open &o = s_open[h]; n = std::min<uint32_t>(n, o.f.size - o.at);
	if (o.whole && o.d.size() != o.f.size) { const int64_t t0 = g_host.micros ? g_host.micros() : 0; o.d.resize(o.f.size); g_host.disk->read_at(o.f, 0, o.d.data(), o.f.size); if (s_reading && o.texture) gfx_ahead(o.d.data(), o.d.size()); if (!s_reading) { g_gfx.read_us += g_host.micros() - t0; } }
	if (o.whole) ::memcpy(to, o.d.data() + o.at, n); else n = g_host.disk->read_at(o.f, o.at, to, n);
	o.at += n; return n;
}
static void close_file(int h) { if (h > 0 && h < 32) { s_open[h].used = false; s_open[h].d = {}; s_open[h].f = {}; } }

P<FILE> fopen(W name, W) { return P<FILE>(open_file(name.p())); }
int fread(W to, W size, W n, P<FILE> f) { const uint32_t z = size.u(); return z ? int(read_file(int(f.a), to.p<uint8_t>(), z * n.u()) / z) : 0; }
int fclose(P<FILE> f) { close_file(int(f.a)); return 0; }
int stat(W name, W) { return g_host.disk->exists(clean(name.p())) ? 0 : -1; }

static std::vector<std::string> s_list; static size_t s_next;
undefined8 FUN_8002e1ec(W found)
{
	if (s_next >= s_list.size()) return 1;
	::strcpy(found.p<>(), s_list[s_next++].c_str());
	G(uint, found.u() + 0x50) = found.u();
	return 0;
}
undefined8 FUN_8002e294(W pattern, W, W found)
{
	const std::string p = cs::lower(clean(pattern.p())); const auto k = p.rfind('/'), d = p.rfind('.');
	s_list = g_host.disk->list(k == std::string::npos ? "" : p.substr(0, k), d == std::string::npos ? "" : p.substr(d)); s_next = 0;
	return FUN_8002e1ec(found);
}

// the disk's own calls: a record of 0x74 bytes for each file; a read is over when it returns
constexpr uint32_t kFd = 0x80273400;
static int s_fd[32], s_got[32];
uint fdOpen(W name)
{
	for (int i = 0; i < 32; i++) if (!s_fd[i])
	{
		s_fd[i] = open_file(name.p()); if (!s_fd[i]) return ~0u;
		G(int, kFd + i * 0x74 + 0x64) = 0;
		return uint(i);
	}
	return ~0u;
}
static bool carry_out(int, bool);
void fdSeek(W f, W at, W from)
{
	const int i = f.i(); if (i < 0 || i >= 32 || !s_fd[i]) return;
	carry_out(i, true);
	Open &o = s_open[s_fd[i]]; const int64_t b = from.i() == 1 ? o.at : from.i() == 2 ? int64_t(o.f.size) : 0;
	o.at = uint32_t(std::clamp<int64_t>(b + at.i(), 0, int64_t(o.f.size)));
}
// A read goes to a thread of its own; the game is told when it asks, or with the next tick. In counted time it is carried
// out at that point instead, so that a test always runs the same.
struct Read { bool on = false, queued = false; std::atomic<bool> done{false}; uint32_t to = 0, n = 0, then = 0; };
static Read s_read[32];
static std::mutex s_read_lock; static std::condition_variable s_read_wake, s_read_over; static std::deque<int> s_reads;
static void reader()
{
	s_reading = true; if (g_host.reader_start) g_host.reader_start();
	for (std::unique_lock<std::mutex> l(s_read_lock);;)
	{
		s_read_wake.wait(l, [] { return !s_reads.empty(); }); const int i = s_reads.front(); s_reads.pop_front(); l.unlock();
		s_got[i] = int(read_file(s_fd[i], host(s_read[i].to), s_read[i].n)); l.lock(); s_read[i].done = true; s_read_over.notify_all();
	}
}
static void wait_read(int i) { if (s_read[i].on && s_read[i].queued) { std::unique_lock<std::mutex> l(s_read_lock); s_read_over.wait(l, [&] { return s_read[i].done.load(); }); } }
static bool carry_out(int i, bool wait = false)                      // false: not read yet
{
	if (i < 0 || i >= 32 || !s_read[i].on) return true;
	Read &r = s_read[i]; if (wait) wait_read(i); if (r.queued && !r.done) return false;
	r.on = false; if (!s_fd[i]) return true;
	if (!r.queued) s_got[i] = int(read_file(s_fd[i], host(r.to), r.n));
	if (r.then) { const CodeP fn(r.then); (*fn)(r.to, longlong(s_got[i])); }
	return true;
}
void fdClose(W f) { const int i = f.i(); if (i < 0 || i >= 32) return; wait_read(i); s_read[i].on = false; close_file(s_fd[i]); s_fd[i] = 0; }
undefined8 fdRead(W f, W to, W n, W, W then)
{
	const int i = f.i(); if (i < 0 || i >= 32 || !s_fd[i]) return -1;
	carry_out(i, true); Read &r = s_read[i]; r.to = to.u(); r.n = n.u(); r.then = then.u(); r.done = false; r.on = true; r.queued = g_host.reader;
	if (r.queued)
	{
		static bool started = false; if (!started) { started = true; std::thread(reader).detach(); }
		std::lock_guard<std::mutex> g(s_read_lock); s_reads.push_back(i); s_read_wake.notify_one();
	}
	return 0;
}
undefined8 fdReadReset(W f, W to, W n, W p, W then) { carry_out(f.i(), true); fdSeek(f, 0, 0); return fdRead(f, to, n, p, then); }
int fdStatus(float f, float, int, int)                               // the bytes read; 0: not yet
{
	const int i = bits<int>(f); if (!carry_out(i)) { idle(); if (!carry_out(i)) return 0; }
	return i < 0 || i >= 32 || !s_fd[i] ? -1 : std::max(1, s_got[i]);
}

// ---- time: 75 million counts a second, sixty ticks; what the board did in its interrupts is done in pump() ----
static int s_ipl = 0; static bool s_in = false;
void hold_ticks(bool on) { s_in = on; }
static uint64_t s_ticks = 0, s_fast = 0;
uint prc_set_ipl(W level) { const int o = s_ipl; s_ipl = level.i(); return uint(o); }
static uint64_t now() { return g_host.micros(); }
// (for tests: keeps the player's car on the road by the wheel, so that races are finished)
static void test_drive()
{
	const int car = G(int, k_driver); static float was[3]; static float wheel = 0;
	if (!car || G(int, k_Game) != 12 || !G(int, car + 0x1c8) || !G(int, car + 0x1d0)) return;
	const uint32_t sp = g_sp; g_sp -= 0x400; const uint32_t t = g_sp + 0x100;
	GetNearestNP(P<float>(t, 0), car); GetForwardVector(P<float>(t + 16, 0), car, 1);
	const float *at = &G(float, car + 0x1e4), *np = &G(float, t), *fw = &G(float, t + 16);
	const float vx = at[0] - was[0], vz = at[2] - was[2], v = std::sqrt(vx * vx + vz * vz), f = std::sqrt(fw[0] * fw[0] + fw[2] * fw[2]);
	if (v > 0.01f && v < 50 && f > 0)
	{
		const float fx = fw[0] / f, fz = fw[2] / f, side = (at[0] - np[0]) * fz - (at[2] - np[2]) * fx, turn = (vx * fz - vz * fx) / v;
		wheel = std::clamp(-(turn * 250 + std::clamp(side * 1.5f, -60.0f, 60.0f)), -100.0f, 100.0f) * float(g_host.drive);
		static int n = 0; if (g_host.trace && ++n % 30 == 0) std::printf("drive side %.1f turn %.2f v %.2f wheel %.0f  at %.0f %.0f %.0f\n", side, turn, v, wheel, at[0], at[1], at[2]);
	}
	for (int i = 0; i < 3; i++) was[i] = at[i];
	G(int8_t, 0x804919c8) = int8_t(wheel); G(uint8_t, 0x804919c9) = 100; G(uint8_t, 0x804919ca) = 0; g_sp = sp;
}
void pump()
{
	if (s_in || s_ipl) return;
	s_in = true;
	const uint64_t t = now();
	uint64_t due = t * 60 / 1000000;
	if (due > s_ticks + 8) s_ticks = due - 8;                          // (the program stood still)
	while (s_ticks < due)
	{
		s_ticks++;
		snd_poll(); for (int i = 0; i < 32; i++) carry_out(i);
		if (g_host.input) g_host.input(); if (g_host.drive) test_drive();
		G(int, k___real_eer_rtc) = G(int, k___real_eer_rtc) + 1;
		FUN_80063308();                                                // the picture's own interrupt: count, read the controls
		for (; s_fast * 15 < s_ticks * 62; s_fast++) DoFeedback(G(float, 0x80706154));
		FUN_800625f4();                                                // the cars' models, 60 times a second
		if (G(int, k_movie_on) != 0 && s_ticks % 4 == 0) FUN_800633d0();
	}
	s_in = false;
}
uint prc_get_count() { pump(); return uint(now() * 75); }
uint prc_get_count_raw() { return uint(now() * 75); }
void prc_delay(W ticks)
{
	const uint64_t end = now() + uint64_t(std::max(1, ticks.i())) * 1000000 / 60;
	while (now() < end) { idle(); }
}
int test_track() { return g_host.track; }
bool on_road() { const int s = G(int, k_Game); return s == 0 || (s >= 7 && s <= 13) || s == 15; }
static bool twice() { return G(int, k_last_frame_ctr) < 2 && on_road(); }
float keep(float k) { return twice() && k > 0 ? std::sqrt(k) : k; }
float take(float k) { return twice() ? 1.0f - std::sqrt(1.0f - k) : k; }
float part(float d) { return twice() ? d * 0.5f : d; }
int board_step() { return twice() ? G(int, k___real_eer_rtc) & 1 : 1; }
void idle() { pump(); if (g_host.idle) g_host.idle(); }

// ---- controls ----
uint ctl_read_sw(W) { return g_host.switches; }
uint ctl_read_debug(W) { return g_host.debug_switches; }
uint ctl_mod_latch(W v)
{
	const uint32_t x = v.u();
	if (int32_t(x) < 0) g_host.lamps &= x; else g_host.lamps |= x;
	return g_host.lamps;
}
void SetForce(W f)                                                 // (248 times a second, by DoFeedback)
{
	g_host.force = f.i(); g_host.force_low = std::min(g_host.force_low, g_host.force); g_host.force_high = std::max(g_host.force_high, g_host.force);
	static int was = 0; const int left = G(int, 0x803d8e0c); if (left > 0 && left >= was) g_host.bumps++;   // (a jolt counts down by one a call: this is a new one)
	was = left;
}
void ControlInit()
{
	ResetFeedback();
	CenterWheel(1);
	G(float, 0x803d8ca0) = float(int(eer_gets(0x3b)));
	G(float, 0x803d8ca4) = float(int(eer_gets(0x3e)));
	G(float, 0x803d8ca8) = (G(float, 0x803d8ca4) - G(float, 0x803d8ca0)) / 2.0f;
	G(float, 0x803d8c94) = float(int(eer_gets(0x3d) + 5));
	G(float, 0x803d8c98) = float(int(eer_gets(0x40) - 5));
	G(float, 0x803d8c9c) = G(float, 0x803d8c98) - G(float, 0x803d8c94);
	G(float, 0x803d8c88) = float(int(eer_gets(0x3c) + 5));
	G(float, 0x803d8c8c) = float(int(eer_gets(0x3f) - 5));
	G(float, 0x803d8c90) = G(float, 0x803d8c8c) - G(float, 0x803d8c88);
	ctl_mod_latch(0xfffffff0);
	G(undefined4, 0x803d8d3c) = 0;
	G(undefined4, 0x803d8d40) = 0;
}
void StartMovie(P<char> name) { InitMovie(name); }
void PhoenixInit() {}

// ---- what is kept: the settings, the counts and the best times, as they lay in the board's memory ----
constexpr uint32_t kKept = 0x80485978, kKeptEnd = 0x80486580;
static const uint8_t kFactory[] = {                                    // (after the factory's settings and a calibration)
	0xe6,0xb0,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x40,4,4,0,0,0,0,0,0xa0,5,0x13,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x20,0x11,0x10,0,0xff,0xf7,7,0,0x3b,0xee,0x72,0x15,0,0,0,0,6 };
static bool s_dirty = false;
void FUN_8007b42c(W, W) { s_dirty = true; }
void cn_click_counter(W) {}
void aud_dyn_adjvol(W which)                                         // the volume buttons: 56 steps, repeated while one is held
{
	static uint64_t next = 0; static bool held = false; const uint32_t b = g_host.switches & 0x18000000;
	if (!b) { held = false; return; }
	const uint64_t t = g_host.micros(); if (held && t < next) return;
	next = t + (held ? 70000 : 250000); held = true;
	const uint32_t v = uint32_t(eer_gets(0)); int part = which.i() ? int(v >> 8 & 255) : int(v & 255);
	int step = (part * 56 + 55) / 255; if (b & 0x08000000) step--; if (b & 0x10000000) step++;
	part = std::clamp(step * 255 / 56, 0, 255); eer_puts(0, which.i() ? uint32_t(part) << 8 | (v & 255) : (v & 0xff00) | uint32_t(part));
}
bool kept_dirty() { const bool d = s_dirty; s_dirty = false; return d; }
void kept(cs::Bytes &out) { out.assign(host(kKept), host(kKept) + (kKeptEnd - kKept)); }
void eer_init(const cs::Bytes *saved)
{
	::memset(host(kKept), 0, kKeptEnd - kKept);
	if (saved && saved->size() == kKeptEnd - kKept) { ::memcpy(host(kKept), saved->data(), saved->size()); return; }
	::memcpy(host(kKept), kFactory, sizeof kFactory);
}
void operator_settings(int free_play, int difficulty)
{
	// (as the board's own settings screen writes them, and what the game reads from them when it starts)
	const bool runs = G(uint8_t, 0x8048658c) != 0;
	if (free_play >= 0)
	{
		const uint32_t v = (uint32_t(eer_gets(0x14)) & ~1u) | uint32_t(free_play != 0);
		if (v != uint32_t(eer_gets(0x14))) eer_puts(0x14, v);
		if (runs) { G(uint, 0x80486584) = v; G(uint, k_coin_options) = v; G(uint, 0x803b5110) = cn_credits(); G(int, 0x803b5114) = cn_discount(); update_coins(0); }
	}
	if (difficulty >= 1 && difficulty <= 6)
	{
		const uint32_t v = (uint32_t(eer_gets(0x16)) & ~7u) | uint32_t(difficulty - 1);
		if (v != uint32_t(eer_gets(0x16))) eer_puts(0x16, v);
		G(uint, k_game_options) = v; G(uint, k_difficulty_level) = v & 7;
	}
	if (!runs) cn_init();                                              // (the coins' part: the board's start-up did it, before the game)
}
void coin(int slot) { G(uint8_t, 0x80486590 + slot) = uint8_t(G(uint8_t, 0x80486590 + slot) + 1); }

int get_lap_count(W track) { return G(int, 0x800e2de8 + track.i() * 0x14); }
uint GetPICDateTime(W) { return 0; }

bool load_program()                                                // the game's own disk has it: the data is what we need
{
	cs::Bytes b; if (!g_host.disk->read("CODE/vmunix", b) || b.size() < 52 || ::memcmp(b.data(), "\177ELF", 4)) return false;
	const uint8_t *p = b.data(); const uint32_t at = cs::rd32(p + 28), size = p[42] | p[43] << 8, n = p[44] | p[45] << 8;
	for (uint32_t i = 0; i < n; i++)
	{
		const uint8_t *h = p + at + i * size; if (cs::rd32(h) != 1) continue;
		const uint32_t from = cs::rd32(h + 4), to = cs::rd32(h + 8) & 0x7fffff, len = cs::rd32(h + 16);
		if (size_t(from) + len > b.size() || to + len > kRamSize) return false;
		::memcpy(g_ram + to, p + from, len);
	}
	// the "th" beside the position (HudTex): the board draws 16 dots of its 18 and so cuts the right edge of the h off
	if (G(int16_t, 0x800e86f0 + 12) == 16) G(int16_t, 0x800e86f0 + 12) = 18;
	return true;
}

// ---- calls through a pointer ----
const Entry *find(uint32_t a)
{
	int lo = 0, hi = kEntryCount - 1;
	while (lo <= hi) { const int m = (lo + hi) / 2; if (kEntries[m].address == a) return &kEntries[m]; if (kEntries[m].address < a) lo = m + 1; else hi = m - 1; }
	return nullptr;
}
const Entry *find(const char *n) { for (int i = 0; i < kEntryCount; i++) if (!::strcmp(kEntries[i].name, n)) return &kEntries[i]; return nullptr; }
uint64_t call(uint32_t a, const Args &x)
{
	const Entry *e = find(a);
	if (!e) { ::fprintf(stderr, "call of %08x: not ported\n", a); return 0; }
	return e->fn(x);
}

// ---- the link between cabinets: there is one cabinet ----
int NetActive() { return 0; }
undefined4 NetBase() { return 0; }
void ClearRaceTime() { G(int, 0x80701da8) = 0; G(int, 0x80485204) = 0; G(int, 0x80485208) = 0; }
void StartRaceTime()
{
	G(uint, 0x80746518) = prc_get_count() - uint((float(G(int, 0x80701d84)) - 180.0f) / 60.0f * 750000.0f);
	ClearRaceTime();
}
void UpdateRaceTime1()
{
	if ((G(int, k_Game) == 0xd && *P<float>(G(uint, k_driver) + 0x404, 0) == 0.0f) || G(uint, k_Game) <= 0xb) return;
	const uint t = uint(float(prc_get_count() - G(uint, 0x80746518)) / 750000.0f);
	if (t < G(uint, 0x80485208)) G(int, 0x80485204) = G(int, 0x80485204) + 0x165e;
	G(uint, 0x80701da8) = G(uint, 0x80485204) + t;
	G(uint, 0x80485208) = t;
}
static int s_dts;
int NetSyncDTS(int v) { if (v >= 0) s_dts = v; return s_dts; }

}   // namespace game
