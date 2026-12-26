#include "dcs.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cs {
namespace {
int16_t sat(int v) { return int16_t(std::clamp(v, -32768, 32767)); }
int16_t high(int64_t m) { return int16_t(m >> 16); }
// a product added to `m`, rounded as the board's chip rounds
inline int16_t rounded(int64_t m, int32_t p) { m += int64_t(p) + 0x8000; if ((p & 0xffff) == 0x8000) m &= ~int64_t(0x10000); return int16_t(m >> 16); }
int reversed(int v, int bits) { int r = 0; for (int i = 0; i < bits; i++) r |= (v >> i & 1) << (bits - 1 - i); return r; }
uint8_t s_rev7[128];
uint16_t bit_of(int v) { return uint16_t(0x100 << v); }
}

Dcs::Dcs() : ram(kWords)
{
	for (int i = 0; i < 128; i++) s_rev7[i] = uint8_t(reversed(i, 7));
	for (Voice &v : m_v) { std::fill(v.owned, v.owned + kVoices, -1); std::memset(v.bands, 0x7f, sizeof v.bands); std::memset(v.adapt, 0, sizeof v.adapt); std::memset(v.type, 0, sizeof v.type); }
}

void Dcs::tables(const uint8_t *p, size_t n) { for (size_t i = 0; i + 1 < n && i / 2 < 0x3000; i += 2) m_tab[i / 2] = uint16_t(p[i] << 8 | p[i + 1]); m_master = uint8_t(tab(0x121f)); }

// ---- voices ---------------------------------------------------------------------------------------------------------------

void Dcs::clear_levels(int by) { for (auto &l : m_level) { l[by].now = 0; l[by].frames = 0; } }

void Dcs::kill(int n)
{
	Voice &v = m_v[n];
	if (v.playing) { v.playing = false; clear_levels(n); }
	v.loops.clear(); v.program = 0; v.volume = 0xff; v.pan = 0x7f; v.pan_now = 0x7f; v.priority = 0x7f; v.active = false; v.age = 0;
}

void Dcs::drop(int n) { for (int &t : m_v[n].owned) if (t >= 0) { m_v[t].active = false; kill(t); t = -1; } }

void Dcs::reset()
{
	for (Voice &v : m_v)
	{
		v.active = v.ended = v.playing = false; v.program = 0; v.priority = 0x7f; v.age = 0; v.volume = 0xff; v.pan = v.pan_to = 0x7f;
		v.pan_now = 0x7f; v.pan_step = 0; v.pan_frames = -1; v.loops.clear(); std::fill(v.owned, v.owned + kVoices, -1);
	}
	m_reserved = 0; for (Later &l : m_later) l.type = 0, l.now = false;
	for (auto &a : m_level) for (Level &l : a) l.now = 0, l.frames = 0;
}

void Dcs::stop(uint16_t mask) { for (int i = 0; i < kVoices; i++) if (mask & bit_of(i)) { kill(i); if (m_v[i].owned[0] >= 0) drop(i); } }
void Dcs::reserve(uint16_t mask) { m_reserved = mask; }
void Dcs::volume(uint16_t mask, int v) { for (int i = 0; i < kVoices; i++) if (mask & bit_of(i)) m_v[i].volume = v & 0xff; }
void Dcs::pan(uint16_t mask, int p) { for (int i = 0; i < kVoices; i++) if (mask & bit_of(i)) { m_v[i].pan = p & 0xff; m_v[i].pan_now = p & 0xff; } }
void Dcs::priority(uint16_t mask, int p) { for (int i = 0; i < kVoices; i++) if (mask & bit_of(i)) m_v[i].priority = p & 0xff; }
uint16_t Dcs::in_use() const { uint16_t m = 0; for (int i = 0; i < kVoices; i++) if (m_v[i].active) m |= bit_of(i); return m; }

