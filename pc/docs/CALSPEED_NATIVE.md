# California Speed as a native program (`calspeed/`)

A program of its own for the Mac and for the Arcade1Up cabinet: no emulated processor, no Voodoo, no sound board. It reads the
game's own disk image and draws with OpenGL (4.1 on the Mac, ES 3.0 on Android).

How it came about, step by step, with the faults and how to do it again: [CALSPEED_PORTING.md](CALSPEED_PORTING.md).

## What it is made of

| Part | Where | How it came about |
|---|---|---|
| The disk's files | `src/disk.*` | written new; the disk's file system worked out from the image |
| Textures | `src/texture.*` | written new |
| The picture | `src/game/gfx.*` | written new: the drawing calls the game makes, batched into OpenGL; the chip's colour units as shaders |
| The sound | `src/dcs.*`, `src/game/snd.cpp` | written new after the sound board's program; sample for sample the emulated board's |
| Files, time, settings, text | `src/game/lib.cpp` | written new |
| **The game itself** (states, cars, road, opponents, HUD) | `src/game/g_*.cpp` | **the original program's own logic**: decompiled, turned into C++ by `tools/port.py`, compiled for each machine |
| Window, clock, controls | `src/main.cpp`, `src/main_android.cpp` | written new |

So the game's rules are not a re-creation from watching it: they are its own code in another language, with the records laid out
in memory as they were (`src/game/rt.h`: an 8 MB block, 32-bit pointers `P<T>`). The `g_*.cpp`, `game.h` and `names.h` are made
from the player's copy of the game and are **not in the repository** (`calspeed/.gitignore`), like the recompiled programs of the
other games.

`src/renderer.*`, `src/model.*`, `src/shot.cpp`, `src/check.cpp`: the first stage, a viewer of the tracks and cars that leaves
the transforming to the GPU. The game does not use it; it is there should the processor ever be too slow.

## One thread

What the board did in interrupts `pump()` does (lib.cpp): the 60 Hz tick, the controls, the car's physics, the music's next
piece, the films' next picture. The game calls it wherever it asks for the time, waits, or hands over a picture. Only two things
run elsewhere: the sound's rendering (the audio callback) and the disk (a reader thread; a read is told to the game when it asks
or with the next tick).

## 60 pictures a second

The board drew 60 a second in the menus and 30 on the road (MAME 0.289, measured on 26 December 2026: 30 steps of the game in 60
refreshes, in every second of a race once under way). The game has no such limit in it: it draws as fast as it can and moves
everything by the time that passed. This program draws 60 on the road as well.

A few steps the game does take once a picture. They are halved, or taken every other time, on the road (`keep`, `take`, `part`,
`board_step` in `lib.h`; which ones: the end of `port_fixes.txt`): the other cars' leaning, the bobbing and swinging of the view, a car's
fading, the running mean of the player's speed that the opponents go by, skid marks, blinking lights, the cheering girls.
And a picture shorter than a 60th was taken for a 30th, which made the other cars twice as fast. With a simple driver a race
takes the same time at 30 and at 60, within 4 %.

`--board-pace` (or `--fps 30`; launch extra `fps=30`) gives the board's 30, to compare.

## Making it

1. `calspeed/tools/make_source.sh <calspeed.chd>` writes the game's C++ from the player's copy: the disk's files, the program and its
   symbols (`CODE/vmunix`), Ghidra with a changed printer (`tools/ghidra`), `port.py`. `port_fixes.txt` holds what is replaced by hand,
   each with its reason. `lostret.py` finds return values Ghidra lost, after a change to `Export.java`.
2. Mac: `cmake -S calspeed -B build-calspeed && cmake --build build-calspeed`. Cabinet: `ports/android/calspeed.sh`.

`char` must have a sign (`-fsigned-char`; ARM's Android has none by default): without it the car select stopped with "Bad
Sector Index". A `byte` less a number compared without a sign needs the cast written out (the checkpoint times were read wrongly).

## How it was checked

- `test/diff.cpp`: the ported functions against the original's instructions, on memory taken from the original at seven moments.
  All agree but one last digit in `FUN_8003db44`. A function that only runs while loading is not covered by it.
- `test/dcscmp.cpp`: the sound against the emulated board: 89 sounds, a mix, the engines - the same samples.
- The music (`SOUND/*.snd`: one channel, 16 bits, 31250 a second) against a recording of MAME's: the same speed, and the same loudness
  beside the menu's tune. (It was played as two channels at first, at twice the speed: `dcscmp` does not cover the music.)
- `memdiff`: the program's data after 25 and 60 s against the original's: the same but for the drivers that are not there.
- Whole sessions with a simple driver (`--drive -1 --track N`): all 14 tracks, 12 finished in time, initials, records, the
  closing films, continue, out of time.

## On the cabinet (26 December 2026)

All 14 tracks, about 40 s of a race each and one race to its end: 60 pictures a second, 6-12 ms each of the 16.7 there are. Of a race's
pictures one or two came late (up to 31 ms). The loading before a race has pauses of 50-250 ms, as nothing moves then. Sound: 1 % of a core.

What it took from 14.5 to 11.7 ms on San Francisco, the heaviest: the see-through faces drawn in order without moving their records
(`DrawAlphaFaces`). Against single long pictures: all ten shaders made at the start (50 ms each when first needed), files opened without
reading them on the game's thread, and the next piece of road's textures taken apart by the reader's thread and made a few a picture
(`gfx_ahead`; 40 ms when all at once). `profile=1` writes where the game's thread was to profile.txt (`profile=2`: only in late pictures).

Tried there without a player, by key presses sent to it: coin, start, the menus, leaving and coming back. Volume and saving were tried
on the Mac only. The wheel, pedals and lever are read as in the
other games' app but were not driven by hand yet.

## Settings

Free play, difficulty (1 easiest to 6 hardest; 3 is the factory's), 60 or 30 pictures a second, and the size the picture is drawn at (1 or 2 times the board's
512x384, or the screen's own): launch extras `free_play`, `difficulty`, `fps` and `resolution` (1, 2, native), which Grid Start sends (RidgeRacer, `tools/GridStart/make_content.py`), also to a game still running. On the Mac `--free-play`,
`--difficulty`, `--fps`, `--resolution`. The first two are the board's own settings (`operator_settings` in lib.cpp). Without free play a game is three
coins, the factory's price.

The flat pictures (instruments, menus) and the girls at the start and the finish are enlarged as plain pixels, all of one size: at 2.5
times, two dots of the screen and one shared with the neighbour (`kSharp` in gfx.cpp). At 1x they are drawn dot for dot (`whole_dots`): the game
draws most of them one dot larger than what they take of the texture, which the chip's blend turned into a blur. The scene is enlarged as plain dots
of one size, and the flat pictures are drawn over it at the size of the screen (`raise`): the girls' 128x256 dots, shown as 160x160, and the tilted
lever's have no room in 512x384. `--shown 1280` on the Mac takes such pictures with `--shot`. The full-screen films stay smooth. `--soft` on
the Mac gives the chip's blend, to compare.

One thing differs from the board on purpose: the "th" beside the position is drawn whole; the board (MAME too) cuts the h's right
edge off (`load_program`).

## Options for tests

`--disk --size WxH --inputs FILE --virtual` (counted time: a run is always the same) `--frames N --shot N --shot-every N --out DIR
--wav FILE --track N --drive -1 --no-clock --board-pace --ram-at N --keep FILE --stats --trace`. The Android launch extras are listed
in `main_android.cpp`.

## Not there

The link between cabinets, the hardware test menu, the operator's text pages. Settings are the factory's.
