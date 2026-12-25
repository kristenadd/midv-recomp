# California Speed (Atari Games / Midway, 1998) in MidV Recomp

The Seattle board after MAME's `seattle.cpp` (src/machine/seattle.*): QED R5000 at 150 MHz (src/cpu/mips3/), Galileo
GT64010, the IDE disk from MAME's CHD (src/machine/chd_reader.*, pci_ide.*), 3dfx Voodoo 1 (src/video/voodoo/, MAME's
rasterizer ported), DCS2 sound on the ADSP-2115 (src/audio/dcs2.*), the I/O ASIC and the widget board. MAME-exact: the
same scheduler (src/emu/mame_sched.h); boot, loading and the attract mode give MAME's pictures and the same sound and
disk traffic.

ROMs: MAME's `calspeed.zip` (2.1a) in the ROM folder and its hard disk `calspeed/calspeed.chd` beside it, as MAME keeps
them (`calspeed_chd_path`, settings.h).

## Programs and integration (17 December 2026)

- `California Speed.exe`: a starter like the other games' (`--app calspeed`), icon `assets/calspeed.ico`, made by
  `tools/make_calspeed_art.py` from the user's picture `assets/calspeed-icon.png` (20 December).
- The launcher: "Play California Speed", the game selector, ROM rows with the CHD, DIP switches (boot ROM test 0x0040,
  Obsidian manufacturing test 0x0010), bezel, texture replacement switch, force feedback strength. The launcher's
  pictures (`calspeed-logo.png`, `calspeed-splash.png`) were first made from the game's own attract title by
  `tools/make_calspeed_art.py` (placeholders until there is a marquee).
- The game program: `calspeed_run` (src/main_seattle_win.cpp). Window and window modes, the pace by the Voodoo's
  refresh (60.39 Hz), sound, controls, outputs (lamp0..7, WHEEL MOTOR; game name `calspeed`), the pause menu, F12
  screenshots, the fast power-up ("hide the power-up tests": the board's tests run at full speed behind the loading
  picture until the first picture with colour), test switches as Exotica's (`--shot`, `--shot-frames`, `--shot-every`,
  `--frames`, `--inputs`, `--nvram`, `--hidden`, `--pause-at/-do/-shot`).
- The save: the folder `nvram/calspeed_2_1a` - `nvram` (the CMOS), `ioasic` (the PIC's memory) and `disk.dif` (the
  sectors the game wrote to its disk; MAME writes them into a diff CHD).
- RecompLauncher: input `calspeed`, game `calspeed` (`--play calspeed --rom {input:calspeed}`).

Inputs as MAME's calspeed: SYSTEM coin 1 0x01, coin 2 0x02, start 0x04, test 0x10, service 0x40, volume down 0x800 /
up 0x1000; IN1 radio 0x02, views 1-3 0x10/0x20/0x40, the gear in bits 12-15; AN0 the wheel (0x10..0xf0), AN1 gas, AN2
brake. A game costs three credits on the factory settings.

The MIPS program runs from `modules/calspeed-2.1a.dll`, static and strict (`mips3_recomp_attach`, tools/recomp/README.md):
6000 frames with coin-up, track and car selection and a race: 0 blocks missing, 0 instructions interpreted (89 s wall,
the interpreter 154 s). The PC version's changes are PC hooks (`Mips3::add_pc_hook`) at the entries of the game's
functions, the same with the module and the interpreter.

Checked headless (`--hidden`, an ini with `[ffb] enabled = false`): the attract mode as in calspeed_headless; three
coins, start, track and car selection and a race with gas, steering and brake (frames 1900..6000).

## The game's code (2.1a, found in RAM after loading)

- **Projection** `0x80024A10` (`set_projection`): f12 the horizontal slope (tan of half the field of view, 1.0: 90
  degrees), f14 near, a2 far (float bits), a3 the x offset, 16(sp) the y offset, 20(sp) the width (512), 24(sp) the
  height (384). It writes the block at `0x806DD538`: +0 x slope, +4 y slope (0.75), +8 / +C 1/(slope^2+1) for x / y,
  +10 near (-1), +14 far (-524288), +18 / +1C scale x / y (256), +20 / +24 centre x / y (256, 192). The game calls it
  at the start of every 3D picture.
- **Vertex transform and screen test** `0x8004E344` (the object loop) and `0x8004E5xx`: view-space x, y, z (z negative
  into the screen), outcodes against x slope * z, y slope * z, near and far; screen x = -x / z * scale x + centre x,
  snapped by adding and subtracting 1048576. Polygons are clipped by the game; the Voodoo's clip rectangle is 0..512.
- **Widescreen** (to be wired in as a PC hook, mips3): at the entry of `set_projection` multiply f12 and the width at
  20(sp) by A = (shown aspect) / (4/3) and take (A - 1) * width / 2 from the x offset (a3). Scale, centre and the
  vertical slope stay as they were; the game then sends x from 256 - 256 A to 256 + 256 A. Tried in a test tool (16:9,
  A = 4/3): triangles from -85.3 to 597.4, the game runs on. The GPU renderer draws the margins.
- **Objects**: `draw_object` `0x8004EF44` (a0 the object - a "Polyset" node of the scene, a1 its position) sets the
  current object (`0x806DD4F0`: +0x70 the number of points, +0x7C the number of polygon lists, +0x80 the lists, 12 bytes
  each) and asks `0x8004C4C8` whether it is seen: its bounding sphere (radius at +0x34) against the view's planes
  (`0x80052754`), which take the slopes and 1/(slope^2+1) of the projection block - so the widescreen change widens this
  test too - and the near and far planes (far -524288). No distance limit was found: what is drawn is what the track
  has loaded. Doubling the float constants the code loads by absolute address (129090, 13771, 7950, 3421) changed
  nothing measurable. A draw distance setting has nothing to lengthen unless the track's loading is found.
- **The cars' level of detail**: `draw_car` `0x8004F214` (a0 the car's record): up to four levels at +0x40 + 0x40 i
  (+0 the body, +4 / +8 two more models), the level's distance at +0x7C + 0x40 i (the player's car 165, 246, 301, 3000;
  the others about 196..554 and 4300). It takes the first level whose distance lies beyond the car's depth (+0x1A0);
  read from each car's file at loading (`0x80023D9C`, "Too Many LOD Levels In Car"). `Seattle::hook_draw_car` makes the
  first level's distance endless while `no_lod` is on and gives the game's own back when it is off.
- **The car** (force feedback, src/machine/seattle_telemetry.cpp): the pointer at `0x80491740` (0x804B0A80); the
  record's layout is written at the top of seattle_telemetry.cpp.
- **Whether the player races** (`Seattle::racing`, for the overclock, the HUD spread, the Modern force feedback and
  recomp.log's race lines): the game's phase `0x80701D80` is 11 (the start lights), 12 (the race), 13 (out of time) or 15
  (over the finish line); the attract mode with its demo race is 0 to 2. Checked on all 14 tracks and in continued races
  (19 Dec 2026). The words used before fail on some tracks: `0x806E1DF8` == 3 with `0x806E3C70` set is never true on
  Monterey Bay, Highway 1, Yosemite and Mt Shasta and comes only 25 to 40 s into the race on San Diego and Mojave Desert
  (no picture every frame, HUD in the middle, no Modern force feedback). Checked on a drive: speed
  against the dashboard (180 mph at frame 3700), steering left raises the heading, right lowers it, sand (kind 0x08)
  and grass (0x02) beside the road, a spin and three knocks.

## The GPU renderer (src/video/voodoo_gpu.*, 17 December 2026)

`VoodooGpu` is the Voodoo's draw sink (src/video/voodoo/voodoo_sink.h): MAME's rasterizer still draws the frame buffer
(the game and the comparisons with MAME see the same machine), and every triangle, fastfill and LFB write is drawn
again by the video backend (OpenGL and Vulkan, `voodoo_*` in video_backend.h) at the internal resolution, on pages of
its own: one per colour buffer, one depth buffer. `kVoodooFrag` (shader_src.h) is MAME's pixel pipeline per pixel: the
planes from vertex A as the rasterizer iterates them, the TMUs' memory as a texture (every format, the palette and NCC
lookups, point and bilinear filtering, the LOD, the texture combine), the colour combine, chroma key, alpha mask and
alpha test, the depth (Z or W, the bias), the fog table, the blend; the depth test and the write masks are the
GPU's. The CPU's LFB pixels are put on the page from the frame buffer in drawing order, and the picture goes through
the Voodoo's gamma table (`clutData`) as MAME's screen update does it.