// flags: bit 15: the voice in bits 7-9, 14: only over what matters less, 13: not over the same priority; bits 0-6 the priority
int Dcs::allocate(int count, int flags, int volume, int pan, uint16_t &taken)
{
	const int prio = flags & 0x7f; const bool strict = flags & 0x2000; bool pick[kVoices] = {}; int first = -1; taken = 0;
	if (flags & 0x8000)
	{
		first = flags >> 7 & 7; if (first >= kVoices) return -1;
		if (flags & 0x4000)
		{
			int least = m_v[first].priority;
			for (int k = 0; k < count; k++) least = std::max(least, m_v[(first + k) % kVoices].priority);
			if (strict ? prio >= least : prio > least) return -1;
		}
		for (int k = 0; k < count; k++) pick[(first + k) % kVoices] = true;
	}
	else
	{
		int free = kVoices, left = count; auto kept = [&](int i) { return (m_reserved & bit_of(i)) != 0; };
		for (int i = 0; i < kVoices; i++) if (kept(i)) free--;
		if (count > free) return -1;
		for (int i = 0; i < kVoices && left; i++) if (!kept(i) && !m_v[i].active) { pick[i] = true; left--; }
		while (left)                                               // take the least important, the oldest of these
		{
			int most = 0, at = 0, same = 0;
			for (int i = 0; i < kVoices; i++)
			{
				if (kept(i) || !m_v[i].active || pick[i] || m_v[i].priority < most) continue;
				same = m_v[i].priority == most ? same + 1 : 0; most = m_v[i].priority; at = i;
			}
			if (strict ? prio >= m_v[at].priority : prio > m_v[at].priority) return -1;
			if (same)
			{
				uint32_t age = 0; at = 0;
				for (int i = 0; i < kVoices; i++) if (!kept(i) && m_v[i].priority == most && !pick[i] && m_v[i].age >= age) { age = m_v[i].age; at = i; }
			}
			if (pick[at]) return -1;
			pick[at] = true; left--;
		}
		for (int i = kVoices - 1; i >= 0; i--) if (pick[i]) first = i;
		if (first < 0) return -1;
	}
	Voice &v = m_v[first]; std::fill(v.owned, v.owned + kVoices, -1); int n = 0;
	for (int k = 0; k < kVoices; k++) if (pick[(first + k) % kVoices]) v.owned[n++] = (first + k) % kVoices;
	for (int i = 0; i < kVoices; i++) if (pick[i])
	{
		m_v[i].volume = volume; m_v[i].priority = prio; m_v[i].age = 0; m_v[i].pan = pan; m_v[i].pan_now = pan; m_v[i].active = true; taken |= bit_of(i);
	}
	return first;
}

void Dcs::begin(int n, uint32_t at)
{
	Voice &v = m_v[n]; v.waited = 0; v.loops.clear(); v.program = at; v.playing = false; m_done &= uint8_t(~(1 << n)); clear_levels(n);
}

uint16_t Dcs::play(int n, int volume, int pan, int priority)
{
	if (n < 0 || n > 0xfff) return 0;
	if (!n) { reset(); return 0; }
	const uint32_t e = uint32_t(n) * 4; if (byte(e + 1) == 0xff) return 0;
	uint32_t a = uint32_t(byte(e + 1)) << 16 | uint32_t(word(e + 2)); uint16_t taken = 0;
	const int type = byte(a++);
	if (type == 1) { const int count = byte(a++), v = allocate(count, priority, volume, pan, taken); if (v >= 0) begin(v, a); return taken; }
	const int i = byte(a++) & 7;                                   // one that waits until a program starts it
	m_later[i] = {volume, pan, priority, type, a + (uint32_t(byte(a)) << 16 | uint32_t(word(a + 1))), false};
	return 0;
}

