// What the program around the game gives it, and takes from it (main.cpp fills this in).
#pragma once
#include "../disk.h"
#include "rt.h"

namespace game {

constexpr uint32_t kStackTop = 0x807ffff0;

struct Host
{
	cs::Disk *disk = nullptr;
	uint64_t (*micros)() = nullptr;                                // time since the start; may be a counted one
	void (*input)() = nullptr;                                     // called 60 times a second, before the controls are read
	void (*idle)() = nullptr;                                      // the game waits for something
	void (*log)(int line, const char *text) = nullptr;
	void (*text)(int x, int y, int colour, const char *text) = nullptr;   // the operator's text, 64 x 40; null text: clear the line
	void (*show_text)() = nullptr;
	void (*present)(int interval) = nullptr;                       // a picture is ready
	uint32_t switches = 0, debug_switches = 0, lamps = 0;          // as the board's registers have them
	int force = 0;                                                 // what the wheel's motor is asked for, -127..127
	int force_low = 0, force_high = 0; uint32_t bumps = 0;         // the furthest it went since force_seen(), and the jolts the game gave it (SetFBBump)
	void force_seen() { force_low = force_high = force; }
	bool reader = true;                                            // the disk is read by a thread of its own
	void (*reader_start)() = nullptr;                              // first thing on the reader's thread
	bool sharp = true;                                             // the flat pictures and the flag girls enlarged with sharp edges
	bool board_pace = false;                                       // the board's 30 pictures a second on the road, not 60
	bool trace = false; int track = -1; int drive = 0;         // (tests: which track; the computer drives)
};
extern Host g_host;

void pump();                                                       // does what is due: ticks, controls, car models
void idle();
void coin(int slot);
void eer_init(const cs::Bytes *saved);
void kept(cs::Bytes &out);
bool kept_dirty();
void operator_settings(int free_play, int difficulty);          // 0 or 1, 1 (easiest) to 6 (hardest); -1 leaves it. Also while the game runs
bool load_program();                                                // the program's data, from the disk
void game_main();
void snd_render(int16_t *out);                                      // 240 stereo frames of 31250 a second; any thread
void snd_poll();
void hold_ticks(bool on);                                         // (for the tests)
uint64_t &rand_state();

}   // namespace game
