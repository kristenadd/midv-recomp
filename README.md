<p align="center"><img src="pc/assets/launcher-logo.png" alt="MidV Recomp - V-Unit Recompiler" width="460"></p>

# MidV Recomp

<a href="https://recomplauncher.com/game/midv-recomp"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**Cruis'n USA, Cruis'n World, Off Road Challenge, Cruis'n Exotica and California Speed** - five arcade racers by Midway
and Atari Games, 1994 to 1999 - as standalone Windows programs, statically recompiled from the original ROMs.

No emulator runs underneath: the programs of each board's processors (the one that runs the game and the one of the
DCS sound board) are translated to C++ and compiled when the package is built. A game runs that code
and nothing else - no interpreter, no translation at run time. (California Speed still hands single
instructions to an interpreter: 1,326 beside 362 million recompiled blocks in a test run.) The game logic is still the original, instruction for
instruction; around it are a GPU renderer, widescreen, force feedback and a launcher.

> **Work in progress.** All five games are playable, but expect rough edges. Cruis'n Exotica and California Speed are new
> (December 2026). **Online play is open for testing** - unfinished and hardly tested: [please tell us how it went](#online-play-open-for-testing).
> You need your own ROM sets - none are included.

| | |
| --- | --- |
| ![Cruis'n USA](pc/docs/images/cruisn-usa.jpg) | ![Cruis'n World](pc/docs/images/cruisn-world.jpg) |
| ![Cruis'n Exotica](pc/docs/images/cruisn-exotica.jpg) | ![California Speed](pc/docs/images/california-speed.jpg) |
| ![Off Road Challenge](pc/docs/images/off-road-challenge.jpg) | ![The launcher](pc/docs/images/launcher.png) |

*Cruis'n USA, Cruis'n World, Cruis'n Exotica, California Speed and Off Road Challenge with the enhancements on at 16:9, and the launcher.*

## Games

| Game | Version | Board | State |
| --- | --- | --- | --- |
| Cruis'n USA | 4.5 | Midway V-Unit | all 14 tracks and the full "Cruise the USA" tour |
| Cruis'n World | 1.3, 2.4, 2.5 | Midway V-Unit | all tracks and the world tour to the ending (2.4, 2.5); 1.3 is new and little tested |
| Off Road Challenge | 1.63 | Midway V-Unit | playable, all tracks driven to the finish ([status](pc/docs/OFFROAD_STATUS.md)) |
| Cruis'n Exotica | 2.4 | Zeus 2 | **new** - playable, with the enhancements of the other games |
| California Speed | 2.1a | Seattle (3dfx Voodoo) | **new** - playable, up to 60 pictures a second in the race, the newest and least tested ([details](pc/docs/CALSPEED.md)) |

## Quick start

1. Download the package from [Releases](https://github.com/Endprodukt/midv-recomp/releases) and unpack it anywhere.
2. Put your own `crusnusa.zip`, `crusnwld.zip`, `offroadc.zip`, `crusnexo.zip` and / or `calspeed.zip` (MAME ROM sets)
   into the `roms` folder. California Speed also needs its hard disk, as MAME keeps it: `roms/calspeed/calspeed.chd`.
3. Run `MidV Recomp Launcher.exe` and press **PLAY**. Bind your wheel, pedals or pad under **Controls**.

Windows 10 / 11 (64 bit) and a graphics card with OpenGL 4.5 or Vulkan.

**With [RecompLauncher](https://recomplauncher.com/game/midv-recomp):** the package carries a `recomplauncher.json`. The launcher shows
the five games as five tiles and asks for each game's ROM set (the zip stays where it is). Its setup step
(`MidV Recomp Launcher.exe --prepare`, no window) checks the copies of Cruis'n USA, Cruis'n World and Off Road
Challenge against MAME's sets by the ROMs' CRC and names a wrong one. The games start with `MidV Recomp Launcher.exe --play usa|world|offroad|exotica|calspeed --rom <zip>`, straight into
the game. Video settings are on each game's page; saves stay in `nvram` beside the programs, and the launcher's save
backups copy them.

## Online play: open for testing

**Unfinished and hardly tested.** Linked races - two players in Cruis'n USA, up to four in the other games - over the
internet or in the local network. So far they were tested only with several games on one PC, with simulated internet
lines in between. Expect games that do not find each other, lose the connection or run out of step.

1. Everyone needs the same version of MidV Recomp and the game's ROM set.
2. In the launcher, **Network / Link**: one player opens a room and passes on the invite code, the others join with it.
3. The host starts the game for everyone; in the game each player puts in a coin and presses start.

The host's router must let the others in (the launcher asks it by UPnP); a connection without a public address of its
own (DS-Lite, carrier NAT) can join but not host.

**Please tell us how it went, also when it worked:** the launcher's button **Write feedback on GitHub** opens a prepared
report, or [write one here](https://github.com/Endprodukt/midv-recomp/issues/new?title=Online%20test%3A%20). More:
[pc/docs/NETWORK.md](pc/docs/NETWORK.md).

## Main features

**Picture**
- OpenGL and Vulkan at up to 8x the arcade's resolution, with supersampling
- Real widescreen (16:9, 21:9): the 3D view is widened, not stretched
- Draw distance from 25 % to 600 % (not in California Speed), full-detail models at any distance
- Soft shadows, exact polygon corners, cars hidden correctly behind ground and scenery
- Texture packs (upscaled replacements of the games' pictures; [how to build one](pc/docs/TEXTURES.md))
- Analog controls with a live response graph each (Controls > Analog): deadzone, full point and linearity for the
  accelerator and brake (pedals or triggers); for a controller stick direct or relative steering (the stick turns the
  wheel, which stays where it is when let go) with sensitivity and linearity; wheels stay 1:1
- Bezels: a frame of your choice beside the picture (a PNG with a transparent screen, as RetroArch overlays; put it in
  `bezels` beside the programs and pick it per game on the Video page) - for 4:3 on a wide display, or 16:9 on 21:9
- Two presets: **Original** (the cabinet's picture and pace, nothing added) and **Modern** (every enhancement on) -
  each enhancement is also its own switch

**Game**
- Steady timing without the cabinet's slowdowns, or the machine's own timing
- Display sync (optional, off by default): the board's 57.9 Hz follows your display, every picture is shown equally long; the game then runs a few percent faster
- Rubber banding of the opponents adjustable from none to 150 %
- Operator settings and DIP switches in the menu, no service menu needed

**Controls**
- Keyboard, pads, DirectInput wheels, pedals and shifters, several devices at once, free binding
- Force feedback: *Vanilla* (exactly what the arcade computes) or *Modern* (built from the game's car physics:
  kerbs, collisions, surfaces, landings ...)
- Options menu inside the game; cabinet lamps as outputs for MameHooker and Hook Of The Reaper

**Not finished**
- Linked play, online and in the local network: [open for testing](#online-play-open-for-testing)
- More than the games' own ~29 pictures a second in Cruis'n USA, World and Off Road Challenge: see below

## How accurate is it?

Measured, not estimated - the tests are in the repository ([`pc/tools/mamecmp`](pc/tools/mamecmp),
[`pc/tools/ident`](pc/tools/ident)).

These measurements are of the three V-Unit games; Cruis'n Exotica and California Speed came later and are not in the
tables.

**The picture against MAME.** MAME 0.289 runs a game, every access of its program to the video hardware is recorded,
and the recording is fed to this project's video hardware. With the software renderer (the "Original" preset):

| Game | Frames compared | Frames that differ from MAME |
| --- | --- | --- |
| Cruis'n USA 4.5 - boot, attract mode, a race on each of the 14 tracks | 36,800 | **0** |
| Cruis'n World 2.4 and 2.5 - boot, attract mode, a race | 25,200 | **0** |
| Off Road Challenge 1.63 - boot, attract mode, a race on each of the 6 tracks | 20,800 | 1 |

That one frame is two lines of boot text in another colour for a single frame (a palette written in mid-frame).
OpenGL and Vulkan at the arcade's own resolution differ from that reference in **0.05 to 0.1 % of the pixels** of a
race picture: single texels of large near polygons, small differences of colour; nothing missing or displaced.

**The recompiled code against the interpreters.** A test tool runs each game twice - once on MAME's CPU
interpreters, once on the recompiled code - and compares the machine's memory and the sound output:
**bit for bit the same** in all 13 test cases (5,000 frames each, all three games, several settings).

**Nothing but recompiled code.** In 130 test runs across the four program versions, no block was entered that the
recompiled module lacks and no instruction was interpreted; a game program has no interpreter to fall back on.

**Limits of these tests:** the enhancements (widescreen, draw distance, soft shadows ...) have no counterpart in
MAME and are not part of the comparison; races were compared for their first 80 seconds; "the same as MAME" is not
"the same as the cabinet" where MAME itself differs from the hardware. Details:
[pc/docs/GRAPHICS.md](pc/docs/GRAPHICS.md) ("Against MAME"), [pc/docs/RECOMPILATION.md](pc/docs/RECOMPILATION.md).

## For developers: the 60 Hz problem

The V-Unit games compute a new picture every second refresh in a race (about 29 a second). We tried two ways to show more;
neither is good enough, and both are **out of the launcher** for now. The code of both is still in the tree.

**1. Pictures in between** (`pc/src/machine/vunit_interp.cpp`, `--interpolate 1`)

Three generations: pairing finished 2D polygons on the screen; moving each object's projected points; and finally
the method of [konami-viper-recomp](https://github.com/spita90/konami-viper-recomp) and
[VCThunder](https://github.com/mourix/VCThunder) - a second machine runs the game's own drawing routine again with
every object half a step back.

- *What works:* the second run with nothing changed reproduces the game's polygons exactly (10 million per game, 0
  different); frame pacing is clean; most of the picture moves at every refresh.
- *Why it is out:* it was never free of small glitches when played. The HUD, particles, smoke and model-swap
  animations stay at the game's rate; objects new in the picture are not on their way; where two things swap their
  drawing order, the wrong one can be in front for a picture. Other projects accept exactly these leftovers.

**2. The game's own rate, doubled** (`MidVUnit::native_rate`, `--native-rate 1`, Cruis'n USA only)

The way of [gauntletdarkleg](https://github.com/meathax/gauntletdarkleg): Cruis'n USA scales movement by the time a
frame took (`NFRAMES`), so the frame governor is answered after one vblank instead of two. Processes that move things
on the road run every frame; everything else (texts, timers, sequences) is held to its original pace.

- *What works:* every refresh is a real game picture; race clock, countdown and checkpoints match the original.
- *Why it is out:* the game is only mostly delta-timed. A reading of the original source found about 30 places that
  act once per call instead of per time - gravity, slide recovery, the opponents' steering, camera smoothing,
  effects. The handling changes. Each place would need its own correction, measured against the original.

**Not tried:** correcting those ~30 places one by one. Cruis'n World and Off Road Challenge were measured at a frame per
vblank (12 December 2026, PERFORMANCE.md): World keeps its pace, Off Road's truck gathers speed twice as fast. The full account with measurements: [pc/docs/GRAPHICS.md](pc/docs/GRAPHICS.md) (pictures in between),
[pc/docs/PERFORMANCE.md](pc/docs/PERFORMANCE.md) (native rate), [pc/docs/STATUS.md](pc/docs/STATUS.md) (what four
other projects do).

## Building

Visual Studio 2022, CMake 3.20 or newer and your ROM sets (the recompiler reads them); all libraries are in the
repository.

```
cmake -S pc -B pc/build -DCRUISN_ROMS=<folder with the ROM zips>
cmake --build pc/build --config Release
```

### macOS (and the way to Linux and Android)

The machines, the recompiler and a portable game program (`midv`, SDL3) build on macOS with Apple's clang. Nothing is
translated while a game runs: the x86 translator is built on Windows x64 only, and the recompiler collects the game's
code without it, so the modules are made by the same compiler that builds the program.

```
brew install cmake ninja sdl3
cmake -S pc -B pc/build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release -DCRUISN_ROMS=<folder with the ROM zips> \
      "-DCRUISN_MODULES=4.5;world-2.5;offroad-1.63;exotica-2.4;calspeed-2.1a"
cmake --build pc/build-mac
pc/build-mac/bin/midv --game usa        # usa, world, offroad, exotica, calspeed; without --game it asks
```

The modules go to `pc/build-mac/modules/<version>.dylib` (about a minute each). `CRUISN_MODULES` lists only the
versions your zips hold: `world-2.4` and `world-1.3` need a merged `crusnwld.zip` (the clones in it). `midv` looks for
the ROM zips in a `roms/` folder above it (or `--rom`), California Speed's disk at `roms/calspeed/calspeed.chd`; the
saves go to `~/Library/Application Support/MidVRecomp/`.

Keys: arrows steer, gas and brake (Z, X too), 5 or C coin, 1 or Enter start, A / Space shift up, S down, F5-F8 a gear,
Q W E views, R radio, F2 test, P pause, F11 or Cmd+F full screen, Esc quits. A game controller: left stick, triggers,
Start, Back (coin), shoulders shift.

So far the picture is the boards' software renderers (MAME's pixels); the OpenGL / Vulkan renderers, the launcher and
online play are still Windows only. All floating point is compiled without fused multiply-add (`-ffp-contract=off`):
an ARM64 build and an x86-64 build give the same pictures and sound, bit for bit.

### Android (the Arcade1Up cabinet)

Cruis'n USA, Cruis'n World and Off Road Challenge as three APKs for 32-bit ARM (`armeabi-v7a`), aimed at the Arcade1Up
Ridge Racer cabinet (four Cortex-A53s, 32-bit Android 10). All three hold full speed there in a race: Cruis'n USA and
World at 8-11 ms of emulation a frame of 17.26 (Cruis'n USA's heaviest course 13-16 ms, where its first seconds can
lose two or three frames and some 20 ms of sound), Off Road Challenge at 14-17 ms on its courses, and without a break at a change of race. (There
its program unpacks and decodes 1.7 MB of textures - 26 to 100 vblanks of the board's CPU. The native schedule let that
run in one vblank, two or three frames of 110-150 ms on the cabinet with the sound broken off; it now takes as many
vblanks as on the board, and its loops are hand-written C++: `c3x_native.ipp`.) The recompiler runs on the Mac and the NDK compiles the games' programs for
the cabinet; the machine spreads over the cores (main CPU, rasteriser and sound CPU each on a core of their own; the
picture's palette on the GPU), with the same pictures and sound as everywhere. The picture goes to the display as
RGB565 at the panel's size, only when the game has made a new one: the memory traffic of a 32-bit picture redrawn every
refresh slowed the emulation's cores.

**Cruis'n Exotica** is a fourth APK and a tighter fit: a frame of its Zeus 2 board is 17.5 ms. The GPU draws the pictures
(OpenGL ES 3.2, `video/zeus2_gles.cpp`), the Zeus and the sound CPU run on threads of their own, and the main CPU's usual
floating point is a few instructions (`c3x_fastfp.h`); two of the game's loops are hand-written C++ (`c3x_native.ipp`), and
polygons facing away are dropped before their texture and light are worked out. Of the seven tracks timed on the cabinet (the
menu has twelve), five hold 57 frames a second throughout. The heaviest seconds of the other two still run a little slow
(56.8 over their slowest ten seconds, of 57.1), 40-65 ms behind at most, which the 80 ms of sound kept queued cover. Each race
begins with a gap in the sound of up to 72 ms. It takes about 10 seconds to start, behind a progress bar. The cabinet's wheel, pedals and buttons work
with it.

California Speed is not in the Android build: it runs correctly on the cabinet as a test program, but at about a third of
full speed in a race ([what was measured](pc/docs/CALSPEED.md#on-the-arcade1up-cabinet-24-december-2026)).

```
pc/ports/android/profile.sh                                 # once, with the cabinet on adb: a race's profile per game
pc/ports/android/build.sh                                   # roms/ by default; CruisnUSA.apk, CruisnWorld.apk, OffRoadChallenge.apk, CruisnExotica.apk
adb push roms/crusnusa.zip pc/build-android/libmidv_usa.so /storage/<card>/Android/data/com.kaddington.midvrecomp.usa/files/
adb install -r pc/build-android/CruisnUSA.apk
adb shell am start -n com.kaddington.midvrecomp.usa/com.kaddington.midvrecomp.MidvActivity
```

The recompiled program (`libmidv_usa.so`, 30-50 MB a game) sits on the memory card beside the ROM set, and is copied to
memory at each start (about half a second on the cabinet): the app itself takes 2 MB of the cabinet's small storage. Push
it again whenever the APK is made again. `CODE_IN_APK=1` puts it in the APK instead, for a device without a card.

On the cabinet the game reads the wheel, the pedals (their travel learned) and the buttons itself: START, LIVE a coin,
VIEW the next view, the shifter the gears (pulled down shifts up, as a sequential shifter's); START + LIVE held quits,
VIEW + LIVE held is the TEST switch. In Off Road Challenge START is also the nitro, as on its own cabinet.
The cabinet also sends its controls as key presses, all or nothing, from its devices `umidokey2` (wheel, pedals) and
`robot` (buttons): the first is ignored entirely, the second but for the volume and BACK.

A launcher can give the operator's settings as extras: `free_play` (0, 1), `attract_sound` (0, 1), `difficulty` (0-9,
Off Road Challenge 0-10) and `volume` (the game's own, 0-100 percent; a new save starts at 90), e.g.
`--es difficulty 7`. They are written to the game's CMOS at each start; without them its service menu decides. With
`attract_sound` on, Cruis'n USA and World play their attract music at every demo drive here; the original USA plays it at
the first of every four, the original World at one in 20 at best (`attract_sound_always`, rom_patches.cpp).

The extra `rumble` (`off`, `weak`, `normal`, `strong`; `normal` without it) is the cabinet's wheel motor. It only buzzes, in
four strengths and with no direction, so the games' own steering force can't be sent to it: it gets jolts for hits,
landings and the force's sudden changes, and short pulses off the road, in a slide and along a wall (not with `weak`);
nothing in menus, the attract mode or a pause (`src/input/wheel_shake.h`, `WheelMotor.java`). California Speed has it
too. To tune it: the headless tools print each frame of a race with `SHAKELOG=1`.

The power-up is not shown, and its long tests (the ROMs' checksums, the texture RAM) are left out:
2 to 5 seconds to the attract mode instead of 7 to 9 (the V-Unit games), about 9 instead of 76 for Cruis'n Exotica, most
of it from its waits for the sound board, which no longer go from core to core for every look (`MidZeus2::reply_hook`).

The profile (`profile.sh`) lays each game's recompiled program out with its hot code together: the A53's 32 KB
instruction cache is what limits a program of tens of megabytes. Off Road Challenge needs it (24 -> 12 ms a frame); the
Cruis'n games gain a quarter. It has to be made on the cabinet itself (a profile from another processor does not fit),
and made again after a change to the recompiler or the cores (one that does not touch a game's own code can leave its
profile good: `llvm-profdata overlap old new` then says 100%, and the build comes out the same). For the Cruis'n games it covers the races the Android
program's autoplay drives as well (the headless tool's `APPPLAY=1`); for Off Road Challenge use `PROFILE_FRAMES=9000`.

The Windows program lives in [`pc/`](pc). [`original-source/`](original-source) is Cruis'n USA's original 1994 source
code, unchanged - the reference for every patch. More: [how the recompilation works](pc/docs/RECOMPILATION.md),
[state and open work](pc/docs/STATUS.md).

Bug reports and pull requests are welcome: [issues](https://github.com/Endprodukt/midv-recomp/issues). Please
include your graphics card, the renderer and your `midvunit.ini`.

## Credits

- **Cruis'n USA** and **Cruis'n World** were created by **Eugene Jarvis** and his teams at **TV Games, Inc.** and
  **Midway Games** under licence from **Nintendo**; **Off Road Challenge** and **Cruis'n Exotica** are by **Midway
  Games**, **California Speed** by **Atari Games**.
- **[historicalsource](https://github.com/historicalsource/cruisin-usa)** preserved and published Cruis'n USA's
  TMS320C31 assembly source. This repository is a fork of it.
- **[MAME](https://www.mamedev.org)** - **Aaron Giles** and the MAME contributors. Their V-Unit, Zeus and Seattle drivers, CPU cores,
  Voodoo and DCS audio emulation are the foundation of the hardware side and the reference the recompiled code is tested against.
- **[Dear ImGui](https://github.com/ocornut/imgui)**, **[miniz](https://github.com/richgel999/miniz)**,
  **[volk](https://github.com/zeux/volk)** and the Khronos **Vulkan headers**.
- Windows version by **Endprodukt**, 2026, written with [Claude Code](https://claude.com/claude-code).

## Licence

- The code in `pc/` is under the **BSD 3-Clause** licence, like the MAME code it builds on: see [LICENSE](LICENSE).
- Third-party libraries keep their own licences: [pc/docs/release/LICENSES.txt](pc/docs/release/LICENSES.txt).
- The games are **not** covered by any of this. The source code in `original-source/` is (c) 1994 TV Games, Inc.; ROMs,
  names and artwork belong to their owners, and no ROM is distributed here.

This is a fan project, not affiliated with or endorsed by Midway, Nintendo or their successors.