// a voice's program, up to its next wait
void Dcs::run(int n)
{
	Voice &v = m_v[n]; if (!v.program) return;
	v.active = true; uint32_t a = v.program;
	auto read8 = [&] { return int(byte(a++)); };
	auto read16 = [&] { const int w = word(a); a += 2; return w; };
	auto target = [&] { const int k = read8(); return std::max(0, v.owned[k % kVoices]); };
	for (int guard = 0; guard < 10000; guard++)
	{
		const int wait = read16();
		if (wait == 0xffff || wait != v.waited) { v.program = a - 2; return; }
		v.waited = 0;
		const int op = read8();
		switch (op)
		{
		case 0: v.program = 0; v.playing = false; v.loops.clear(); clear_levels(n); drop(n); v.program = 0; return;
		case 1:
		{
			const int t = target(); const uint32_t here = a; const uint32_t off = uint32_t(read8()) << 16; const uint32_t s = here + (off | uint32_t(read16()));
			Voice &w = m_v[t]; w.frames = w.frames_all = word(s); w.header = s + 2; w.start = s + 18; w.playing = w.fresh = true; w.repeat = read8();
			if (w.owner >= 0 && w.owner != n) { m_level[t][w.owner].now = 0; m_level[t][w.owner].frames = 0; }
			w.owner = n; break;
		}
		case 2:
		{
			const int t = target(); Voice &w = m_v[t]; if (w.playing) { w.playing = false; clear_levels(t); }
			const uint32_t keep = v.program; w.loops.clear(); w.program = 0; w.volume = 0xff; w.pan = 0x7f; w.pan_now = 0x7f; w.priority = 0x7f; w.active = false; w.age = 0;
			(void)keep; if (!v.program) return;
			break;
		}
		case 3: m_queue.push_back(read16()); break;
		case 4: read8(); break;                                    // (a word for the game: it has no use for one)
		case 5: { Later &l = m_later[read8() & 7]; if (l.type) { l.type = 0; l.now = true; } break; }
		case 6: a += 2; break;
		case 7: case 8: case 9: case 10: case 11: case 12:
		{
			const int how = (op - 7) % 3, t = target(), by = int16_t(uint16_t(read8() << 8)) >> 2, frames = op >= 10 ? read16() : 0;
			Level &l = m_level[t][n]; l.frames = int16_t(frames); int to = by, d = by;
			if (how == 0) d = to - l.now; else { if (how == 2) d = -by; to = std::clamp(l.now + d, -0x1fff, 0x1fff); }
			l.to = int16_t(to); if (!frames) l.now = int16_t(to); else l.step = int16_t((d < 0 ? -1 : 1) * (std::abs(d) / frames));
			break;
		}
		case 14: { Loop l; l.count = read8(); l.at = a; v.loops.push_back(l); break; }
		case 15:
			if (v.loops.empty()) break;
			if (v.loops.back().count == 1) v.loops.pop_back(); else { if (v.loops.back().count) v.loops.back().count--; a = v.loops.back().at; }
			break;
		case 16: case 17: case 18:
		{
			Voice &w = m_v[target()]; int p = read8(); const int frames = op > 16 ? read16() : 0;
			if (op > 16)
			{
				w.pan_frames = int16_t(frames); const int d = op == 18 ? -p : p; const int to = std::clamp(w.pan + d, 0, 0xff); w.pan_to = to;
				if (to != w.pan && frames) { w.pan_step = double(d) / frames; break; }
				p = to;
			}
			w.pan = w.pan_to = p; w.pan_now = p; w.pan_step = 0; w.pan_frames = -1; break;
		}
		case 19: case 20:                                          // the others softer, and back
		{
			const int by = int16_t(uint16_t(read8() << 8)) >> 2, frames = op == 20 ? read16() : 0;
			for (int t = 0; t < kVoices; t++)
			{
				if (std::find(v.owned, v.owned + kVoices, t) != v.owned + kVoices) continue;
				Level &l = m_level[t][n]; l.frames = int16_t(frames);
				if (op == 19) { l.now = l.to = int16_t(std::clamp(l.now - by, -0x1fff, 0x1fff)); continue; }
				l.to = int16_t(std::clamp(l.now + by, -0x1fff, 0x1fff)); if (frames) l.step = int16_t((by < 0 ? -1 : 1) * (std::abs(by) / frames));
			}
			break;
		}
		default: break;
		}
	}
	v.program = 0;
}

// ---- streams: 256 numbers of a spectrum a frame, in 16 bands, each with its own size of number ----------------------------------

uint32_t Dcs::peek(uint64_t bit) const
{
	const uint32_t w = uint32_t(bit >> 4);
	const uint64_t x = uint64_t(ram[w & (kWords - 1)]) << 32 | uint64_t(ram[(w + 1) & (kWords - 1)]) << 16 | ram[(w + 2) & (kWords - 1)];
	return uint32_t(x >> (16 - (bit & 15)));
}

void Dcs::prepare(int n)
{
	Voice &v = m_v[n]; v.fresh = false; v.bit = uint64_t(v.start) * 8;
	for (int i = 0; i < 16; i++) v.bands[i] = byte((v.header & ~1u) + uint32_t(i));
	for (v.band_count = 0; v.band_count < 16 && (v.bands[v.band_count] & 0x7f) != 0x7f; v.band_count++) {}
	std::memset(v.adapt, 0, sizeof v.adapt); std::memset(v.type, 0, sizeof v.type);
}