- Use: `vgpu.set_margin(m); vgpu.texrepl.configure(cfg); vgpu.attach(backend); vgpu.texrepl.load(backend);
  voodoo.set_draw_sink(&vgpu);` then at each frame's end `vgpu.latch(voodoo, w, h)` before `backend->present`. Above
  1x the bilinear filter takes all 8 bits of its fractions and the LOD the finer pixels'.
- Widescreen: triangles over the whole 4:3 picture without depth test (backdrops) and the clip rectangle when it is the
  whole screen reach over the margins; what the game sends beyond 0..512 (the `set_projection` hook above) is drawn
  there. `set_hud_spread` / `set_hud_shown`: the 2D pieces in the outer thirds move out while the game program says a
  race's HUD is up.
- Textures: export to `textures/calspeed/dump` (`tex_<hash>.png` of LOD 0 as the rasterizer decodes it, the hash of the
  texels, format, size and the palette or NCC table, written once unchanged for 30 frames; `pictures.txt` lists place,
  format and size), replacement from `textures/calspeed/replace` (any size, own mipmaps; the texture's own texels keep
  the chroma key).
- Test: `calspeed_headless --gpu S [--gpu-margin M] [--gpu-backend gl|vk] [--gpu-dump DIR] [--gpu-replace DIR]` in a
  window that is never shown; each shot writes `csgpu_<frame>.png` and the difference to the machine's picture. At 1x,
  every 300th frame of 0..5400 (boot, attract, race, high scores): mean difference 0.0..2.3 of 255, at most 0.01 % of
  the pixels more than 24 apart, OpenGL and Vulkan alike. 2x / 4x: sharper edges and textures, 2D text and HUD in place.
- Blend (17 Dec): the shader blends as MAME's `alpha_blend`, reading the page from a copy made before each blended
  draw (`GpuVoodooBatch::dst_*`; VoodooGpu starts a new batch when a blended triangle's box overlaps the batch's, so
  stacked layers see each other): the destination as RGB565, the alpha dither subtraction, the (a + 1) / 256 steps,
  the result dithered to RGB565 (4x4 / 2x2, per arcade pixel, so the same at any scale). This is the violet, grainy
  dust and tyre trails; at frame 4500 of the test race the dust area (x 180-215, y 315-335) differs from the CPU
  picture by 0.29 of 255 on average (10.3 before), OpenGL and Vulkan alike.
- Not as the Voodoo (with no_dither off): no dithering of what is drawn without the blend (the GPU keeps 8 bits a channel there; the
  destination is read back as the nearest RGB565), the stipple's rotation by column, depth
  compared with `zaColor` (`depth_source_compare`) not done, LFB writes of depth not drawn, a fastfill clears colour and
  alpha together in Vulkan.

## The game program's enhancements (17 December 2026, checked headless)

- GPU renderer (OpenGL, Vulkan) in `calspeed_run`: internal resolution and supersampling as the other games, the
  margins of 16:9 / 21:9 with "real widescreen" (`wide_margin_for`: 86 / 192 columns, the game's projection widened by
  `Seattle::set_wide_columns`), HUD spread while the race flag (0x806E3EF4) is 1, texture export / replacement under
  textures/calspeed, bezel, the options menu over the game (OpenGL) or in its window (Vulkan, CPU). Checked: 16:9 and
  21:9 races (the world fills the margins), 182 textures exported, the pause menu.
- Black margins for 4:3 pictures (18 Dec 2026, the user): in 16:9 / 21:9 the title, the high scores, the logos, the
  menus and the boot and service screens (pictures the CPU writes, LFB) kept the last 3D picture's sides or the grey of
  the game's fill in the margins. (Since 19 Dec judged by area: see "Faults after the first long drive".) A shown page with no triangle in the margins since its last fill over the whole width
  or its last 2D picture over the screen (`VoodooGpu::latch`, `m_margin_drawn`) has its margins made black after the
  gamma table (`voodoo_latch` black_margin, in the latch shader of OpenGL and Vulkan): the game's own black is a dark
  grey (28) through that table, in MAME too.
