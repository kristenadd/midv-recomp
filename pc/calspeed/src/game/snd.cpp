// The sound board's calls, answered by our own player (dcs.h): the banks and engine loops from the disk, the voices, the music.
#include "../dcs.h"
#include "game.h"
#include "host.h"
#include <atomic>
#include <mutex>

namespace game {
namespace {
cs::Dcs s_dcs; std::mutex s_lock;                                  // (the audio thread draws samples while the game runs)
struct Voice { uint32_t cookie = 0; };
Voice s_voice[cs::Dcs::kVoices];
uint16_t s_cookie = 0, s_kept = 0;

// the music, one channel: two buffers of the game's memory in turn; the game fills one while the other plays
struct Music { bool on = false; uint32_t at[2] = {}, n[2] = {}, pos = 0; int now = 0, last = 0; bool empty[2] = {}; uint32_t was[2] = {}, had[2] = {}; } s_music;

bool music(int16_t *out)
{
	Music &m = s_music; if (!m.on) return false;
	int left = cs::Dcs::kFrames; std::memset(out, 0, size_t(left) * 2);
	while (left)
	{
		if (!m.n[m.now]) break;                                    // not filled in time
		const uint32_t k = std::min<uint32_t>(uint32_t(left), m.n[m.now] - m.pos);
		std::memcpy(out, host(m.at[m.now]) + m.pos * 2, k * 2); out += k; left -= int(k); m.pos += k;
		if (m.pos < m.n[m.now]) continue;
		m.was[m.now] = m.at[m.now]; m.had[m.now] = m.n[m.now]; m.n[m.now] = 0; m.pos = 0; m.empty[m.now] = true; m.now ^= 1;
	}
	return true;
}
struct Guard { std::lock_guard<std::mutex> g{s_lock}; };
uint16_t voices_of(uint32_t cookie) { uint16_t m = 0; for (int i = 0; i < cs::Dcs::kVoices; i++) if (s_voice[i].cookie == cookie) m |= uint16_t(0x100 << i); return m; }
uint start(W n, W volume, W pan, int flags)
{
	if (!++s_cookie) ++s_cookie;
	Guard g; const uint16_t got = s_dcs.play(n.i() & 0xffff, volume.i() & 0xff, pan.i() & 0xff, flags);
	if (got) for (int i = 0; i < cs::Dcs::kVoices; i++) if (got >> (8 + i) & 1) { s_voice[i].cookie = s_cookie; break; }
	return s_cookie;
}
bool whole(W name, cs::Bytes &b) { std::string s = name.p<>(); if (s.compare(0, 4, "/d0/") == 0) s = s.substr(4); while (!s.empty() && s[0] == '/') s = s.substr(1); return g_host.disk->read(s, b); }
constexpr uint32_t kCommand = 0x8047a4f4, kData = 0x8047a4f8, kPartition = 0x8047a640;
}

void snd_render(int16_t *out) { Guard g; s_dcs.render(out); }

uint adiPoll() { return 0; }
uint adiPlaySound(W n, W volume, W pan, W priority) { return start(n, volume, pan, priority.i() & 0x7f); }
uint adiPlayReservedSound(W n, W volume, W pan, W priority, W voice) { return start(n, volume, pan, 0x8000 | (voice.i() & 7) << 7 | (priority.i() & 0x7f)); }
uint adiReserveTrack(W v) { Guard g; s_kept |= uint16_t(0x100 << (v.i() & 7)); s_dcs.reserve(s_kept); return s_kept; }
uint adiSetSoundVolume(W n, W volume) { Guard g; const uint16_t m = voices_of(n.u() & 0xffff); if (!m) return 0; s_dcs.volume(m, volume.i()); return n.u() & 0xffff; }
uint adiStopSound(W n)
{
	Guard g; const uint16_t m = voices_of(n.u() & 0xffff); if (!m) return 0;
	s_dcs.stop(m); for (int i = 0; i < cs::Dcs::kVoices; i++) if (m >> (8 + i) & 1) s_voice[i].cookie = 0;
	return 1;
}
uint adiStopTrack(W n) { Guard g; const int i = n.i() & 7; if (i >= cs::Dcs::kVoices) return 0; s_dcs.stop(uint16_t(0x100 << i)); s_voice[i].cookie = 0; return 1; }
uint adiStopAllSounds() { Guard g; s_dcs.reset(); s_dcs.reserve(s_kept); for (Voice &v : s_voice) v.cookie = 0; return 1; }
uint adiUpdatePlayerEngine(W volume, W pan, W rpm, W) { Guard g; s_dcs.engine(0, rpm.i() & 0xff, volume.i() & 0xff, pan.i() & 0xff); return 1; }
uint adiUpdateDroneEngine(W n, W volume, W pan, W rpm) { Guard g; s_dcs.engine(3 + (n.i() & 1), rpm.i() & 0xff, volume.i() & 0xff, pan.i() & 0xff); return 1; }

// ---- the music ----
uint adiSetStreamVolume(W v) { Guard g; s_dcs.stream_volume(v.i() & 0xff); return 1; }
uint adiStartStream(W a, W na, W b, W nb, W)
{
	Guard g; if (s_music.on) return 0;
	s_music = {}; s_music.at[0] = a.u(); s_music.n[0] = na.u(); s_music.at[1] = b.u(); s_music.n[1] = nb.u(); s_music.on = true; s_dcs.music = music;
	return 1;
}
uint adiStreamBlock(W s, W at, W n) { Guard g; if (!s.u()) return 0; s_music.at[s_music.last] = at.u(); s_music.n[s_music.last] = n.u(); return 1; }
uint adiStopStream(W s) { Guard g; if (!s.u() || !s_music.on) return 0; s_music.on = false; return 1; }
void FUN_80069d44(longlong stream, ulonglong at, int words)        // a buffer has been played: read on in the file
{
	int &fd = G(int, 0x80459ce0), &state = G(int, 0x80459cf4);
	if (!stream || fd == -1) return;
	if (state == 0) { fdRead(fd, uint(at), words * 2, 100, 0x80069cc8); return; }
	if (state > 0) return;
	if (G(int, 0x8045a42c) == 0) { state = 0; fdReadReset(fd, uint(at), words * 2, 100, 0x80069cc8); return; }   // round again
	state = 1; fdClose(fd); fd = -1; adiStopStream(G(int, 0x80459ce4)); state = 0;
}
void snd_poll()                                                    // on the game's side: buffers to fill
{
	for (int k = 0; k < 2; k++)
	{
		uint32_t at, n;
		{ Guard g; Music &m = s_music; const int i = m.now ^ 1 ^ k; if (!m.on || !m.empty[i]) continue; m.empty[i] = false; m.last = i; at = m.was[i]; n = m.had[i]; }
		FUN_80069d44(1, at, int(n));
	}
}
undefined1 TriggerStream(W volume, W once)
{
	if (G(int, 0x80459ce0) == -1) return 0xff;
	while (G(int, 0x8047a454) == 0) idle();
	G(int, 0x80459cf4) = 0; G(uint, 0x8045a42c) = once.u() != 0; SoundDebug(4);
	const uint a = G(uint, 0x8047a450); G(uint, 0x80459ce4) = adiStartStream(a, 0x8000, a + 0x10000, 0x8000, 0x80069d44);
	const int song = G(int, 0x8045935c); int v = volume.i();
	if (song >= 0) v = G(int, uint(song * 8) + 0x800fc184) * G(int, 0x803d8eb4) / 0xff;
	const undefined1 r = undefined1(adiSetStreamVolume(std::clamp(v, 0, 255)));
	G(int, 0x8045a428) = 0; return r;
}

// ---- the banks: a list of sounds, then the data; the game keeps account of what is free ----
uint LoadBank(W, W, W name, W count, W)
{
	cs::Bytes b; const uint part = G(uint, kPartition); if (!part || !whole(name, b) || b.size() < 0x86) return 0;
	const uint n = b[0x80] | b[0x81] << 8, words = cs::rd32(&b[0x82]) >> 1; count.p<uint>()[0] = n;
	if (b.size() < 0x86 + 4 * size_t(n) || G(uint, part + 0x1c) < n || G(uint, part + 0x18) < words) return 0;
	G(uint, part + 0x1c) = G(uint, part + 0x1c) - n; G(uint, part + 0x18) = G(uint, part + 0x18) - words;
	Guard g; uint at = G(uint, kCommand), to = G(uint, kData); const uint first = at >> 1;
	for (uint i = 0; i < n; i++) { const uint o = cs::rd32(&b[0x86 + 4 * i]) + to * 2; s_dcs.ram[at++ & (cs::Dcs::kWords - 1)] = uint16_t(o >> 16); s_dcs.ram[at++ & (cs::Dcs::kWords - 1)] = uint16_t(o); }
	for (size_t i = 0x86 + 4 * size_t(n); i + 1 < b.size(); i += 2) s_dcs.ram[to++ & (cs::Dcs::kWords - 1)] = uint16_t(b[i] << 8 | b[i + 1]);
	G(uint, kCommand) = at; G(uint, kData) = to;
	return first;
}
int LoadRawSound(W, W, W name, W slot, W)
{
	cs::Bytes b; const uint part = G(uint, kPartition); if (slot.i() > 3 || !part || !whole(name, b)) return 1;
	const uint n = uint(b.size() / 2); if (G(uint, part + 0x18) < n) return 1;
	G(uint, part + 0x18) = G(uint, part + 0x18) - n;
	Guard g; uint to = G(uint, kData); const uint end = to + n - 1; uint16_t *t = &s_dcs.ram[0x2000 + 4 * size_t(slot.i())];
	t[0] = to & 0x3ff; t[1] = uint16_t(to >> 10); t[2] = end & 0x3ff; t[3] = uint16_t(end >> 10);
	for (uint i = 0; i < n; i++) s_dcs.ram[to++ & (cs::Dcs::kWords - 1)] = uint16_t(b[2 * i] | b[2 * i + 1] << 8);
	G(uint, kData) = to; return 0;
}
int SoundInit()
{
	cs::Bytes b; if (!g_host.disk->read("SOUND/dm_ext.bin", b)) return 0;
	{ Guard g; s_dcs.tables(b.data(), b.size()); s_dcs.reset(); }
	SoundWrapReset(); G(int, 0x8047a4f0) = 1; G(int, 0x803d8eec) = 0;
	const uint names[] = {0x800ebdb8, 0x800ebdcc, 0x800ebde0, 0x800ebdf4};
	for (int i = 0; i < 4; i++) if (LoadRawSound(0, 0, names[i], i, 0x55d0)) return 0;
	Frame fr(0x20); const uint count = fr.top - 0x10;
	for (int i = 0; i < 9; i++) { if (!LoadBank(0, 0, G(uint, uint(0x800fc15c + 4 * i)), count, 0x55d0)) return 0; G(int, 0x803d8eec) = G(int, 0x803d8eec) + G(int, count); }
	G(int, 0x803d8ef0) = G(int, 0x803d8eec); CreatePartition(); Sound(1, 0);
	G(uint, 0x80459354) = eer_gets(0) & 0xff; MasterVolume(0xffffff9e); FUN_80068ad4();
	return G(int, 0x803d8eec);
}

// ---- words sent straight to the board: the volume, and which voices are in use ----
static uint16_t s_word = 0, s_reply = 0;
uint soundPutWord(W w)
{
	const uint16_t v = uint16_t(w.u()); Guard g;
	if (s_word == 0x55aa) { s_word = 0; if (uint8_t(v >> 8) == uint8_t(~v)) s_dcs.master(v >> 8); return 0; }
	s_word = v; if (v == 0x55dd) { s_reply = s_dcs.in_use(); s_word = 0; }
	return 0;
}
uint soundGetWord(W to) { to.p<uint16_t>()[0] = s_reply; return 0; }
int aud_bank_cmd_size(W b) { return b.p<uint8_t>()[0x80] | b.p<uint8_t>()[0x81] << 8; }
int aud_bank_data_size(W b) { return int(cs::rd32(b.p<uint8_t>() + 0x82)); }
}   // namespace game