void Dcs::decode(int n)
{
	Voice &v = m_v[n]; const bool coded = v.bands[0] & 0x80; uint64_t at = v.bit;
	const uint32_t left = uint32_t(tab(0x1600 + v.pan)), right = uint32_t(tab(0x1600 + std::max(0, 0xfe - v.pan)));
	const uint32_t gain_r = (left * v.gain * 2 >> 16) & 0xffff, gain_l = (right * v.gain * 2 >> 16) & 0xffff;
	const int curve_at = (v.bands[1] | v.bands[2]) & 0x80 ? 0x1130 : 0x1100; int base[3];
	for (int k = 0; k < 3; k++) base[k] = uint16_t(v.adapt[k] + tab(curve_at + (v.type[k] & 15))) >> 1;
	for (int b = 0; b < v.band_count; b++)
	{
		int node = 0x11ac, e = tab(node);
		do { const int bit = int(peek(at++) >> 31); node += bit ? e : 1; e = tab(node & 0x37ff); } while (e < 0x8000);
		e &= 0xff; v.type[b] += e > 0x1e ? e - 0x2e : e - 0xf;
	}
	int put = 1; const int old_r = m_r[1], old_l = m_l[1];
	for (int b = 0; b < v.band_count; b++)
	{
		int range = v.bands[b] & 0x7f, count = tab(0x1140 + b), step = 1, bits = v.type[b];
		if (range >> 6) step = 2, count >>= 1;
		if (!bits) { put += count; continue; }
		if (coded)
		{
			if (b < 3) range += base[b];
			const int w = tab((b < 3 ? 0x1150 : b < 6 ? 0x1160 : 0x1170) + (bits & 15)); bits = w >> 8; range += w & 0xff;
		}
		const int scale = tab(0x11f0 + (range & 3)) >> (15 - (range >> 2 & 15));
		int16_t x[40] = {}; bool bad = false;
		if (bits <= 6)
		{
			const int most = tab(0x11e9 + std::max(bits, 0)), half = bits > 0 ? 1 << (bits - 1) : 0, codes = tab(0x1191 + std::max(bits, 0));
			for (int i = 0; i < count; i++)
			{
				const int w = tab((codes + int(peek(at) >> 16 >> (16 - most))) & 0x37ff); at += uint32_t(w >> 8);
				if (w & 0x80) { if (++i >= count) bad = true; } else x[i] = int16_t((w & 0xff) - half);
			}
		}
		else for (int i = 0; i < count; i++) { x[i] = int16_t(int32_t(peek(at)) >> (32 - std::min(bits, 16))); at += uint32_t(bits); }
		if (bad) { v.ended = true; std::memset(x, 0, sizeof x); }
		for (int i = 0; i < count && put < 0x140; i++, put += step)
		{
			const int32_t p = x[i] * scale;
			auto add = [&](int16_t &d, uint32_t g) { d = high((int64_t(d) << 16 | uint16_t(p)) + int64_t(int16_t(p)) * g); };
			add(m_r[put], gain_r); add(m_l[put], gain_l);
		}
	}
	// the first number is the constant part
	auto constant = [](int16_t *d, int old) { const int now = d[1]; d[1] = int16_t(old); d[0] = sat(sat(now - old) + d[0]); };
	constant(m_r, old_r); constant(m_l, old_l);
	v.bit = at;
	if (--v.frames) return;
	v.frames = v.frames_all; v.fresh = true;
	if (v.repeat && --v.repeat == 0) { v.playing = false; v.owner = -1; }
}

// ---- the spectrum to samples ----------------------------------------------------------------------------------------------------