- No LOD (`[video] no_lod`, `--no-lod 0|1`, `--no-lod-from <frame>` for tests): every car at its first model and at
  any distance (past the last level the game drew none). More cars and detail cost the board's CPU more than its frame
  (40 % fewer pictures at the board's clock): `Seattle::auto_overclock` gives the MIPS twice its instructions while a
  race runs with a change on (`Mips3::overclock_q4`: each block's cycles partly back to the slice; 1.5 times was enough).
  The Voodoo with it: the pixels of the widescreen's margins take none of its time while the overclock is on
  (`voodoo1_device::set_pixel_time`, 512 / the widened width; see "Performance").
  With the change on the game's timing shifts a little (the chip has more to draw), as any extra drawing would.
- Speed (race, 16:9 2x, no_lod, overclock): the machine 8.9 ms a frame (was 19 ms). Found with a sampling profiler:
  - the GPU renderer compared the whole 4 MB of texture memory at every texture upload (60 % of the time): the device
    now says which rows a write lands in (`voodoo_draw_sink::texture_written`), only those are compared;
  - the board's own rasteriser draws nothing once the game runs with the GPU renderer
    (`voodoo1_device::set_software_raster`, pixels still counted for the chip's timing; the power-up's self test reads
    its pictures back, so it draws until the game's first picture with colour). 4500 frames: pictures identical.
- 4x / 8x at 21:9 (race): 9.2 / 14.8 ms a frame unpaced, of it the present (GPU) about 1 / 6 ms.
- The blended dust and tyre trails: the shader blends as MAME does, in RGB565 with the dither (see the GPU section).
- Smooth colours (`[video] no_dither`, Modern on, Original off; launcher "Corrections to the original picture";
  `--no-dither 0|1` for tests; GPU only): the blend at 8 bits a channel (no RGB565, no dither subtraction, no dither
  of the result) and the LOD's dither replaced by its mean (120); triangle word 62 bit 0, `VoodooGpu::set_smooth`.
  Measured at 4x in a race: the dot pattern on blended surfaces (the car's grilles, dust) gone, the 16x16 block
  averages 0.2 / 255 from the dithered picture; Vulkan and OpenGL identical.
- The sound program (DCS2's ADSP-2115) static and strict from the same module since 17 Dec evening (the recompiler
  writes `p_dcs_*.cpp` as for Exotica; `Seattle::dcs()`; recomp.log's end line counts its blocks). Checked:
  calspeed_headless interpreted against `RECOMP_DLL=... STATIC=2`, 3600 frames into a race, frame and RAM hashes
  identical; 6000 frames in the game program: 20693 blocks from the module, none translated or interpreted.
- Calibration: the game calibrates at every power-up ("PRESS GAS / BRAKE TO CALIBRATE", "TESTING STEERING WHEEL",
  hidden behind the loading picture) and keeps nothing of it: a fresh save with and without the pedals pressed in
  that time gave identical CMOS and PIC files and the same speed at half throttle. The wheel stands at the centre
  during it (no input is read then) and the force feedback starts after it. Nothing to add.

- Widescreen fixes (17 Dec, late; the user: "HUD zur Seite", "Striche am Boden", "Schnittkanten auf der Map"):
  - HUD spread: the game draws its HUD with the depth test on and "always" (fbzMode 0x0B07F9), its world with "less";
    only those triangles move to the edges. Without the depth test (0x0A0321) it draws the tyre tracks and dust on the
    road: moved as "HUD" they were the dark wedges and bars in the margins - they stay where they are now.
  - Seams on the map and selection screens: the game lays the tiles of a picture a fraction of a pixel apart; at 1x the
    Voodoo's coverage closes the gap, above 1x it was a line. A 2D triangle (drawn over everything, axis-parallel
    sides) is put on the pixels the Voodoo covers (MAME's round_coordinate), and its values are taken inside them
    (triangle words 62 bits 1-21, 63; the shader clamps). Pixel values are taken half a pixel of the page before the
    centre (half an arcade pixel before; since 19 Dec for these 2D pieces only, a 3D triangle's again half an arcade pixel), the y origin's direction respected. Only 2D: a 3D triangle snapped alone
    left small gaps beside its neighbours ("kleine Striche überall", fixed the same evening).
  - Checked: map frame 2300 at 1x (identical to before), 2x, 3x, 4x, 8x, 4:3 / 16:9 / 21:9, supersampling, OpenGL and
    Vulkan (3x: at most 3 / 255 apart, 8x identical): no seam lines; race frames 4000 / 6000 at 16:9 and 21:9: tracks
    whole, HUD at the edges.
- Speed of the GPU renderer (race, unpaced, vsync off, 21:9): 411 triangles and 138 draws a frame (recomp.log's
  "graphics" line). The machine 4.8 ms a frame; the GPU's own time almost all in the Voodoo shader: 12 ms at 8x,
  about 1.7 ms at 3x. A blended draw no longer copies the page under it in OpenGL (`glTextureBarrier`, the page read in
  place; the triangles of a draw never cover one pixel twice - tested exactly per triangle now, not by the box: a
  quad's two halves stay in one draw): 8x present 51 -> 43 s over 9700 frames, pictures identical. Vulkan (17 Dec,
  late): no copy either - the Voodoo pages have a render pass of their own (`voodoo_render_pass`) with the page also
  the subpass's input attachment (`subpassLoad` in kVoodooFrag, layout general throughout); 8x 21:9 present over 6000
  race frames 19.6 -> 16.4 s (OpenGL 21.9 s), pictures identical to before and to OpenGL (race 8x, map 3x).

- Depth floor (17 Dec, night; PERFORMANCE.md "Both renderers"): kVoodooFrag writes each pixel's depth itself, so the
  card ran the whole Voodoo pipeline for pixels the depth test then threw away. Now each triangle carries the depth no
  pixel of it is nearer than (`VoodooGpu::triangle`: from the W or Z plane at the corners, a pixel and a half of slope
  and two steps to spare; 0 where the depth is not monotonic), the vertex shader gives it as the triangle's depth and
  the fragment shader promises not to go below it (`layout(depth_greater)`, and `max()` with it): hidden pixels are
  dropped before the shader. 8x race, 6000 frames: 107 -> 123 frames a second in OpenGL, 113 -> 129 in Vulkan;
  pictures identical at 1x, 3x 4:3 and 8x in both.

## Service mode (18 December 2026)

TEST (SYSTEM 0x10) brought a grey screen that stayed - in MAME too with some saves, about 9 s with MAME's own. The
service mode's wait for the beam (`0x800A6A58`) reads vRetrace twice and goes on only when the two reads differ past
line 388. MAME counts 2 cycles for the read: a loop of 10 cycles, a line of exactly 600 loops, and every change of line
fell between two loops, never between the two reads, until an interrupt moved the phase. The read now takes 100
cycles (`voodoo1_device::set_vretrace_cycles`, about 0.7 us: R5000, GT-64010, PCI, the Voodoo): the test menu is up
about 8 s after TEST, with any save and also pressed right after the power-up. The other places that read vRetrace
(the power-up's frame measurement) run as before; attract mode and races checked.
`calspeed_headless --test-at N [--test-len K] [--nvram DIR]` replays it.

In the game program the screen still stayed black after TEST (the user, 18 Dec 2026: "das testmenü kommt immer noch
nicht ... dann schwarzes bild"): the headless tool always rasterises, the game program switches the board's
rasteriser off once the game runs (the GPU draws). The service menu's tests read the chip's pictures back, as the
power-up's do. Now TEST switches it on again (`calspeed_run`, the press of SYSTEM 0x10), off again once the game's
colourful pictures are back. Checked in the game program (Vulkan, the user's settings): TEST held 3 s in the attract -
black for about 4 s, then the SELF TEST menu; a press of 0.1 s - a dark picture for a moment, then the attract again
(the game wants it held, as the user says the original does). Before: black with any length.

Then START on ADJUST VOLUME stopped the game (the user, 18 Dec 2026: "the sound program's code at 03C4 has no block in
the module"): the module's run (`platform/recomp_make.cpp`) went only through the boot and the attract, and the service
menu's tests run code of the sound program the game never runs otherwise (the test tones, the DCS's own self tests:
about 400 blocks). The run now takes a tour of the menu from frame 3000 (`calspeed_headless --service-tour F`, 8800
frames): ADJUST VOLUME (both volumes up and down, saved), SOUND TESTS: the speaker test and the hardware test ("All tests
passed"). The hardware test boots the sound board with its own tests: the search for the sound program's code in memory
(`adsp21xx_device::recomp_follow`) runs before the tour as well, or the module lacked code a race runs (03C1, seen in
the first try). Checked strict (STATIC=2) with the new module: a race to 6000 frames, the tour with MAME's save and the
factory one, START on ADJUST VOLUME, 12000 frames of attract, the STATISTICS pages - nothing translated, nothing
missing. The other menu items (options, controls, memory, disk, network, clock, monitor tests) were not run strict. In
the menu IN1 0x10 (ROAD CAM) moves up, 0x40 down, 0x02 (RADIO) goes back.

## Game options in the launcher (18 December 2026)

The launcher's Game page for California Speed has the GAME OPTIONS and COIN OPTIONS of the service menu (free play,
prices, difficulty, people, girls, language, movie, speed display, steering feedback, high score clearing, contest,
unit number for link). `[adjustments_calspeed]` keeps them by name; the game program writes them into the save's CMOS
before each start (`machine/calspeed_options.h`, also the layout):

- The adjustments are one record of 0x5C bytes, at CMOS word 0 and again at word 100, one byte a word, with a Hamming
  code over them (8007D04C reads it, 8007B648 loads the RAM copy at 80485978). Adjustment n (8007BA24, table at
  800EE328) is a run of nibbles of the record read as one little-endian number: 20 the coin options, 22 the game
  options, each a word of bit fields. The menu tables name each field by a byte before its title (first bit * 8 +
  width) and mark the factory value with "*".
- Checked headless: the options written into a save decode in both copies with the new values and the rest unchanged;
  with free play set the attract mode shows FREE PLAY. A new save has no record before the game's first start: the
  options go in at the start after.
- Above them on the page: "Frame rate in the race" (`[game] calspeed_full_rate`, "Performance" below).
- `calspeed_headless --options key=value,...` writes them for tests, `--nvram-out DIR` keeps the save at the end,
  `--inputs FILE` replays an input script (the game program's format).

## Linked play (18 December 2026)

The widget board's Ethernet (SMC91C94) is the chip of MAME's, on the room's transport of the other games: see
NETWORK.md, "California Speed". Two linked boards reached a linked race in the test tool and as two game programs.

## Performance (18 December 2026, evening; the user: "die ist echt schlecht ... das sollte definitiv besser laufen")

Measured with the user's build (RELEASE of 18 Dec) and settings: Vulkan, fullscreen 3440x1440 at 60 Hz, internal scale
4, 21:9, VSync, no_lod; i5-13600K, RTX 3060. Scripted sessions (coins, start, full throttle) of up to 23500 frames, the
same in a hidden window without VSync for the machine's own numbers. Three faults, each corrected:

1. **The renderer's list of blended triangles was never emptied** (`VoodooGpu::flush`, `m_blend_tris`; in since the
   per-triangle overlap test, 02ffc05). It grew by every blended triangle ever drawn - 3.3 million after 16000 frames -
   and each new one was compared with all of them: up to 19 million comparisons in a frame, 109 frames of 30 to 84 ms
   in 16000 (the first after about 40 s, then more and longer the longer the game ran), and a triangle over one of an
   earlier frame started a batch of its own (188 batches a frame, now 70; the card's time for a race frame 4.2 ms, now
   3.1). Emptied with the batch now: no frame's renderer part over 1.6 ms. 32 pictures of a session identical.
2. **The race was known only in a game started from the attract mode.** `0x806E3EF4` stays 0 in a race continued
   after "out of time" (the session's second race, frames 8408 to 19510): no overclock there - the game drew 19 to 26
   pictures a second instead of 30 - the HUD in the middle of the wide picture, no Modern force feedback, no race lines
   in recomp.log. `Seattle::racing` (above) holds in every race: three races of a session, each from eight frames before
   its start lights to its end.
3. **The widescreen's margins cost the Voodoo's time.** The chip takes a clock (50 MHz) per pixel; at 21:9 a picture
   has 1.75 times the pixels, which alone took longer than a frame: one race picture in seven stayed three frames (20 a
   second). While the overclock is on the margins' pixels take no time (`set_pixel_time`).

The game's own picture rate - the frames each picture of a race stays, counted by the screen clears - is not fixed at
two: the game draws as fast as the board lets it, and its timing follows the clock (the same timer and place at the
same frame with 30 and with 50 pictures a second).

| | 1 frame (60/s) | 2 frames (30/s) | 3 frames (20/s) | the machine, a race frame |
|---|---|---|---|---|
| MAME 0.289, calspeed as it is (tools: a Lua script comparing each frame's screen) | 2.8 % | 91.5 % | 5.5 % | |
| here, the cabinet's settings (4:3, the board's clock) | 8.7 % | 88.6 % | 2.6 % | 6.1 ms |
| 21:9, no_lod, CPU 2x, before | 0 % | 86.4 % | 13.5 % | 8.1 ms |
| the same, a continued race, before (no overclock) | | 0.32 to 0.44 pictures a frame | | 6.7 ms |
| 21:9, no_lod, CPU 2x, the margins free (now) | 24.4 % | 75.5 % | 0 % | 9.2 ms, 99 % under 14.4 |
| tried: no pixel time at all, CPU 2x | 74.4 % | 25.6 % | 0 % | 11.5 ms, 0.14 % over 16.6 |
| tried: no pixel time, CPU 4x | 100 % | 0 % | 0 % | 13.9 ms, 17 % over 16.6 |

So 30 pictures a second is what MAME's model of the board gives, and this port gives the same. Checked against MAME's
source of December 2026: src/video/voodoo/voodoo.cpp is MAME's in everything that concerns timing, the vsync counter's
correction of April 2022 (996640946) included; MAMETesters 08810 (open, compared with a board) reports California
Speed in MAME at a higher picture rate than the board's, not a lower one.

After, with the user's settings in fullscreen, two races (8253 race frames): every picture on the display for exactly
one refresh (8253 of 8253; before 4149 of 4153 in the first race alone), the machine's longest frame 17.4 ms (20.2),
the loop's 19.1 ms, the card 32 % busy.

Where a race frame's time goes (sampling profiler, CPU 2x): the module's code 47 %, `Mips3::run` 19 %, `find_block`
5 %, the scheduler's `local_time` 3 %, the Voodoo device 9 %, the GPU renderer 3 %. Tried and not kept: the overclock's
give-back without the division (9.33 and 9.34 ms a frame).

### A picture every frame (18 December 2026, night; the user: "es muss doch mit einem Recomp möglich sein, dass wir es auf 60 Frames bekommen ... auch bei 21:9 mit 4-mal interner Auflösung")

**The setting** (`[game] calspeed_full_rate`, the launcher's Game page "Frame rate in the race"; on in Modern and by
default, off in Original; `Seattle::full_rate`, `--full-rate 0|1`): while a race runs (`Seattle::racing`) the board
works four times as fast between two refreshes - the CPU's instructions (`Mips3::overclock_q4` 16) and the Voodoo's
time for everything it works off (`voodoo1_device::set_work_time(1, 4)`: triangles, their set-up, fills, the FIFO's
rest) - and the game finishes a picture before every vblank. The refresh, the timers and the game's own clock are the
board's: the race is as long as before. Off: the behaviour above (twice the CPU with a change on, the margins free).
Why four, measured over the scripted race: CPU and Voodoo at three times 99.6 % of the pictures in one frame, at four
100 %; at six 99.9 % and at eight 100 %, with single machine frames of 23 and 32 ms. The CPU alone at four times with the
Voodoo's time as it is: 46 %; the Voodoo's pixel time gone and the CPU at twice: 74 %.

**What made room for it: the MIPS recompiler** (`mips3_recomp.cpp`, its head comment; tools/recomp/README.md). At four
times the clock a race frame runs about 700000 blocks, 10 million instructions; the module of 17 December needed
13.9 ms for it, with one frame in six over the 16.6 ms there are. Three changes that leave what the program does as it
was ("Checked" below):

1. **Blocks go on by themselves.** A block that ends with a branch or jump to a beginning in its own chunk continues
   there with a goto when the run loop would start that block next anyway (cycles left, no interrupt to look at, the
   target found in memory before and without a hook: a flag per block, `Mips3::Block::chain`, `block_chain`). 13.9 ms
   to 11.7 ms.
2. **Ways in only where blocks begin.** Every word of the code had been a `case` of its chunk's switch, so the
   compiler could keep nothing in a register from one instruction to the next. Now a chunk has a way in only at the
   targets of branches, jumps and calls, after every block's end, after a write of a COP0 register, at addresses
   memory holds or the code makes, at the vectors and wherever the recompiler's run began a block; any other word is
   registered as a block without a function and the interpreter runs it if the program ever begins there.
3. **Loads and stores without a call.** One table per direction from virtual page to host memory
   (`Mips3::vr` / `vw`; no entry for devices, write-protected code pages, pages without a mapping) and handlers that
   are a shift, a load and the access (`mips::fast`). An access the table has nothing for leaves the block
   (`R_SLOW`, `Mips3::resume`) and the interpreter runs the block's rest - the same instructions, and the block's
   cycles taken at its end as always, so the device sees the same time. Instructions the recompiler's run saw going
   to a device keep the full handler. With 2: 11.7 ms to 7.7 ms. The module is 46 MB (64).

Found by the picture comparison on the way: the first version took the cycles of the instructions before a side exit
off the count before the interpreter ran the access, so a device read in the middle of a block saw a time a few clocks
later than in a block that runs through. The race at twice the clock went another way after 6500 frames (the cabinet's
settings not at all). The cycles now ride in `resume` and are taken at the block's end.

**Checked** (hidden window, the user's settings: Vulkan, 4x, 21:9, no_lod; scripted sessions):
- The module against the interpreter, `calspeed_headless --interp` and `RECOMP_DLL STATIC=2` with `--trace-io` and
  `--frame-hashes`, 6000 frames into the race, three ways (as the cabinet; `--no-lod`; `--no-lod --full-rate`):
  the picture and the RAM of every frame and 1.19 million lines of sound and disk traffic identical each time, 0
  blocks missing.
- With the setting off, against the build before the recompiler's changes: 16 of 16 pictures of 15500 frames
  identical at 21:9 with no_lod (5570777893 blocks in both) and with the cabinet's settings (3139402127 in both).
- With the setting on, 15500 frames: 11237 race pictures a frame apart, none two; twice the same run, 16 of 16
  pictures identical. At the game's pace: the machine 8.1 ms a race frame on average, 99 % under 11.6 ms; the card
  6.1 ms a picture (99 % 7.6, longest 11.7; RTX 3060, 3580x1536 internal). 4:3: 10868 pictures a frame apart, the
  machine's longest frame 13.8 ms.
- 36000 frames with three stretches of racing on two tracks (16727 race frames): 16723 pictures a frame apart, 0
  blocks missing; the machine 7.7 ms on average, 99.9 % under 14.6 ms. The fullest scenes (the second track's grid,
  3300 to 3500 triangles) take 14 to 15 ms; one frame 73 frames into the second race took 17.6 and 18.0 ms in two runs.
- Blocks finished by the interpreter (recomp.log's end line): 7562 in 15500 frames with the setting on, 69258 with
  the cabinet's settings, of 9.5 and 3.1 thousand million - accesses the short handlers have no entry for (a device
  the recompiler's 3000 frames had not seen that instruction reach, a store into a page that holds code).
- The race with the setting off costs less than before as well (hidden, 21:9, no_lod, twice the clock): 99.6 % of the
  machine's race frames under 8 ms, the longest 11.9 ms (before 9.2 ms on average, 99 % under 14.4).

Not measured: the fullscreen run on the display with the setting on (the one-refresh-a-picture count of the section
above was taken at twice the clock). The machine frames of a paced hidden run while the PC was in use had one stretch
of 0.7 s with everything on the main thread at half speed (16 frames of 17 to 21 ms; not there in the unpaced runs of
the same frames): the thread on a slower core, not the game.

recomp.log's race lines have one more: "frames from one game picture to the next" (the GPU renderer's fills).

`--perf` works in California Speed's program as in the others' (perf.h, calltrace.h): `perf_spikes.log`
(`--perf-log`), `--perf-csv`, `perf_calls.log` (`--call-log`, `--call-ms`); "gpu feed" is the time inside the GPU
renderer's sink (`VoodooGpu::set_timing`), "main cpu" the rest of the machine's frame.

### Where a race frame's time goes with a picture every frame (19 December 2026; the user: "Finde Moeglichkeiten fuer einen spuerbaren performance boost. Tiefes Debugging.")

Looked for: one more change that is felt. Found: none at the user's settings on this PC - the list below is what is
left, each part small. Measured hidden (Vulkan, 4x, 21:9, no_lod, the setting on), the session of three races.

- **The whole session:** 28700 frames (three races, menus, loading) - one machine frame over 16.6 ms, in the power-up.
  Race frames: 4 to 8 ms 7250, 8 to 12 ms 9138, 12 to 16.6 ms 187, the longest 16.0 ms.
- **The main thread, with the callers of every sample** (`--profile`, below; first race, 3900 frames; shares of the
  time the thread works, the pacing's sleep left out): the machine's frame 79 %, of it the MIPS core 72 % - the
  module's own code 37 %, device writes 22 % and reads 7 % (all the Voodoo: the register's work in the FIFO 14 %, of it
  the triangle 9 % with the GPU renderer's part 5.6 %; the chip's clock, FIFO and address decoding about 12 %), run
  loop and block search 6 % - the sound CPU 4 %, timers 3 %; outside the machine the present and the pacing's clock.
- **The game's instructions** (`calspeed_headless --interp --profile-from`, 1500 race frames, by function): the
  object pipeline at 8004E344 19 %, the copy routine at 8007FF40 17 % (4900 calls a frame, a megabyte), the palette
  load at 800C7E34 9 % (127 palettes a frame: 32500 writes to the Voodoo, nearly half of all device writes), triangle
  set-up 8004DE48 and 800CD460 13 %, the depth sort (800D9994 with its compare 8004BD7C) about 10 %. The wait for the
  Voodoo (status reads at 800C62D8, 4900 a frame) is under 2 %: the board stalls the CPU while the chip is behind, so
  waiting costs nothing.
- **Slow cores** (i5-13600K, the process held on the E cores by its affinity): the machine 1.78 times as long, 773 of
  4115 race frames over 16.6 ms. Left to Windows 11 the thread never ended a race frame there: hidden window, twelve
  busy processes beside it, idle priority (recomp.log's new race line, `platform/cpu_cores.h`). With the busy
  processes the frames are longer all the same (most 8 to 12 ms instead of 4 to 8). A preference for the fast cores
  (CPU sets) was built and taken out again: nothing to measure.
- **Built and measured after that** (the user: "Baue und teste deine Massnahmen"; unpaced hidden runs of 6500
  frames, the machine's time of all of them: 34.1 and 34.3 s before). The estimates of 19 December morning (four parts
  of 6 to 25 %, 8 ms to 5 ms) were wrong: one part holds, 4 %.
  1. **The copy loop, kept** (`Seattle::fast_copy`, `hook_copy_loop`; `calspeed_headless --no-fast-copy` runs every
     turn as code). The routine at 8007FF40 copies eight bytes per turn of a six-instruction block at 8007FFFC. A hook
     before that block does the turns the run loop would start one after the other anyway - both sides plain memory
     (`Mips3::vr` / `vw`), the count not below zero before each - as one host copy, in the loop's order where the
     ranges overlap, and leaves t0, a0, a1, t1, the cycles (`block_end`'s account: a block of n cycles takes 4n of the
     count's q4-ths) and the block count as after them; the last turn is the game's code. 32.7, 32.9 and 32.8 s: 4.1 %
     less. Checked: 6000 frames with `--no-lod --full-rate` against the build before - every frame's picture and RAM
     the same, 2494136874 blocks in both; 6000 frames as the cabinet with and without the hook - pictures, RAM and
     1186434 lines of device traffic the same, 1063408754 blocks in both; the game program's seven pictures the same.
  2. **The Voodoo's write path, nothing to gain.** A race frame writes 88600 registers (the grid; counted) and 2400
     texture words: the path costs about 15 ns a write with the chip's work in it. The device's and the scheduler's
     time functions in the header (no call): 33.0 and 33.8 s, no gain, taken out.
  3. **The recompiler, nothing to gain.** The assembly of the hot chunk (zig -S) shows the guest's registers and
     the page table in host registers already, 8 to 10 host instructions for a guest one - the premise was wrong. Tried
     in its place: the run loop starts 222000 blocks a frame (a quarter of them the depth sort's compare, called
     through a register, and its returns), so a chunk called the next block's function itself at an end that leads out
     of it (the core's block cache, a tail call; ABI 3, the module 54 MB). Same pictures and block count, 32.2 and
     32.9 s: under 1 %, taken out - the cost of such a step is the indirect jump, which stays.
  4. **The GPU renderer's part on a thread of its own, not built.** It is 9 % of the machine's thread (about 0.5 us
     a triangle). The backend is used by one thread, so the present, the latch and the overlay would have to move to
     that thread as well, and the pacing by the buffer swap with them: too much risk for the 60 Hz pace for a gain
     nobody sees.

`--profile <from>,<to>` (the game program; `--profile-out <file>`, profile.txt beside the program): the main thread
sampled between those frames (`profiler.h`), with the callers of each sample: functions by their own time, source
lines, functions with what they called, and the callers of the functions with the most samples. The module has no
symbols: a sample in it is named by its chunk, "chunk 8004E558" (`Mips3::chunk_functions`).

## Faults after the first long drive (19 December 2026, the user's list)

- **Coloured shadows of distant cars, lines over trees** ("bunte schatten auf entfernung", "oben einen strich drüber"):
  the GPU renderer took a 3D triangle's values half a pixel of the page before the centre, so at 4x every texture lay
  0.375 arcade pixels off. A distant car's shadow lies in the atlas beside red and green digits, a tree's top beside
  the foot of its trunk. The game's start values are made for the arcade pixel's centre: 3D triangles take half an
  arcade pixel at any scale now, only the snapped 2D pieces half a page pixel. One kind of tree in Santa Cruz has its
  top corners 1.3 texels past the picture in the model itself: above 1x a chroma-keyed triangle that goes 0.25 to 2
  texels past a repeat is kept inside its texture (word 62 bits 2, 3, word 63). Mean difference of 4x to the machine's
  own picture 6.3 -> 4.6 of 255; 1x identical to before (27 pictures); Vulkan and OpenGL identical at 4x.
- **The sky trembles** (second track): the far edge of the sky is almost infinitely far away, and the Voodoo's register
  cuts the textures' W off to 2^-32 (`float_to_int64`): one step of dW/dX moved the clouds by 0.37 pixels, differently
  in every picture. Above 1x the GPU takes the float the game wrote (`tmu_setup::exact_*`, `VoodooGpu::set_upscaled`).
  With a picture every frame the corners are also rounded to 1/1024 pixel and not to 1/8 (`Seattle::hook_fine_corners`,
  `hook_fine_clipped`). Second difference of the clouds' place from picture to picture, smooth steering, four places:
  standard deviation 0.22..0.33 -> 0.14..0.16 arcade pixels. Not zero.
- **Crashed opponents fly in jerks**: the game moves opponents 30 times a second and carries only their place on
  in between, by the road speed, which is stale in the air; the turn stood still every second picture.
  `Seattle::hook_car_pose` (with a picture every frame only) carries the turn on for all opponents and the place of a car
  in the air by its own last movement. In a forced crash the turn advances the same amount in every picture.
- **Open sides on the initials, records and track selection**: these screens are drawn from tiles without a fill, some a
  pixel over the edge, so the margins kept the race's last picture. Judged now by the area drawn in the margins
  (`margin_limit`: 10 % of them, 50 % in phase 16, the initials) at the swap (`VoodooGpu::swap`).
- **Force feedback after the race**: `Seattle::racing` stays true for 228 frames (3.8 s) after the finish line.
  `Seattle::race_over` (`0x80701D80`: 15 finish line, 13 out of time; 12 race, 16 initials, 2 records, 4 track
  selection, 11 grid, 9 tunnel) ends the Modern effects and the board's force at once; the vanilla mode keeps the
  game's own force.

Checked: without `calspeed_full_rate` every frame's hash as before (two races of 6000 frames); strict, no block missing;
the game program at 21:9 4x: every race frame a new picture, the machine's longest 13.5 ms.

## Force feedback, the fuller set (19 December 2026; the user: "rasenflächen etc werden nicht erkannt ... hätte da gerne mehr effekte und realismus. f&f macht das echt gut")

Why grass was not felt: no race was recognised on six tracks (above); the ground's kind was compared as a whole byte,
with bits that say other things (0x81 and 0xC1 are road, 0x82 and 0x88 not); and the "off-road" setting of 30 % left
little of it. Flights were never seen either: the ground polygon stays in the record while the car flies.

- **Read** (seattle_telemetry.cpp, the record at its top): the kind's low six bits (road, grass, rough ground, earth /
  gravel, water), each with its own strength, pitch, hardness and weight, the front wheels counting most, one wheel
  beside the road drawing the wheel to it; `+51C` the car on the ground; `+17C` the corners that touch a wall; the
  revs to the limiter (8800; they ended at 7500 before, so the limiter buzzed and the pitch stood still above that).
- **Felt** (`Telemetry::feel`, FfbModern; California Speed only), after The Fast and the Furious in the user's loaders and as
  strong with the settings at their defaults: the engine while driving (revs, throttle, the car's pull; 12 to 50 Hz), each
  gear change, the asphalt's grain, the loose ground's tugs (the game's ground is a flat plane), hard braking, the
  scrape along a wall, light knocks, landings, the tug back onto the road, a stronger revving. Several vibrations at
  once: the strongest whole, the others weaker. A gear counts after a tenth of a second: on loose ground the automatic
  jumps between two gears (349 changes in 56 s); no limiter buzz in the top gear.
- **Checked** headless (`TLOG=<every>[,<from>]` in calspeed_headless: the state and the force): all 14 tracks, every kind but
  0x20; vibration on grass 0.04..0.08 -> 0.13..0.16, gravel 0.06 -> 0.17..0.20, road 0.03..0.07 -> 0.10..0.13 of full force; at
  the limit in 0.1 to 2.7 % of the pictures. The other games' force is the same bit for bit (60000 random states, old
  against new). The game program at 21:9 4x on five tracks: a new picture in every race frame.

## The HUD at the start of a linked race (21 December 2026)

The user (20 December, HUD at the edges, 21:9): at the start the HUD sometimes stood at the 4:3 places first and then
jumped outwards. Reproduced only in a linked race: one picture at the host, four at the guest (two cabinets on one PC).
Alone none in 28 starts looked through frame by frame (16 wheel positions at the track selection, a race after running
out of time). The cause: a linked race has phase 10 between 9 and the start lights (11), the cabinets wait for each
other there with the HUD already drawn; alone the game goes from 9 to 11 some 50 frames before its HUD. The HUD's
shift now follows `Seattle::hud_up` (racing() or phase 10) instead of racing(); racing() itself, and with it the force
feedback and the frame-rate count, is unchanged. Checked: four linked starts and two alone, every frame, the HUD at the
edges from its first picture.

## Shadows without cars, the flag woman, grip lost (19 December 2026, evening; the user's second drive)

- **Shadows without cars**: the game's triangle routine (`0x800CD460`) leaves out every triangle of half a pixel and less.
  With `no_lod` a distant car was its near model of some 150 triangles: they fell away one by one, its shadow stayed.
  `Seattle::hook_small_triangle` lets a car's through down to 1/512 of a pixel (at 1/32 the farthest cars were still
  thin at 4x). The switch decides alone (the user, 20 December): on, the near model at any distance; off, the game's own
  levels (5000 frame hashes the same as before). For a day the far cars took the coarser models from 1000 on, which was
  faster. Cost at 21:9 4x, race frames whose machine takes over 12 ms: San Francisco 32 % (was 11 with the coarser
  models), Highway 1 18 % (was 3); over 16.6 ms at most 19 of some 3270 (Monterey). Still a new picture in every race
  frame on the five tracks measured. Letting the whole scene's small triangles through cost more (4.7 of 11 million).
- **The flag woman** pops up and vanishes inside a wide picture's margin: the game puts her down at x 525, just outside
  the 4:3 screen. VoodooGpu::triangle knows her (one picture of 160 x 160 on the lines 113 to 273, no depth test) and moves
  her out by a margin; leaving, the game moves her 16 pixels every fourth frame, which is spread over the four with a
  picture every frame (measured: 4 pixels a frame both ways).
- **Force feedback**: the engine while driving "feels like a vibrator": about a third of before on the road, half at
  the start lights. Grip lost: the slide counts from 0.07 rad (was 0.15) to 0.32; the tyres' scrub with a judder, the
  countersteer, the snap as they bite again, stronger braking at the limit. The game has no spinning wheels (its revs
  follow the speed and the gear): the spin off the line with the foot down is the force feedback's own.

## On the Arcade1Up cabinet (24 December 2026)

A feasibility check, no port: can the cabinet (four Cortex-A53s at 1.83 GHz, 32-bit Android 10) run the game?
**It runs it correctly, but a race at about a third of full speed.** Not worth a port as things stood
(the next section: a leaner recompiler changes that).

`calspeed_headless` built for 32-bit ARM, with the module of 2.1a built for it too, on one core: boot, coins, track and
car selection and a race with 0 blocks missing. One scripted race on one track; the car spent much of it along a wall.
Full speed is 16.6 ms a frame (60.39 Hz).

| A race frame on the cabinet | Milliseconds (means over a second) |
|---|---|
| with the software rasteriser | 97-143 |
| with it off (`set_software_raster(false)`), nothing drawn instead | 38-54 |
| estimate: Voodoo device, bus and sound on other cores as well | about 31 on the main CPU's core |

Where a frame of about 49 ms goes with the rasteriser off (simpleperf): the game's recompiled code 51 % (25 ms),
`Mips3::run` and `find_block` 12 % (6 ms), the rest the Voodoo device, the bus and the sound. The first two, 31 ms, are
one thread's work: about twice too much even with everything else moved away.

The cause: about 58 million ARM instructions a frame at 1.73 cycles each. The R5000's 64-bit registers take two 32-bit
ones here. The most-run blocks showed no large waiting loop to skip.

Tried:
- A profile recorded on the cabinet (`-fprofile-use`): 2 % faster, the same with `-Os` and `-O2`.
- Half the emulated clock (on the Mac): 8 % fewer blocks, and 27.5 new pictures a second instead of 30.3.

No obstacle: memory (105 MB used, about 450 MB still free) and the disk image (436 MB, on the SD card).

What a port would need, none of it tried:
- First, a recompiler that makes much leaner 32-bit code, for example keeping values known to be sign-extended in one
  32-bit register, and more blocks going on to the next without the run loop. It has to about halve those 31 ms;
  whether it can is open.
- Then the Voodoo device and the sound on cores of their own, an OpenGL ES version of `voodoo_gpu`, an app, the controls.

What the 32-bit build needed (in a test copy only, not in the source):
- `_mul128` / `_umul128` in portable C++ for `mips3_ops.h`: 32-bit ARM has no `__int128`.
- The module generator writes the layout of `Mips3` as the 64-bit host has it, and the loader compares it. The pointers
  `vtlb`, `rfast`, `wfast`, `vr` and `vw` were aligned to 8 bytes so that both agree, and `sizeof(Mips3::Block)` in the
  layout's hash was fixed at the host's 32. A real port should work out the target's layout instead.

## A leaner recompiler for the cabinet (25 December 2026)

An experiment: can 32-bit code from a leaner generator make the game feasible on the cabinet? **Yes for the main CPU
by itself, but not for the whole machine (next section, measured later the same day): 32.9 ms a race frame became 12.2-13.2 ms (slowest second 13.7), of 16.6.** No renderer, app or
controls were made. The generator is behind `RECOMP_LEAN` (tools/recomp/README.md); without it the output is as before.

The limits set beforehand, main CPU (game code, run loop, the core's own functions, hooks; without Voodoo, bus and
sound): up to 11 ms California Speed and San Francisco Rush both realistic, 11-14 ms California Speed only, above 14 stop.

Each step on the cabinet, one core, drawing off, the same scripted race (frames 2519-3400), nothing else running:

| Step (each includes those above it) | Mean ms | Slowest second |
|---|---|---|
| the generator as it was | 32.95 | 34.60 |
| registers in local variables, FPU test once per block, pc only where needed | 21.41 | 22.91 |
| values known to be sign-extended in 32 bits | 21.99 | 23.37 |
| direct test for RAM (not measured by itself) | | |
| accesses from one base register tested together | 21.02 | 22.20 |
| on to the next block without the run loop, within a function | 19.54 | 23.27 |
| the same for routines and calls in pieces of any length | 17.73 | 18.86 |
| routines that call each other in one function (call profile), device writes called directly, idle hooks passed over | 13.47 | 14.41 |
| stack pointer tested once per way in | 13.51 | 14.43 |
| those functions 1200 words at most instead of 4000 | 12.41, 12.15, 12.40 | 13.33, 12.79, 13.59 |

Three other tracks, final version: 12.75 / 13.58, 13.16 / 13.74, 12.92 / 13.72. Runs of the same thing differ by about
0.3 ms, so differences below that say nothing.

| A race frame | Before | After |
|---|---|---|
| MIPS instructions | 1.91 million | the same |
| ARM instructions, main CPU (from counters, about) | 32 million, 17 per MIPS instruction | 13.5 million, 7 |
| cycles per ARM instruction | 2.0 | 1.7 |
| times through the run loop | 59,000 | 14,000 |

No waiting loop worth skipping: about 405 reads of the Voodoo's status a frame, already charged 1000 cycles each.

What did not help:
- ARM instead of Thumb code: 15.50 ms; `-Os`: 14.40 (both against 13.51). The instruction cache is a large part of what is left.
- A mask handing on from block to block which registers are sign-extended: 12.96 against 12.41. Taken out again.
- The sign-extension step alone; stack tests with a fixed margin (the stacks are at the very top of RAM); cutting
  functions at fixed lengths (8 million instructions interpreted).
- From the day before: a compiler profile, 2 %.

Checks against the interpreter on the Mac, final version: the scripted race (4200 frames), the attract mode (5400),
`--no-lod`, `--no-lod --full-rate`, `--no-fast-copy` (3000 each) and three other tracks (3100 each): pictures and RAM of
every frame, device traffic and the RAM at the end identical, 0 blocks missing. **Not 0 interpreted:** about 195,000
instructions a run, nearly all while loading and in the menus, about 2 a frame in the race. Not tested by themselves:
exceptions in delay slots. Under the overclock every block goes back to the run loop: right, but not faster.

What the number leaves out, so what a port has to show first:
- Voodoo device 10-12 ms, sound 5.3 ms, bus and clock 4.8 ms a frame, all on the same core in this test (30 ms a frame
  together). They must go to other cores. The 26,000 Voodoo writes a frame have to be handed over by the main core; that
  is not measured, 1-2 ms would leave 1.5-3 ms.
- The game makes a picture every second frame and its frames are uneven: single ones took 49 ms where the mean was 33. The averages
  only hold with a picture in reserve.
- Drawing with OpenGL ES, heat over a long session, the 10 other tracks and linked play: not measured.

San Francisco Rush and Rush The Rock (MAME 0.289, ROMs and disks checked; nothing ported): the Flagstaff board is as
assumed, an R5000 at 200 MHz (four times 50 MHz), 8 MB of RAM, a Voodoo 1 with two texture units, the CAGE sound board
with a TMS32C031, and an Ethernet chip. A CPU a third faster makes the limit about 10.5 ms rather than 11. Traces of scripted races with
eight cars (two frames at a time, five or six places each):

| | Million instructions a frame, mean (highest) | Jumps, thousands | 64-bit |
|---|---|---|---|
| California Speed, same method | 1.68 (2.23) | 114-236 | 8-13 % |
| San Francisco Rush | 1.50 (1.76) | 113-154 | 0-1 % |
| Rush The Rock | 1.39 (1.76) | 96-151 | 4-6 % |

In proportion that is 10-11 ms mean, at or over its limit, with a heavier Voodoo and another sound CPU. An estimate from few
samples, not a measurement: doubtful, not to be started before California Speed has shown the Voodoo on another core.

## The Voodoo and the sound on their own cores (25 December 2026, later)

The test the section above asked for. **No-go: 20.0-21.6 ms a race frame where 16.6 are needed, 77-83 % of full speed,
and nothing is drawn yet.** This replaces that section's "with little to spare"; San Francisco Rush is not worth starting for
this cabinet either (its main CPU was estimated at 10-11 ms, with a heavier Voodoo). No renderer, app or controls were made.

Main CPU on core 1, Voodoo on core 2, sound on core 3, triangles not drawn, no picture made; scripted race, frames 2519-3400:

| | Mean ms | Slowest second | Slowest frame | Two frames over 33.1 ms |
|---|---|---|---|---|
| all on one core | 28.60 | 34.90 | 65.6 | 100 % |
| Voodoo apart, first version | 28.38 | 32.75 | 59.5 | 100 % |
| Voodoo and sound apart, first version (twice) | 25.01, 24.96 | 30.84, 30.74 | 62.4, 63.5 | 100 % |
| the same, 8-byte items, writes handed over inline, threads that do not sleep | 20.09 | 24.91 | 57.4 | 99 % |
| the same, each side's variables on their own cache lines | 20.13 | 24.95 | 54.9 | 99 % |
| that version without the profiler running | 20.00 | 24.94 | 56.6 | 99 % |
| track w100 | 20.86 | 23.56 | 43.9 | 100 % |
| track w185 | 19.98 | 23.37 | 40.6 | 97 % |
| track w235 | 21.57 | 23.61 | 63.2 | 100 % |

The game makes a picture every second frame, so two frames together (33.1 ms) are what counts: nearly every pair is late.

Where the main CPU's core spends its time (profiler, the four tracks): game code 11.4-11.9 ms, handing over Voodoo writes 3.0-3.5,
bus, clock and the rest 3.0-3.5, waiting for the other two 2.2-3.0. The other cores are not the limit: Voodoo 7.3-8.4 ms of work,
sound 4.4-5.2. Without any waiting it would still be about 18 ms. Only with the hand-over free as well would it be about 15.

How it works (off unless asked for; the desktop programs do not use it):
- Voodoo (`voodoo1_device::set_thread`): each write goes into a ring with its emulated time. The main CPU waits at reads
  that follow new writes (about 120 of 430 a frame), at the device's and the screen's timers, and when a write could stall.
- Sound (`Seattle::sound_split`): the board runs in steps of 200 us, the main CPU sees its state one step late. From
  power-on this fails (the game does not start), so it is only switched on in the race; a port would have to switch it off for every load.
- The headless program: `VOODOO_CORE`, `SOUND_SPLIT` (1 the same model without a thread, 2 with), `SOUND_CORE`,
  `MAIN_CORE`, `SPLIT_FROM=<frame>`, `NOPICTURE`, `AUDIO_OUT=<file>`; a core of -1 is any.

Checks on the Mac, final version: with the Voodoo's thread the race, the attract mode, `--no-lod --full-rate` and track w235 are
identical to the interpreter (pictures, RAM, device traffic); w100, w185 and `--no-lod` were on the version before the
cache-line change. Sound with and without its thread: the same pictures, RAM and traffic. Against the original
sound timing the game is not identical (race clock 0.01-0.02 s off); loudness the same, no dropouts, not listened to. Thread sanitizer: no report.

What could still be tried, none of it measured: the game's display-list writer replaced by native code that hands over whole
triangles instead of 26,000 single writes (hand-over, bus and part of the game code at once). It would have to save
about 5 ms and leave room for the renderer.

## Open

- A picture every frame ("Performance", last part): played by the user on 19 Dec 2026 ("ganz gut").
  The fullest scenes take 14 to 15 ms of the 16.6 ms on this PC (i5-13600K): a slower PC
  will show single pictures twice there. The attract mode and the selection screens stay at the board's pace.
- The main thread is not kept on the fast cores: on an E core a frame takes 1.78 times as long. Seen once (18 Dec, a
  stretch of 0.7 s in a hidden run with the PC in use), not again in the tests of 19 Dec ("Performance"); recomp.log
  counts the race frames that ended on a slower core.
- Single machine frames of 20 to 73 ms in hidden runs while the PC is in use (three in 36000 frames, none at the same
  frames in the repeat): from outside the game.
- Not measured: what the real devices cost the main thread (the tests run with scripted inputs and the force feedback
  off: no device polling, no effect updates).
- Speed at 8x: the Voodoo shader (MAME's rasteriser per pixel) is the cost for the pixels that are seen; the game draws much blended over itself
  (about 200 draws a frame). Each draw is still a render pass of its own in Vulkan: draws to one page could share
  one pass (a self-dependency barrier before a blended draw), not measured as worth it yet.

- Draw distance for the world: the game has no distance limit for objects (far plane 524288, the object test uses only
  the projection's slopes); what is drawn is what the track has loaded. Cars: no_lod draws them at any distance. A
  longer view of the scenery would need the track's loading, not found.
- Linked play: tested on one PC only (NETWORK.md). Four cabinets raced together
  (20 December); two PCs and a linked race's finish are not tried; a ping above about
  300 ms does not link (the game's own start messages give up).
- The launcher's Game page for California Speed was built and not looked at (tests stay headless), "Frame rate in
  the race" on it included.
- Stutter (the user, 18 Dec 2026: "selbst bei einmal in Widescreen hatte ich schon Stottern"; Vulkan 1x 21:9
  fullscreen, vsync): not missing static code (recomp.log: 0 interpreted, 0 missing) and not the machine (8-12 ms a race
  frame, 10 % 12-16 ms, none over the 16.6 ms budget). The pace: the board runs at 60.39 Hz, a 60 Hz display a little
  slower; paced by the board's clock with VSync, the FIFO swapchain filled up and the loop's frames came 10 and 22 ms
  apart in turn. Now (the user: "können wir das Spiel nicht auf 60 Hertz machen ... das sind 0,6 %"): with VSync on and
  a display within 1.5 % of the board's rate one game frame per refresh, the swap is the pace, the sound played at the
  same factor (the game 0.6 % slower at 60 Hz); other rates (120, 144 Hz) and a swap that does not wait keep the board's
  clock (recomp.log "pace:" lines). In Vulkan each present waits until the picture before it is on the display
  (VK_KHR_present_wait, `IVideoBackend::set_pace_by_display`), which also measures it. Measured, 4600 frames with the
  user's settings (race part, 1763 pictures): Vulkan fullscreen every picture on the display for exactly one refresh
  (1763 of 1763), the loop 12-19 ms; Vulkan in a window 1759 of 1763. recomp.log keeps three race lines at the end of
  each run (the machine's and the loop's frame times, the refreshes each picture stayed up in Vulkan).
- OpenGL in exclusive fullscreen still alternates 10 / 22 ms (133 of 1763 race frames over 33 ms); in a window or
  borderless OpenGL is even (1 refresh a picture). The Windows compositor's refresh count says nothing in Vulkan or
  exclusive fullscreen (it reported 2 and 3 refreshes a picture while the pictures came at 60 a second).
- The volume settings and the calibration stay in the game's own menus (not in the launcher's options).
- The module is made by the build only with `CRUISN_ROMS` set (calspeed in the default `CRUISN_MODULES`).
- The force feedback's values are tuned by the recorded drive only, not on a wheel: the heights of the wheels above
  the ground (`susp_dy`, times 8) and the knock threshold (a change of velocity of 10 a frame) may need adjusting.
- The game's own wheel motor (output mode 4) goes to the force feedback inverted (`wheel_force`, MAME's `~byte`): its
  byte grows towards the side the wheel is turned to (measured: wheel right +84, left -86); sent as it was, the menus'
  centring threw the wheel to the stops (the user, 18 Dec 2026). Its scale against the other games is not compared.
- The fuller force feedback is not felt on a real wheel yet: the strengths are calculated after the user's loaders.
  A car thrown over (`+520` == 2) is taken from the opponents' records, not seen on the player's.
- The Modern force feedback's end at the finish line is not tried on a real wheel (19 Dec 2026). In the initials and
  records the game's own small force (-7 / -3 of 126) stays.
- Opponents on the road keep the game's own place between their moves (carrying it on by their last movement was better
  on one track, worse on another); only their turn is carried on.
