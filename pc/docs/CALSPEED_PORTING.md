# How California Speed was ported

The whole path from the arcade board's disk to a native program for the Mac and the Arcade1Up cabinet, 24-26 December 2026: what was
done in which order, what went wrong, how it was checked, and how to do it again or for another game.

[CALSPEED_NATIVE.md](CALSPEED_NATIVE.md) describes the finished program. [CALSPEED.md](CALSPEED.md) describes the emulated version
this started from, and the board.

**In one paragraph:** the game's own program was decompiled and translated by script into C++, with its data laid out in memory as
on the board. Everything around it (disk, picture, sound, controls, time) was written new. Before any of it was drawn on a screen, the
translated functions were run against the original's instructions on the same memory until they agreed.

| | Emulated, best version on the cabinet | Native, on the cabinet |
|---|---|---|
| A race frame | 20.0-21.6 ms, nothing drawn yet | 6-12 ms, drawn |
| Pictures a second on the road | - | 60 (the board: 30) |
| Processor cores needed | 3 | 1, with little on two others |

## Contents

1. [Why not emulation](#1-why-not-emulation)
2. [The decision](#2-the-decision)
3. [Understanding the original](#3-understanding-the-original)
4. [From the original program to C++](#4-from-the-original-program-to-c)
5. [Checking the logic before there is a game](#5-checking-the-logic-before-there-is-a-game)
6. [What was written new](#6-what-was-written-new)
7. [First light on the Mac](#7-first-light-on-the-mac)
8. [Onto the cabinet](#8-onto-the-cabinet)
9. [From 30 to 60 pictures a second](#9-from-30-to-60-pictures-a-second)
10. [Making it fast enough](#10-making-it-fast-enough)
11. [Launcher, settings and looks](#11-launcher-settings-and-looks)
12. [Every fault, and what it taught](#12-every-fault-and-what-it-taught)
13. [Doing it again](#13-doing-it-again)
14. [Another game](#14-another-game)
15. [What is not covered](#15-what-is-not-covered)

## Timeline

| When (local time) | What |
|---|---|
| 21 December and before | The emulated Windows version exists (upstream's work) |
| 24 December | The emulated version measured on the cabinet: a third of full speed |
| 25 December, until 15:15 | Leaner recompiler, then Voodoo and sound on their own cores: still too slow. Stopped |
| 26 December, 13:41 | Native port begun: disk unpacked, program decompiled |
| 13:54 | Track formats read; reference moments taken from the original |
| 14:11 | All translated functions compile |
| 14:18 | They agree with the original's instructions |
| 14:32 | Attract mode runs on the Mac, most of the 3D world missing |
| 14:44 | Sound the same as the board's, sample for sample |
| 14:56 | All 14 tracks load and race |
| 15:07 | Mac game complete, from coin to initials and saving |
| 15:12 | Runs on the cabinet |
| 15:25-15:59 | 60 pictures a second on the road, heaviest track brought down to budget |
| 16:09 | Music speed corrected |
| 16:16 | First commit (`6c832a1`) |
| 16:20-16:53 | Grid Start entry, options, resolution, plain pixels, the whole "th" (`48c3025`) |

## 1. Why not emulation

The board has a 150 MHz R5000 (64-bit MIPS), a 3dfx Voodoo 1 and a DCS2 sound board. The cabinet has four Cortex-A53 cores at
1.83 GHz and a 32-bit Android 10. Three attempts, each measured on the cabinet:

1. **As it was** (24 December): 38-54 ms a race frame without drawing, where 16.6 are allowed. The 64-bit registers cost two
   32-bit ones each, about 17 ARM instructions for every MIPS instruction.
2. **A leaner recompiler** (`RECOMP_LEAN`): main processor 33 -> 12-13 ms, about 7 instructions each.
3. **The Voodoo and the sound on cores of their own**: 20.0-21.6 ms for the whole machine, still without drawing.

The third was a no-go, and the limits had been written down before measuring, which made that an easy call. But the measurements also
showed where the time went: a profile of the race gave about 85 % of the original's work to transforming, feeding the 3D chip and
waiting for it. The rules, cars and opponents were 250-300 thousand instructions a frame, about 1 ms as native code. **The machine was
expensive, not the game.**

## 2. The decision

The idea was the user's: no Voodoo layer, no 64-bit translation, only native code and OpenGL, with all the original tracks, models,
textures and game logic. Three ways to get the logic:

| | Looks and plays like the original? | Work |
|---|---|---|
| Write the rules anew from watching the game | only roughly | large, never finished |
| Translate every function by hand from the decompiler's text | yes, if no slip is made | 800 functions |
| **Translate by script, and correct the script** | yes, and it can be tested function by function | the script, and about 100 lines of corrections |

The third was chosen. Its one condition: **the data keeps the original's layout**, down to each record's bytes. Then any function can
be given the original's memory and its result compared with the original's.

The dividing line between translated and new was drawn where the game calls its libraries: the C library, the 3D chip's Glide calls,
the sound driver, files, timers, settings. Above that line the original's code; below it, new code.

## 3. Understanding the original

**The disk.** MAME's disk image holds a file system of Atari's own. Its format was worked out from the bytes (`tools/csfs.py` describes
it) and gave 2,529 files, about 1 GB. The best find was `CODE/vmunix`: the game's program as an ELF file **with its symbols**, 1,740
functions and over 700 variables by name. It was compared with the program in the running original's memory: the same but for 158
bytes, which are its variables.

**The state machine.** With names in place, the outer loop could be read. One variable holds the state and `SetGameState` changes it:

| State | What |
|---|---|
| 0, 1, 2 | attract mode: demo race, films and title, best times |
| 3 | joining a linked game (not ported) |
| 4, 5 | track selection |
| 6, 7 | car selection, car chosen |
| 8, 9 | loading |
| 10, 11 | countdown |
| 12 | the race |
| 13, 20 | out of time, continue? |
| 15 | finished |
| 16, 17, 18 | initials, best times |
| 19 | closing film |

**The data.** The formats of tracks (`.w1`), track pieces (`.s1b`), cars and objects (`.p1`, `.o1`, `.g1`) and textures (`.fxb`) were
read from the functions that load them. A first native renderer (`src/renderer.*`, `src/model.*`) drew the tracks from the files alone,
and `check` loaded all of them: 268 track pieces, 206,188 faces, 5,506 textures. The finished game does not use this renderer, but it
proved the reading of the formats and the camera.

**Reference moments.** The emulated version ran a scripted session, and at seven moments its whole memory and picture were saved: three
in the attract mode, car selection, countdown, two in races. All later checks stand on these.

## 4. From the original program to C++

```
calspeed.chd -> disk files -> vmunix -> Ghidra -> text -> port.py + port_fixes.txt -> C++
```

`calspeed/tools/make_source.sh` runs the whole chain (section 13).

**Ghidra, with a changed printer.** Ordinary decompiler output is for people. Two things in it are ambiguous to a compiler, so the
decompiler's printer was changed (`tools/ghidra/printc.patch`, against Ghidra 12.2; Ghidra is under the Apache License 2.0):
- every cast says whether it **converts** a number or **keeps its bits**,
- every global says its type and address, every pointer prints as `P<type>`.

**Help for Ghidra** (`tools/ghidra/Export.java`): the maths functions declared as float (this program was built with `double` as `float`),
return types it lost, four functions only reached through pointers, and one jump table it did not see, which had left the function
`DoStars` in pieces. `lostret.py` searches the machine code for calls whose result is used although the callee was taken to return
nothing. That kind of loss is silent otherwise.

**The script** (`tools/port.py`, 120 lines) turns the text into C++:
- pointers are 32-bit numbers into one 8 MB block, `P<T>`; globals are `G(type, address)` (`src/game/rt.h`),
- records a function keeps on its stack live on a stack in that same block, as other functions may point at them,
- a table of all functions by address, for the calls through pointers,
- the files are split by area: cars, collision, HUD, traffic and so on, as the addresses show them.

The result is 819 functions in about 46,000 lines. The first compile gave 237 errors. They were removed by improving the script, never by
editing its output, so it can be run again at any time.

**The corrections** (`tools/port_fixes.txt`, 101 lines) are the only place where the game's logic is touched:

| Kind | Example |
|---|---|
| left out | the link between cabinets |
| replaced by new code | disk driver, settings memory, start-up of the sound |
| waiting loops | loops that wait for an interrupt now call `idle()` |
| the decompiler's slips | a comparison without a sign |
| 60 pictures a second | section 9 |

**What the compiler must be told:** `-fsigned-char` (plain `char` has a sign on the board, not on ARM Android), `-fwrapv` (integers wrap),
`-fno-strict-aliasing` (memory is seen as any type), `-ffp-contract=off` (no fused multiply-add: every step rounds as it did).

**None of this output is in the repository.** It is made from the player's own copy of the game.

## 5. Checking the logic before there is a game

`test/diff.cpp` is what made the rest go quickly. It loads a reference moment and runs the *original's* instructions in a small
MIPS interpreter (`test/mips.h`). Each time these enter a function that has been translated, the translation runs first, on a copy of the
memory. Then compared: all memory, the return value, the random numbers, and the list of drawing and sound calls.

A wrong function is therefore found by name, at its first wrong call, with the inputs that show it. This found the casts, the lost
return values, controls that had lost their sign, and two calls to `sin` and `cos` which the compiler had merged into one that rounds
differently.

All agree in the end but `FUN_8003db44`, which differs in a last digit; accepted. Not covered: functions that wait or only run while
loading. **Two of the later faults were in exactly those** (section 12).

## 6. What was written new

| Part | Lines | How it works |
|---|---|---|
| Disk (`disk.cpp`) | 149 | reads the files straight from MAME's image |
| Textures (`texture.cpp`) | 94 | the chip's formats to ordinary colours, with the smaller sizes |
| Picture (`gfx.cpp`) | 536 | takes the game's drawing calls, batches them, draws them with OpenGL |
| Sound (`dcs.cpp`, `snd.cpp`) | 575 | the sound board's program written anew |
| Files, time, settings, text (`lib.cpp`) | 404 | what the board's libraries did |
| Programs (`main.cpp`, `main_android.cpp`) | 585 | window, clock, controls |

**The picture.** The plan was to replace the game's transforming by the GPU. It was not needed: the game transforms and lights its own
triangles, now as native code, and `gfx.cpp` takes the finished triangles where the chip would have. This is not an emulated Voodoo.
There are no registers and no command stream, only the dozen or so states the game asks for, each as a small shader. The board's
brightness curve is applied at the end; before it was, everything was in the right place but the colours were off.

**The sound.** The sound board's program was read from its disassembly: Huffman-coded frequency bands, an inverse Fourier transform,
overlapping windows. `test/dcscmp.cpp` gives the new player and the emulated board the same commands and compares the samples: 89 sounds,
a mix and the engines are identical.

**Time.** The board had interrupts. Here one function, `pump()`, does everything that is due: the 60 Hz tick, controls, car physics, music,
films. The game calls it whenever it asks for the time, waits or finishes a picture. So the game stays on one thread and cannot
trip over itself. Only the sound's output and the disk reader have their own.

**Repeatable runs.** `--virtual` counts time instead of measuring it, so a run with the same inputs always gives the same pictures and
memory. Any change meant to alter nothing can be proven to alter nothing.

## 7. First light on the Mac

In the order in which they appeared:

1. Start-up stopped at a missing texture: listing a folder was not filled in for the unpacked disk.
2. A film never ended: its waiting loop needed `idle()`.
3. The attract mode ran, but upside down, and with most of the 3D world missing. World triangles use a shorter corner record than flat ones, and the
   chip clears its depth even while depth is switched off.
4. Then sound, all 14 tracks, saving and volume.
5. A simple test driver (`--drive -1`) steers along the road, so whole races run by themselves: finish, record, initials, closing
   film, continue.

## 8. Onto the cabinet

The same sources, a second `main` (`src/main_android.cpp`) and a build script (`ports/android/calspeed.sh`). The app is 1.2 MB. The disk image goes on the
memory card into the app's own folder; the app may not read elsewhere on the card.

It ran at 60 in the attract mode at the first try, 4-5 ms a picture. Then:
- **The car selection hung, on the cabinet only.** `char` has no sign on ARM Android, and a sector number of -1 became 255: `-fsigned-char`.
- **The app started again by itself** when it ended before Android had taken it off the screen: it now waits for that.
- **Races ended too early.** This looked like a quirk of the test and was a real fault, on the Mac too: the checkpoint times were read wrongly.

The cabinet is shared and nearly full, so the app is a package of its own, and nothing already installed was touched.

## 9. From 30 to 60 pictures a second

The user believed the game should run at 60. An older note here said 30 for races, so it was measured again, in MAME: **60 in the menus, 30 in
races.** The game itself has no limit. It draws as fast as it can and moves everything by the time that passed; the board was just not
faster. The user decided for 60.

Most of the game was ready for it. What was not, are the steps taken *once a picture* rather than by time. They were found by reading, and
changed with four small helpers in `lib.h`:

| Once a picture | At 60 | |
|---|---|---|
| `x = x * k` | `keep(k)` | the square root of k |
| `x += (to - x) * k` | `take(k)` | the matching share |
| `x += d` | `part(d)` | half |
| `n = n + 1` | `board_step()` | every other picture |

They cover the lean of the other cars, the sway of the view, a car's fading, skid marks, blinking lights and the cheering girls. One
threshold mattered more: a picture slightly shorter than a 60th was counted as a 30th, and **the other cars drove twice as fast**.

The check: whole races on all tracks at 30 and at 60 take the same time within 4 %. The option of 30 stays, for the arcade's pace.

## 10. Making it fast enough

At 60, San Francisco managed only 56-58, at 14.2-14.5 ms a picture. Android's profiler is blocked on the cabinet by a security setting.
That was left alone; instead a small sampler was built into the program, which only looks at itself (`profile=1`).

| Found | Done | Gain |
|---|---|---|
| see-through faces sorted by moving whole records | sorted by number (`DrawAlphaFaces`) | 14.5 -> 11.7 ms |
| opening a file unpacked it on the game's thread | unpacked at the first read, on the reader's thread | long single pictures gone |
| shaders made when first needed | all made at the start | 50 ms each |
| the next road piece's textures all at once | prepared by the reader, a few a picture | 40 ms |

The pictures were compared with those from before the changes: identical. Then all 14 tracks were driven on the cabinet: 60, with one or two
late pictures in a race.

## 11. Launcher, settings and looks

- **Grid Start** (repository arcade1up-ridge-racer, `tools/GridStart/make_content.py`) starts the game with free play, difficulty, 60 or 30, and
  resolution. Changes also reach a game that is already running.
- **Coins** had never counted: the function that sets them up was in the start-up that had been replaced. Free play had hidden it.
- **Resolution:** 1x (the arcade's 512x384), 2x, or the screen's own.
- **Flat pictures** (instruments, menus, flag girls). The first attempt rounded and sharpened them, and it was not what was wanted. Now they are plain
  pixels, all the same size. At 2.5 times the size this means two whole dots and one shared with the neighbour.
  At 1x they were still blurred, as the game draws most of them one dot larger than their artwork (8 dots for 7); now they are drawn dot for dot.
  Taking whole dots for the stretched and turned ones too made them ragged (seen on the cabinet at once): so at 1x all flat pictures are now drawn
  over the enlarged scene, at the screen's own size, where every dot of the artwork has its place.
- **A thin line beside the position** was a sliver of the next digit in the same texture. Sampling now stops at the edge of the part drawn.
- **The cut "th"** in "10th" is the arcade's own slip, seen in MAME and in videos of real machines: the program gives it 16 pixels where the
  artwork has 18. It is corrected when the program is loaded, the one deliberate change to the artwork on screen.

## 12. Every fault, and what it taught

| Fault | Cause | Lesson |
|---|---|---|
| wrong numbers all over | the decompiler printed converting and keeping bits alike | make the tool say it; do not guess afterwards |
| function results lost | taken to return nothing | search the machine code for uses of the result |
| car selection hangs on the cabinet only | `char` without a sign | set it by flag for every target from the start |
| checkpoint times wrong | a byte minus a number, compared without a sign on the board | functions that only load need a check of their own: compare the loaded tables |
| music at twice the speed | one channel played as two | the sound test did not cover the music. The user heard it |
| other cars twice as fast at 60 | a threshold just at a 60th | race times at both speeds show it at once |
| coins never counted | their set-up was in replaced start-up code | list what replaced functions did besides their main job |
| loops that never end | they wait for an interrupt | search for all such loops when the first one shows |
| closing film would not open | a limit of 64 MB on files held in memory | read long files in pieces |
| "track 14" hangs | there are 14, numbered 0-13 | a fault of the test, not of the game |

The general ones:
- **Test the translation against the original, not against how it looks.** Nearly every fault that got through was in something the comparison did not cover.
- **Follow up what looks like a quirk of the test.** The wrong checkpoint times did.
- **Correct the generator, not its output.**
- **Measure instead of trusting notes**, one's own included.
- **Set the limits before measuring.** This made stopping the emulation quick, and the native port possible.

## 13. Doing it again

Needed: `calspeed.chd` (MAME's, version 2.1a), Ghidra 12.2 with its decompiler's source (Homebrew's has it), Xcode's command line tools, CMake
and SDL3; for the cabinet the Android SDK and NDK. All from the `pc` folder. The first takes about a minute and a half and 2 GB:

```bash
calspeed/tools/make_source.sh ../roms/calspeed/calspeed.chd
```

Then the Mac's program:

```bash
cmake -S calspeed -B build-calspeed && cmake --build build-calspeed
```

```bash
build-calspeed/calspeed --disk ../roms/calspeed/calspeed.chd
```

And the cabinet's app:

```bash
ports/android/calspeed.sh
```

What `make_source.sh` does, step by step: `chddump.cpp` unpacks the image, `csfs.py` its files, `elfprog.py` takes the program and its names
out of the ELF, `printc.patch` changes a copy of Ghidra, `Names.java` and `Export.java` run in it, `port.py` writes the C++.

**Checked on 26 December 2026** in an empty folder: 819 functions, 16 of the 23 files identical to those the released game was built from. The others
differ in how some variables are typed and numbered, because Ghidra was first given the program from a running game's memory. Built from both,
a race on two tracks gave the same 28 pictures and the same memory.

After a change to `port_fixes.txt`, only `port.py` need run again (`x.c` and `syms.txt` are in `build-calspeed-source`):

```bash
python3 calspeed/tools/port.py build-calspeed-source/x.c build-calspeed-source/syms.txt calspeed/src/game
```

## 14. Another game

What carries over: the method, `rt.h`, the changed printer, most of `port.py`, the comparison test, `pump()`, the app around it. On a board with a Voodoo
also most of `gfx.cpp`; with DCS sound also `dcs.cpp`.

What must be found out anew, in this order, as each can end the attempt:

1. **Is there a program with symbols on the disk?** Without names the same method works, but the reading takes far longer.
2. **How much is game, how much machine?** Profile a race. Here it was 15 to 85.
3. **Is there an emulated version that can stop at a moment and save its memory?** Without it there is no comparison, and that is what this port rests on.
4. **Which libraries does the program call?** They are the part to write.

For San Francisco Rush (looked at on 25 December, nothing ported): the same processor family, a Voodoo 1 with two texture units, a different sound board
(CAGE, a TMS32C031). The no-go noted for it is for *emulation* on this cabinet. Whether its disk holds a program with symbols has not been
looked at; that would be the first step.

## 15. What is not covered

- The link between cabinets, the hardware test menu and the operator's text pages are not ported.
- The function comparison leaves out what waits or only loads. Those were checked by comparing memory after 25 and 60 seconds, and by
  running all tracks.
- The music was compared with a recording of MAME's by speed and loudness, not sample by sample.
- The work folder of those days (`build-csnative`: reference moments, small scripts for pictures, profiles and test runs) is not in the
  repository. `test/diff.cpp` needs such a memory image, which `calspeed_headless --ram-out` makes.
- The user has played the game on the cabinet. A long session (heat) has not been measured.