void Dcs::transform(int16_t *d)
{
	auto neg = [](int x) { return int16_t(-x); };
	const uint16_t *co = &m_tab[0x1080 - 0x800], *si = &m_tab[0x1000 - 0x800];
	d[0x80] = neg(d[0x80]); d[0x81] = neg(sat(-d[0x81]));
	for (int k = 0; k < 0x40; k++)
	{
		int16_t *a = d + 2 * k, *b = d + 0x100 - 2 * k;
		const int x = a[0], y = b[0]; a[0] = neg(sat(x + y)); b[0] = neg(sat(x - y));
		const int z = a[1], w = b[1]; b[1] = neg(sat(z + w)); a[1] = neg(sat(z - w));
	}
	for (int k = 0; k < 0x40; k++)
	{
		const int at = reversed(0x42 + 0x80 * k, 14) - 0x1080; const int c = int16_t(co[at]), s = int16_t(si[at]);
		int16_t *a = d + 2 * k, *b = d + 0x100 - 2 * k; const int p = b[1], q = b[0], x = a[0], y = a[1];
		const int r = rounded(int64_t(p * s * 2), -(q * c * 2)), i = rounded(int64_t(int32_t(uint32_t(p * c) << 1)), int32_t(uint32_t(q * s) << 1));
		a[1] = sat(r + y); b[1] = sat(r - y); a[0] = sat(i + x); b[0] = sat(x - i);
	}
	for (int k = 0; k < 0x40; k++)
	{
		int16_t *a = d + 2 * k, *b = a + 0x80;
		for (int j = 0; j < 2; j++) { const int x = a[j], y = b[j]; a[j] = sat(x + y); b[j] = sat(x - y); }
	}
	for (int groups = 2, size = 0x20; size; groups <<= 1, size >>= 1)
		for (int g = 0; g < groups; g++)
		{
			const int c = int16_t(co[g]), s = int16_t(si[g]); int16_t *a = d + g * size * 4, *b = a + size * 2;
			for (int k = 0; k < size; k++, a += 2, b += 2)
			{
				const int p = b[0], q = b[1], x = a[0], y = a[1];
				const int r = rounded(int64_t(p) * c * 2, -(q * s * 2)), i = rounded(int64_t(q) * c * 2, p * s * 2);
				a[0] = sat(x - r); b[0] = sat(r + x); a[1] = sat(y - i); b[1] = sat(i + y);
			}
		}
	for (int k = 0; k < 0x100; k++) d[k] = high(std::clamp<int64_t>(int64_t(d[k]) * m_after * 2, INT32_MIN, INT32_MAX));
}

// 256 samples of which the first 16 are blended with the last 16 of the frame before
void Dcs::window(const int16_t *d, int16_t *tail, int16_t *out)
{
	int16_t s[256]; const uint16_t *w = &m_tab[0x11f4 - 0x800];
	for (int k = 0; k < 128; k++) s[2 * k] = d[2 * s_rev7[k]], s[2 * k + 1] = d[2 * s_rev7[k] + 1];
	for (int k = 0; k < 16; k++) s[k] = high(int64_t(s[k]) * w[k] * 2 + int64_t(tail[k]) * w[15 - k] * 2 + 0x8000);
	std::memcpy(tail, s + 240, 32);
	for (int k = 0; k < kFrames; k++) out[2 * k] = sat(s[k] + out[2 * k]);
}

// ---- engines ----------------------------------------------------------------------------------------------------------------------

void Dcs::engine(int n, int rpm, int vol, int pan)
{
	const int last = n == 0 ? 2 : n;
	for (int k = n; k <= last && k < kEngines; k++)
	{
		Engine &e = m_engine[k];
		if (!vol) { e = Engine{}; continue; }
		const uint16_t *t = &ram[0x2000 + 4 * std::min(k, 3)];
		if (!e.on) { e.start = e.at = uint32_t(t[1]) * 0x400 + t[0]; e.end = uint32_t(t[3]) * 0x400 + t[2]; e.on = true; }
		e.rpm = rpm & 0xff; e.volume = vol & 0xff; e.pan = pan & 0xff;
	}
}

void Dcs::engines()
{
	for (int k = 0; k < kEngines; k++)
	{
		Engine &e = m_engine[k]; if (!e.volume) continue;
		int rate, amp = 0x7fff;                                    // the player's three loops blend over the revs
		auto fade = [&](int from) { const int c = int16_t(tab(0x1000 + ((reversed((from + e.rpm * 0x80) & 0x3fff, 14)) & 0xfff))); return int(high(std::min<int64_t>(int64_t(c) * c * 2, INT32_MAX))); };
		if (k == 0) { rate = 2 * e.rpm + 1; if (e.rpm > 0x3f) amp = fade(2); }
		else if (k == 1) { rate = 2 * e.rpm - 0x7f; amp = fade(0x42); }
		else if (k == 2) { rate = 2 * e.rpm - 0xff; if (e.rpm < 0xc0) amp = fade(2); }
		else rate = e.rpm;
		if (rate < 0 || rate > 0xff) continue;
		const int to_r = tab(0x1600 + e.pan), to_l = tab(0x1600 + std::max(0, 0xfe - e.pan));
		const uint32_t g = (uint32_t(e.volume << 7) * m_master_gain * 2) >> 16; const int step = (rate & 0x7f) + 0x7f, whole = rate >> 7 ? 0x7f : 0xff;
		for (int i = 0; i < kFrames; i += 2)
		{
			const int raw = int16_t(ram[e.at & (kWords - 1)]);
			for (m_phase += step; m_phase >= whole; m_phase -= whole) if (++e.at == e.end) e.at = e.start;
			const int s = high(int64_t(raw) * g * 2);
			const int r = high(int64_t(high(int64_t(s) * to_r * 2)) * amp * 2), l = high(int64_t(high(int64_t(s) * to_l * 2)) * amp * 2);
			int16_t *o = m_aux + 2 * i; o[0] = int16_t(o[0] + r); o[1] = int16_t(o[1] + l); o[2] = int16_t(o[2] + r); o[3] = int16_t(o[3] + l);
		}
	}
}

