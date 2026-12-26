// The sound: a player for the game's DCS sound banks, engine loops and music stream, 240 stereo frames at a time (31250 Hz).
// Written after the sound board's own program (DCS 3): same mixing in the frequency domain, same arithmetic, same samples.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace cs {
class Dcs
{
public:
	static constexpr int kFrames = 240, kRate = 31250, kVoices = 6, kEngines = 5;
	static constexpr uint32_t kWords = 1u << 20;
	Dcs();
	void tables(const uint8_t *dm_ext, size_t n);                  // the sound program's data (dm_ext.bin)
	std::vector<uint16_t> ram;                                     // the banks: 1M words

	// ---- commands
	uint16_t play(int n, int volume, int pan, int priority);       // the voices taken (bit 8 on), 0: none
	void stop(uint16_t voices);
	void reserve(uint16_t voices);
	void volume(uint16_t voices, int v);
	void pan(uint16_t voices, int v);
	void priority(uint16_t voices, int v);
	void reset();                                                  // all quiet
	void master(int v) { m_master = uint8_t(v); }
	void engine(int n, int rpm, int volume, int pan);              // 0: the player's (three loops), 3 and 4: others'
	void stream_volume(int v) { m_stream_volume = v; }
	uint16_t in_use() const;
	std::function<bool(int16_t *)> music;                          // 240 samples, one channel; false: none

	void render(int16_t *out);                                     // 240 stereo frames, left first

private:
	struct Reader { uint32_t at; };
	struct Loop { int count; uint32_t at; };
	struct Voice                                                   // a voice plays a program and, apart from it, a stream
	{
		uint32_t program = 0; uint16_t waited = 0; std::vector<Loop> loops; int owned[kVoices];
		bool active = false, ended = false; int priority = 0x7f; uint32_t age = 0;
		bool playing = false, fresh = false; uint32_t header = 0, start = 0; uint64_t bit = 0; int frames = 0, frames_all = 0, repeat = 0, owner = -1;
		uint8_t bands[16]; int band_count = 0; int adapt[3]; int type[16];
		int volume = 0xff, pan = 0x7f, pan_to = 0x7f, pan_frames = -1; double pan_now = 0x7f, pan_step = 0;
		uint16_t gain = 0;
	};
	struct Level { int16_t now, to, step; int16_t frames; };
	struct Engine { bool on; int rpm, volume, pan; uint32_t at, start, end; };
	struct Later { int volume, pan, priority, type; uint32_t at; bool now; };

	uint8_t byte(uint32_t a) const { const uint16_t w = ram[(a >> 1) & (kWords - 1)]; return a & 1 ? uint8_t(w) : uint8_t(w >> 8); }
	int word(uint32_t a) const { return byte(a) << 8 | byte(a + 1); }
	uint32_t peek(uint64_t bit) const;
	int tab(int a) const { return m_tab[a - 0x800]; }
	int allocate(int count, int flags, int volume, int pan, uint16_t &taken);
	void begin(int voice, uint32_t program);
	void kill(int voice);
	void drop(int voice);
	void run(int voice);
	void clear_levels(int source);
	void decode(int voice);
	void prepare(int voice);
	void transform(int16_t *d);
	void window(const int16_t *d, int16_t *tail, int16_t *out);
	void engines();
	void advance();
	uint16_t curve(int bits, int from, int base) const;

	uint16_t m_tab[0x3000] = {};
	Voice m_v[kVoices];
	Level m_level[kVoices][kVoices] = {};                          // [of][by]
	Later m_later[8] = {};
	Engine m_engine[kEngines] = {};
	std::vector<int> m_queue;
	uint16_t m_reserved = 0;
	uint8_t m_master = 0, m_done = 0;
	uint16_t m_master_gain = 0, m_after = 0;
	int m_stream_volume = 0, m_phase = 0;
	int16_t m_l[0x140], m_r[0x140], m_tail_l[16] = {}, m_tail_r[16] = {}, m_aux[kFrames * 2];
};
}
