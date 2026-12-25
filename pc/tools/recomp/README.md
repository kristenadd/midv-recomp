# The recompilation of the game programs

The programs of both processors are recompiled from the ROMs: the main CPU (TMS320C31) and the DCS sound board's
ADSP-2105. It works like the Namco System 22 recompilations: the code is read from the ROM sets, written as C++ and
compiled when the package is built, and the package brings the result. A game loads it when it starts.

The repository holds no game code. The package does: the `modules` folder is the games' programs in recompiled form.
The ROM sets themselves (graphics, sound, data) are not in it; players bring them.

## For players

1. Put `crusnusa.zip` / `crusnwld.zip` / `offroadc.zip` into `roms\` beside the programs, or choose the folder that holds them in the launcher (one folder for all games). MAME sets work merged, non-merged or split. The
   program runs Cruis'n USA 4.5, Cruis'n World 2.4 or 2.5 (the launcher's choice) and Off Road Challenge 1.63.
2. The game loads `modules\<version>.dll` when it starts. There is nothing to wait for.

`recomp.log` beside the programs gets a line at every start: `recompiled, static: loaded ...` or `translated: ...` with
the reason, and one when a game ends: how many blocks the module lacked. Without a version's module the game still
runs; its code is then translated when the ROMs are loaded, the way the program always ran.

**With its module a game is a static program**: no code is made while it runs (see "The static program" below).

A recompiled block is only used where the ROM in the player's set has the same words as the block was made from. A
module therefore fits every ROM set of its version, and a set with other code simply gets its code translated.

## Building the package

```
cmake -S pc -B pc/build -DCRUISN_ROMS=D:/Mame/roms
cmake --build pc/build --config Release
```

`CRUISN_ROMS` is the folder with `crusnusa.zip`, `crusnwld.zip` and `offroadc.zip`. Zig 0.17.1 has to be in `pc/third_party/zig/` (not
in git: unpack `zig-x86_64-windows-0.17.1.zip` from ziglang.org there). The build then makes
`build/modules/<version>.dll` for the versions in `CRUISN_MODULES` (default `4.5;world-2.4;world-2.5;offroad-1.63`; the list is kept in the build's cache: an older build folder needs
`-DCRUISN_MODULES=...` once) and copies them
to `RELEASE\modules\` in the repository's main folder, where every build puts the whole package, fresh
(`recompile.cmake`, `bundle.cmake`; `CRUISN_RELEASE_DIR`). Measured here: about one
minute for each. Without `CRUISN_ROMS` or without Zig no module is made.

A module is made again whenever the headless tool or the processor cores change, because it belongs to one build of
the program (see "A module belongs to one build" below).

What `cruisn_mkmodule` does for a version (`src/platform/recomp_make.cpp`):

1. The headless tool (`cruisn_headless`) loads the ROMs and starts the machine: 1200 frames without a coin, in which
   the games' own loaders put the programs into memory. Nobody plays. The code is then found in memory ("Where the
   code is" below; the log says `recompiler: code found in memory at 0-B4FF ...`) and every word of it gets a block:
   every place a branch, a call, an interrupt vector or a label leads to begins one, and so does every word left
   over. Data the search ahead took for code is left out (three quarters of the first modules were such blocks).
   `CRUISN_RECOMP_PLAY=1` in the environment makes the tool drive a race as well (4000 frames, the way it was until
   27 November 2026), to compare what runs with what was found. The tool writes each block as a C++
   function (`tms320c3x_recomp.cpp` and `adsp2100_recomp.cpp`, `recomp_write`): as many files for the main program as
   the PC has cores (8 to 24), each with about the same number of instructions, and 2 for the sound program. This
   takes about 9 seconds.
2. Zig compiles the files side by side, `-O2`, for the MinGW ABI, and links them with `compat/cruisn_rc_module.cpp`
   into a DLL of about 45 MB. The recompiler and the compilers run in one job of the system, so they end with the
   tool however it ends.

**A game program can do the same itself.** With `-DCRUISN_BUNDLE_COMPILER=ON` the build also puts the headless tool,
the cores' sources and Zig beside the programs (`compiler\`, about 320 MB). A game that finds no module for its version
then makes one behind the loading picture ("Recompiling the game from your ROMs" / "compiling, 3 of 20"), keeps it in
`recomp\` and loads it at later starts (`src/platform/recomp_build.cpp`). That took one and a half to two and a half
minutes here, which is why the package brings the modules instead. Closing the window ends the attempt with everything
it started.

## What a recompiled block is

A block is a run of instructions from one address up to a branch, a call, a return, or the end of a delayed branch's
three instructions. The blocks of one routine of the game - from an address a CALL names up to the next such address,
48 blocks at most - are one C++ function (`r_b<address>_<length>`): each block under a label, entered through a
switch, and a block that goes on to another block of its routine jumps to its label. A block's own function
(`b<address>_<length>`) is a call of its routine's function with the block's number; the run loop and the blocks of
other routines use it. A block that crosses a page or lies outside the program RAM is a function of its own.
(27 November 2026. Before, every block was a function and each step from block to block went through the run loop's
pointer. The speed is the same within the noise - the time is in the instructions - and the modules compile as fast;
Off Road Challenge's module went from 129 to 64 MB.) Its words are the instructions' handlers, called by name with the
opcode as a constant:

```cpp
// 000065: 0820C8F7 ldi_dir
ic -= 1; pc = 0x000066;
c->ldi_dir(0x0820C8F7u);
if (ic <= 0) return nullptr;
```

Each generated file includes the processor core a second time, under a name of its own (`c3x_core_<hash>`). The
compiler therefore builds the handlers into the blocks with the opcode as a constant: they are forced inline, the
address modes go through a switch instead of a table of member pointers, and the float routines are inlined too. The
decoding is thus done at compile time. Around the instructions the function does what the translator does around them:

- it updates the cycle count and the program counter before an instruction that can see them;
- after an instruction that may end the time slice, take an interrupt or start a repeat block, it returns;
- it decides a delayed branch before its three instructions and takes it after them;
- in repeat mode it takes the repeat block's step at its end;
- it goes on to the next recompiled block where the run loop would.

**The layout of the program's objects.** The copy of the core works on the program's own objects, but it is compiled by
another compiler (Zig, MinGW ABI) than the program (MSVC). Plain members are laid out the same way by both. Library
types are not: `std::function` and `std::vector` are 64 and 24 bytes in MSVC's library and differ in libc++. In a copy
(`CRUISN_RC_COPY`, `emu_compat.h`) those members are therefore storage of the program's sizes, which the generated file
states. A `std::function` is called through the program (`compat/cruisn_rc_host.h`), which calls the real one at that
place. Each generated file checks the places of the members it uses (`static_assert(offsetof(...))`) against the
program that wrote it. If they do not match, it does not compile.

**A module belongs to one build of the program.** Its blocks reach the members of the program's CPU objects at fixed
places. Each set of blocks carries a number made of those places (`recomp_layout`), and the program refuses a module
whose number is not its own. That is why the build makes the modules together with the programs.

## Settings

The settings' patches (draw distance, widescreen, rubber band and the others in `rom_patches.cpp`) change words of the
program. One module serves every setting, in two ways:

- **A constant or a direct address** (only the low 16 bits of a word change). The recompiler asks the machine for every
  word any setting puts at an address (`MidVUnit::patch_sites`). Where two of them differ in the low 16 bits only, the
  block reads those bits from memory.
- **A replaced instruction** (the draw distance turns a conditional load into a NOP, the widescreen a NOP into an ADDF).
  The machine gives the program as other settings patch it (`MidVUnit::patch_images`: draw distance below and above the
  original, full models, widescreen, each with and without the others, and the single switches). Each of these programs
  goes through the translator's own search for blocks, and what differs is recompiled too. That is about 60 more blocks
  for Cruis'n USA and 40 for Cruis'n World.

## When a block is used

Wherever the translator would make a block, it first looks for a recompiled one:

1. **The whole block**: a recompiled block at that address with the same length and the same words. For the sound CPU
   the ends of DO UNTIL loops in it must be the same or more: the recompiler knows every DO UNTIL of the program, the
   running game only the ones it has come to, and a test at an address no loop on the stack ends at does nothing.
2. **A run of a block's instructions**. Every block has a second function, `<name>_p(core, from, to)`, which runs its
   instructions from any one of them up to any other. It serves where no whole block fits:
   - the single instruction at the end of a time slice (the one-step block);
   - the rest of a block, when the last slice ended inside it;
   - a block cut short by a repeat block's end or by a hook of other settings.
   (Each block still has this second function of its own; it is not part of the routine's function.)

   The second function is rarely run and made to be small: it calls the handlers instead of building them in, and
   counts the instructions as it goes. A delayed branch and its three instructions are entered at the branch only and
   never cut.
3. **Nothing of the module fits**: code the game changes while it runs, or an address outside what the recompiler
   found to be code. A game program stops there and says so (the strict program, below). The headless tool can also
   interpret the instruction and ask the module again at the next one (`STATIC=1`), or translate a block there
   (without `STATIC`).

### The static, strict program

A game program makes no code while it runs and interprets none (`jit_static` and `jit_strict` of both cores, always
set in `main_win.cpp` since 11 December 2026): the translator is not used, and the buffer it would write to is not
memory code can run from. What runs is the module and the run loop that goes from block to block. Without a module of
its version a game program does not start; it says why, and `recomp.log` has the line.

- **Checked at the start.** When the game's program is in memory the module is compared with it
  (`tms320c3x_device::recomp_verify`): the code is found there as the recompiler finds it, and every word of it must be
  one a block of the module can be entered at. `recomp.log`:

  ```
  4.5 module checked against the program in memory: 46080 words of code, 0 without a block of the module
  ```

  Words a patch of the settings wrote and no block has are listed apart ("of the words the settings changed, 33"):
  numbers in tables that lie inside the code, which never run - or code of a setting the module was not made for.
- **No block: the game ends.** An address the module has nothing for stops the processor; the game shows the address,
  writes it to `recomp.log` and ends. (The switches `--translator 1` and `--interpret-missing 1` that translated or
  interpreted such code were taken out on 11 December 2026.) The session line:

  ```
  4.5 session: 0 blocks missing in the module, 21034 taken from the module; sound program: 0 instructions interpreted
  ```

Only in the headless tool the translator runs a game without a module. The headless tool: `STATIC=1` static, `STATIC=2` strict as
well (it prints `STOPPED: ...` at the end of a run that stopped); `identity.sh` and `coverage.sh` use `STATIC=2`
whenever a module is given.

With a module, the headless tool counts what the run loop entered (`JITSTAT=1 CPUTIME=1`: `JIT blocks entered that the
translator made at run time`); the identity test fails a case in which the main CPU enters a translated block or the
sound CPU's translator makes one.

### Where the code is

The module does not depend on what the recompiler's run plays: the run is the machine's start, and the code is found
in memory (`recomp_follow` of both cores, called when the program has been loaded and again before the blocks are
written; `recomp_code_map`). docs/RECOMPILATION.md, "The code found in memory", says what shows code and what was
counted; in short:

- **Main program, program RAM**: stretches of 256 words with a return (RETSU, RETIU, BUD R1), with the target of a
  call or jump from code, with two calls into code, with a vector, hook or label; and what lies between two of them
  less than 4096 words apart. The search ahead gives the blocks a branch, a call or a label leads to; every other word
  of a code stretch gets a block of its own.
- **Main program, outside the program RAM** (the ROM's own code at C10000, the routines copied into the CPU's RAM): the
  stretches with a return that a full address leads to, their neighbours with a return, and in the ROM 1024 words
  after them. Filled the same way.
- **Sound program**: stretches of 64 words with RTS or RTI, with a vector, or that a jump or call from such a stretch
  leads to, and gaps of less than 512 words. The loader, which the program it loads writes over, is still taken from
  what ran: the run follows the code every 256 time slices.

`tools/ident/coverage.sh` measures the result: 130 long runs of the four offered versions with the modules (every
track, several races, the whole attract mode, the test menu, drives into walls and to "game over", the rubber band's
settings), strict, each with `RECOMPMISS=1`. It fails when a run stops for want of code, when a module lacks a word of
the code in memory, when the main CPU enters a block the module lacks or the sound CPU's translator makes one.

Other switches of the headless tool: `JIT blocks from the recompiled program` and `DCS blocks from the recompiled
program` count the blocks taken from the module and the runs of their instructions. `RECOMPMISS=1` lists the addresses
where the translator made a block (an `s` marks a one-step block; most are data words the search ahead takes for
code and nothing runs), the ones of them the run loop entered, and the sound program's blocks the translator made. `RECOMP=0` turns the recompiled program off, and `RECOMP_DLL=<module>` loads a module the way
the game does.

### Hand-written routines

Four routines of the matrix arithmetic are C++ written by hand (`src/cpu/tms320c3x/c3x_native.ipp`: INITMAT, CPYMAT,
CPYIMAT and MATRIX_MUL of the original source's MATH.ASM) and run in place of their recompiled blocks. They are found
in the program by a hash of their words - the file holds no word of the game - so they are used wherever a program has
the routine unchanged: Cruis'n USA 4.5 and Cruis'n World 2.4 have all four. Off Road Challenge has none of them (much
of it is compiled C); for it three routines of its process system are written the same way (a new process taken from
the free list, and the two that put the running process to sleep: 38,000 calls in 8000 frames). A routine does what its instructions do to the bit, including the words left on the stack,
the repeat registers, the status and the cycle count, and uses the core's own float arithmetic in the instructions'
order. It runs only when all of it fits into the time slice; otherwise the program's code runs.

How it is tested: `NATIVECHECK=1` runs every call twice, the program's code through the interpreter and the routine
here from the same state, and compares registers, cycles and memory (`coverage.sh` does this in all its runs); and the
reference run of `identity.sh` uses the program's own routines (`NATIVE=0`) while the other run uses these, so a case
passes only if both do the same. `--native 0` on a game's command line turns them off. They are a few percent of the
program's time at most: the gain is that these routines are source, not speed.

## Speed

USA 4.5, San Francisco at 400 %, native schedule, 3000 frames, host time of the processors:

| | main CPU | sound CPU |
| --- | --- | --- |
| translated when loaded | 0.858 ms per frame | 1300 ms |
| recompiled module (Zig / clang) | 0.858 ms per frame | 824 ms |

Measured on the module, each against the same run translated (two runs each; the noise is about 1 %):

| Variant | main CPU | Result |
| --- | --- | --- |
| `-O3` instead of `-O2` | the same | no gain |
| `-march=native` | about 1.5 % faster | not used: a module has to run on any PC |
| float routines not forced inline | 5 % slower | stays forced inline |
| memory words typed so they cannot alias the CPU's registers | the same | no gain (clang keeps the registers already) |
| the CPU's state as a local object of each block, loaded at its start and stored at its ends | 53 % slower (1.31 ms) | taken out: 41 minutes to compile, a 252 MB module |
| the same code compiled by MSVC into the program | 6 % slower (0.912 ms) | taken out with the modules: one way to make them |

Where the time goes (a module with debug information, sampled; `_NT_SYMBOL_PATH` set to the module's folder so that
the profile finds its PDB): about three quarters of the time in recompiled code is in the floating point instructions
(MPYF, ADDF, SUBF and the parallel forms with them), which compute the TMS320's number format bit for bit with
integers. The bookkeeping between instructions is a few percent. So the main program runs as fast as the translator's
code, whose float routines are written by hand, and no change to how blocks are joined makes it much faster.

## Testing

```
VERSIONS="4.5 world-2.4 world-2.5" RECOMP_DLL=<absolute path>/pc/build/modules/%v.dll bash pc/tools/ident/identity.sh revisions 5000
```

This runs the three versions with the modules of the build (`%v` stands for the version) and compares each with the
interpreter. A case passes when the main CPU's RAM, the audio and every telemetry line are identical, blocks of the
module ran for both processors, and the main CPU entered no block the translator made. All three pass. Without `revisions` the same
line runs the nine cases of `identity.sh` (tracks, schedules, settings; Cruis'n USA 4.5 and Cruis'n World 2.4) with
the modules; they pass the same way.

State of 27 November 2026, with the static program, the routines' functions, Off Road Challenge on the native
schedule and the hand-written routines: the four versions and eleven cases of `identity.sh` pass (5000 frames each);
`coverage.sh`, now 116 runs on the native schedule, has no block missing, no instruction interpreted, no sound block
made, and 47 million calls of the hand-written routines without a difference from the program's code. From a copy of
the package the three game programs ran a race each (windowed, by autopilot): `recomp.log` says "recompiled, static"
and "0 blocks missing in the module" for all three. Not done: play by hand, and anything at a wheel.

State of 27 November 2026, later, with the modules made without playing and the strict program: the thirteen
cases of `identity.sh` pass strict (5000 frames each; RAM, sound and telemetry as the interpreter's); `coverage.sh`,
130 runs, strict: no run stopped for want of code, no module lacks a word of the code in memory (46,080 words in
Cruis'n USA 4.5, 46,592 in Cruis'n World, 65,024 in Off Road Challenge), no block missing, no instruction
interpreted, 50 million calls of the hand-written routines without a difference. Cruis'n USA and Off Road Challenge
ran from a copy of the package by autopilot (60.0 pictures a second; `recomp.log`: 0 blocks missing, module checked,
0 without a block). Not done: play by hand, Cruis'n World from the package with this build.

## California Speed (the Seattle board, MIPS)

California Speed (`calspeed-2.1a`, MAME `calspeed`) has a QED R5000 (MIPS III/IV, little endian, 150 MHz). Its core is
`src/cpu/mips3/` (MAME's mips3 behaviour), the recompiler `mips3_recomp.cpp`. The module is made like the others
(`cruisn_mkmodule`, `recompile.cmake`: `calspeed.zip` in `CRUISN_ROMS` and its disk beside it in MAME's layout,
`calspeed/calspeed.chd`; `-DCRUISN_MODULES=...;calspeed-2.1a` for an older build folder), but the machine is
`calspeed_headless` and it runs 3000 frames: the boot ROM loads the game from the disk into RAM, and the game loads
more of itself; its attract mode with 3D begins after about 2100 frames.

- **What a block is**: the interpreter's rule (`Mips3::interpret_block`): up to a branch or jump and its delay slot,
  or an ERET, SYSCALL or BREAK; an exception can end it anywhere. A recompiled block calls the handlers of
  `mips3_ops.h` by name with the word and the address as constants, sets the program counter as the interpreter does
  (devices read it: `--trace-io`), and takes its cycles off the count where it ends, as constants (the hotspots'
  included; the set carries a number made of them). Interrupts are taken in the run loop, as before.
- **Where the code is**: seeds are the exception vectors, every block the run started, and the targets of branches,
  jumps and calls; then addresses into the code that memory holds (jump tables, function pointers) or that LUI and
  ADDIU / ORI pairs make; gaps between code that read as instructions throughout, without 8 zero words in a row, are
  code too. Every word of the code is a block's beginning (an ERET returns to any instruction; a branch may lead into
  a delay slot). A run of code is one C++ function entered through a switch, 256 beginnings at most; the instructions
  fall through as in the interpreter. Since 18 December 2026 the function has a way in only where a block is expected
  to begin (targets of branches, jumps and calls, after a block's end or a COP0 write, addresses memory holds or the
  code makes, vectors, every block the recompiler's run began); the other words are registered without a function
  and interpreted if the program begins a block there.
- **From block to block** (18 December 2026): a block that ends with a branch or jump into its own function goes on
  there by itself when the run loop would start that block next (cycles left, no interrupt pending, the target's flag
  set: `Mips3::Block::chain`, set by `find_block` once it has compared the block's words with memory, cleared when
  its page is written, never set where a hook stands). The bookkeeping is the run loop's (`block_end`).
- **Loads and stores** (18 December 2026): the short handlers of `mips3_ops.h` (`mips::fast`) look the page up in
  `Mips3::vr` / `vw` (virtual page to host memory, nothing for devices and write-protected code pages) and have no
  call in them; with nothing in the table the block returns with `Mips3::resume` set and the interpreter runs its
  rest, the cycles taken at the block's end as always. An instruction the recompiler's run saw going to a device
  (`Mips3::on_slow_access`) keeps the full handler. Blocks the run started whose words memory no longer holds (the game loads parts
  of itself over others: about 3900) are blocks of their own, and `Mips3::find_block` takes the one whose words
  memory holds (several blocks per address).
- **The layout**: the module has no copy of the core; it builds in the inline handlers and works on the program's
  `Mips3`, whose plain members come first (std::function and the other library types after them). The generated files
  check their places (`static_assert(offsetof(...))`, `mips3_recomp_layout`); what the handlers call outside
  themselves (exceptions, COP0, TLB, memory that is not plain RAM) goes back into the program through `Mips3RcHost`
  (`mips3_recomp_registry.h`, `mips3_rc_bridge.h`). The DLL exports `cruisn_recomp_mips3` beside `cruisn_recomp_module`.
- **A game program**: `recomp_ensure(exe_dir, zip, "calspeed-2.1a", ...)` loads `modules\calspeed-2.1a.dll`;
  `mips::mips3_recomp_attach(cpu, "calspeed-2.1a", log)` registers its blocks into the CPU (0 and the reason in `log`
  when the module is missing or of another build); then `cpu.strict = true`. At the end `cpu.blocks_missing`,
  `blocks_run`, `insns_interpreted` and `side_exits` (the blocks whose rest the interpreter ran: a few in a hundred
  thousand) and `cpu.stopped_reason` say how it went.
- **The sound CPU** (DCS2, ADSP-2115, its program uploaded by the main CPU) is still translated as it runs: the
  Seattle class has no way yet to reach it from the headless tool.
- **Test** (`calspeed_headless`): `--interp` against `RECOMP_DLL=<module> STATIC=2`, both with `--trace-io` (stderr),
  `--frame-hashes FILE` (a number of the picture and one of the RAM per frame) and `--ram-out FILE`. 17 December 2026,
  5400 frames: pictures, RAM in every frame, 1.14 million lines of sound and disk traffic identical; 0 blocks missing,
  0 instructions interpreted. 300,000 words of code, 304,000 beginnings, a module of 47 MB, about 2 minutes to make.
  Speed, 5400 frames: 61.3 s interpreted, 34.6 s with the module (the CPU's own time 51.9 s and 25.2 s).
- **Lean code for 32-bit machines** (25 December 2026, an experiment, off unless asked for; results in docs/CALSPEED.md):
  `RECOMP_LEAN=63` when generating (`mips3_recomp_lean.cpp`, run-time side `mips3_lean.h`). A sum of 1 registers in
  local variables, 2 sign-extended values in 32 bits, 4 direct test for RAM, 8 accesses tested in groups, 16 blocks go on
  to the next, 32 stack pointer tested once. `RECOMP_PROFILE=<file>` (lines "called address, return address, calls") puts
  routines that call each other in one function, `RECOMP_GROUP` words at most (1200). `RECOMP_SNAP=<file>` keeps what
  the recompiler's run found, `RECOMP_FROM=<file>` generates from it without the run. Modules made before this need
  making again (the core's layout changed). Measuring: `RASTEROFF=<frame>`, `FRAMETIME=<every>`.

## Files

| File | |
|---|---|
| `recompile.cmake` | the build step: which modules, made by `cruisn_mkmodule` |
| `mkmodule.cpp` | the tool that makes one module |
| `bundle.cmake` | puts the modules (and, on request, the compiler) beside the programs |
| `opnames.py` | writes `src/cpu/tms320c3x/c3x_opnames.inc`, the handlers' names in the order of the opcode table |
| `src/platform/recomp_make.cpp` | making a module: run the recompiler, compile, link |
| `src/platform/recomp_build.cpp` | a game program's side: load the module that came with it, or make one |
| `src/machine/recomp_module.cpp` | loading a module and registering its blocks |
| `src/compat/cruisn_rc_module.cpp` | the runtime compiled into each module |
| `src/compat/cruisn_rc_host.h`, `.cpp`, `emu_compat.h` | the copy's layout and its calls back into the program |
| `src/cpu/tms320c3x/tms320c3x_recomp.cpp` | the generator (`recomp_write`) and the lookup at run time (`recomp_find`) |
| `src/cpu/adsp2100/adsp2100_recomp.cpp` | the same for the sound program |
| `src/cpu/*/..._recomp_registry.h` | what a generated file registers |
| `src/cpu/mips3/mips3_recomp.cpp`, `mips3_recomp.h`, `mips3_rc_bridge.h` | California Speed's MIPS code: finder, writer, attaching a module |
| `MidVUnit::patch_sites`, `patch_images` (`src/machine/midvunit.cpp`) | the words the settings' patches can change |