// ---- a frame ----------------------------------------------------------------------------------------------------------------------

uint16_t Dcs::curve(int bits, int from, int base) const
{
	uint32_t v = uint32_t(from), m = uint32_t(base);
	for (int i = 0; i < 8; i++) { if (!(bits >> i & 1)) v = v * m * 2 >> 16; m = m * m * 2 >> 16; }
	return uint16_t(v << 1);
}

void Dcs::advance()                                                // volumes and places on their way
{
	for (auto &a : m_level) for (Level &l : a)
	{
		if (l.frames <= 0) continue;
		if (--l.frames == 0) l.now = l.to; else l.now = int16_t(std::clamp(l.now + l.step, -0x1fff, 0x1fff));
	}
	for (Voice &v : m_v)
	{
		if (v.pan_frames < 0) continue;
		if (--v.pan_frames <= 0) { v.pan = v.pan_to; v.pan_now = v.pan_to; v.pan_frames = v.pan_frames < 0 ? -1 : v.pan_frames; continue; }
		v.pan_now += v.pan_step; v.pan = std::clamp(int(std::floor(v.pan_now)) + 1, 0, 0xff);
	}
	for (int t = 0; t < kVoices; t++)
	{
		int sum = 0; for (const Level &l : m_level[t]) sum = sat(sum + l.now);
		sum = std::clamp(sum, -0x1fff, 0x1fff);
		m_v[t].gain = curve((uint16_t(sum) >> 6) + 0x80, m_v[t].volume << 7, 0x7c94);
	}
	m_master_gain = m_master ? curve(m_master, 0x3fff, 0x7d98) : 0;
	for (Voice &v : m_v) v.waited++;
}

void Dcs::render(int16_t *out)
{
	std::memset(m_l, 0, sizeof m_l); std::memset(m_r, 0, sizeof m_r); std::memset(m_aux, 0, sizeof m_aux);
	for (int i = 0; i < kVoices; i++) if (m_v[i].ended) { m_v[i].ended = false; kill(i); }
	for (Later &l : m_later) if (l.now)
	{
		l.now = false; uint16_t taken; const int v = allocate(byte(l.at + 1), l.priority, l.volume, l.pan, taken); if (v >= 0) begin(v, l.at + 2);
	}
	for (Voice &v : m_v) if (v.active) v.age++;
	std::vector<int> q; q.swap(m_queue); for (int n : q) play(n, 0xff, 0x7f, 0);
	m_done = 0;
	for (int i = 0; m_done != 0x3f; i = (i + 1) % kVoices) if (!(m_done >> i & 1)) { run(i); m_done |= uint8_t(1 << i); }

	uint64_t sum = 0; for (const Voice &v : m_v) if (v.playing) sum += uint64_t(uint32_t(v.gain) * m_master_gain);
	const int top = int16_t(uint16_t(sum >> 18)); int spare = 0; while (spare < 15 && ((top >> (14 - spare)) & 1) == (top < 0)) spare++;
	const int up = std::clamp(spare - 3, 0, 8); m_after = uint16_t(0x8000 >> up);   // (small numbers made large for the transform)
	for (Voice &v : m_v) v.gain = uint16_t((uint32_t(v.gain) * m_master_gain * 2) << up >> 16);
	for (int i = 0; i < kVoices; i++) if (m_v[i].playing) { m_v[i].active = true; if (m_v[i].fresh) prepare(i); decode(i); }

	transform(m_r); transform(m_l);
	if (int16_t in[kFrames]; music && music(in))
	{
		const uint32_t g = (uint32_t((m_stream_volume << 7) & 0xffff) * m_master_gain * 2) >> 16;
		for (int i = 0; i < kFrames; i++) m_aux[2 * i] = m_aux[2 * i + 1] = high(int64_t(in[i]) * g * 2);
	}
	engines();
	window(m_r, m_tail_r, m_aux); window(m_l, m_tail_l, m_aux + 1);
	for (int i = 0; i < kFrames; i++) out[2 * i] = m_aux[2 * i + 1], out[2 * i + 1] = m_aux[2 * i];
	advance();
}
}
