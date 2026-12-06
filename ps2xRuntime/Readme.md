# Runtime Library
The runtime library provides the execution environment for recompiled code, including:

* Memory management (32MB main RAM, scratchpad, etc.)
* Register context (128-bit GPRs, VU0 registers, etc.)
* Function table for dynamic linking
* Basic PS2 system call stubs

# How to use:

Take your decompiled code and place the cpp files on ps2xRuntime/src/runner and header files on ps2xRuntime/include and compile/be happy.

## Vita Build Notes

The Vita runtime uses `Quenom/raylib-5.5-vita` for vita build. I recommend build runtime only.

Expected environment:

* `VITASDK` points to your VitaSDK root.
* `Quenom/raylib-5.5-vita` has already been built and installed into `$VITASDK/arm-vita-eabi`.
* SDL2 with the PVR backend required by that raylib fork is also installed into the same VitaSDK prefix.
* `PS2X_DEFAULT_BOOT_ELF` is mandatory, you need to define where your game is like "ux0:data/RANJ00001/game/SLUS_201.84".

The CMake for `ps2xRuntime` consumes those preinstalled headers and libraries from VitaSDK. It does not fetch or install the Vita raylib fork for you.

## Adding Custom Function Implementations
You can add custom implementations for PS2 system calls or game functions by:

1. Creating function implementations that match the signature:
```cpp
void function_name(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);
```

2. Registering them with the runtime:
```cpp
runtime.registerFunction(address, function_name);
```

## Advanced Features
Memory Translation
The runtime handles PS2's memory addressing, including:

* KSEG0/KSEG1 direct mapping
* TLB lookups for user memory
* Special memory areas (scratchpad, I/O registers)

## Vector Unit Support
PS2-specific 128-bit MMI instructions and VU0 macro mode instructions are supported via SSE/AVX intrinsics.

### Compiled VU1 programs

VU1 microprograms normally run on the interpreter. A build can instead compile
the programs a game actually runs into C++ ahead of time, whole, from the entry
point to the E bit: every pair still issues in order with the interpreter's
stall rules, but the per-pair bookkeeping is decided at compile time and the
hot state stays in registers. Anything the compiled code cannot express, or
microcode that changed since it was recorded, falls back to the interpreter.

The input is recorded, not guessed, because the microcode is game data:

1. Run the game with `PS2_VU_PROGRAM_PROFILE=some/directory`. Each entry point
   reached without a compiled routine is saved there as a 16 KiB code image
   plus a line in `entries.txt`, and so is every place a register jump lands,
   so one run covers the code it went through. Recording keeps adding to the
   directory.
2. Configure with `-DPS2X_VU_PROGRAM_PROFILES=dir1;dir2` and rebuild. The
   build runs `tools/compile_vu_programs.py` over the recordings and compiles
   the result in `PS2X_VU_PROGRAM_SHARDS` units (8 by default). Routines
   longer than `PS2X_VU_PROGRAM_MAX_PAIRS` pairs (256 by default) are
   compiled as chained chunks, as optimizers slow down sharply on long
   functions.

Recordings and the generated sources contain game code; keep them local.

A project can still ship what it recorded without shipping the code.
`tools/vu_program_manifest.py make --output <manifest> --game-root <disc>
--game <file> <recordings>` writes a manifest: for each recorded image, the
runs of instruction pairs its routines read, as offsets into the game's files,
and one checksum over them all. Files are named by their path below `<disc>`,
or by their bare name without `--game-root`. On a
player's machine, `vu_program_manifest.py expand --manifest <file> --game-root
<disc> --output <dir>` rebuilds those images from their own copy of the game,
and `<dir>` goes into `PS2X_VU_PROGRAM_PROFILES` like any recording. The
compiled routines come out the same as from the recordings; images whose code
differs in the given files, such as another region's, are skipped. An expanded
directory goes back into `make` like a recording, so a manifest can grow from
new recordings without the ones it was made from.

A recording only covers the programs that ran while it was made. `make
--uploads` also finds the DMA packets in the game's files that load microcode
with VIF `MPG`, and describes each program no recording holds as if it had
been loaded in place of a recorded one at the same address, entered at the
same points. Programs the game builds at run time, or loads at an address
nothing was recorded at, still need a recording.

`tools/find_vu_programs.py --game <executable> --output <dir> --recorded
<recordings>` goes further for a game that keeps its microcode in its
executable, and writes the programs themselves: `<dir>` is a profile directory
that goes into `PS2X_VU_PROGRAM_PROFILES` beside the recordings, and into
`make` like one. It also follows ref tags, whose data is the `MPG` and the
code. A program loaded at 0 that starts with a jump table is entered at each
of its branches, in recorded images too where no run took one, and a program
loaded where nothing was recorded gets an image of its own, entered where it
is loaded, so this works before the first recording. Where the game enters a
found program is worked out, not seen: an entry it missed runs on the
interpreter until it is recorded. Like a recording, `<dir>` contains game
code. A directory that holds a recording is not written over.

The FMAC arithmetic has fast paths with exact fallbacks, NEON on AArch64 and
SSE2 on x86. Other hosts get a plain C++ path. All three can be tested on an ARM
machine: `PS2X_VU_PROGRAM_SSE` builds the SSE2 one through sse2neon, and
`PS2X_VU_PROGRAM_PORTABLE` the plain one. `ps2xTest/data/vu_programs.py` writes
synthetic programs for the differential test in
`ps2xTest/src/ps2_vu1_program_tests.cpp`.

## Settings a player has

`runtime/ps2_settings.h` reads `settings.ini` (or the file `PS2X_SETTINGS`
names) from the folder the game is started in, and
`runtime/ps2_settings_menu.h` has the table of its lines. The one table is the
menu over the game's picture (F2, or both sticks pressed in), the Settings
page of the launcher (`ps2xLauncher`) and the keys of the file. A game adds
lines of its own with `ps2x::addSettingRow`; these are the runtime's. Each can
also be given as its environment variable, which wins over the file.

| Line | `settings.ini` | Environment | Values |
| --- | --- | --- | --- |
| Display Mode | `[display] fullscreen` | `PS2X_FULLSCREEN` | `off` (a window, the default), `borderless` or `exclusive`. F11 switches. |
| Window Size | `[display] window` | `PS2X_WINDOW` | A width and a height, as `1280x720`. |
| V-Sync | `[display] vsync` | `PS2X_VSYNC` | `off` (the default) shows a frame as soon as it is drawn; `on` waits for the screen's refresh. |
| Aspect Ratio | `[display] aspect` | `PS2X_ASPECT` | `4:3` (the default), `16:9`, `16:10`, `21:9`, or `native`. |
| Resolution | `[display] resolution` | `PS2X_GS_SCALE` | `1` to `8` times the game's own. From the next start. |
| Interlacing | `[display] fields` | `PS2X_GS_FIELDS` | `whole` frames or `double` (fields, their lines doubled). From the next start. |
| Scaling | `[display] filter` | `PS2X_FILTER` | `linear` (smooth, the default) or `nearest`. |
| Graphics API | `[display] api` | `PS2X_GRAPHICS_API` | `opengl` (the default), `d3d12` or `vulkan`, where the build has them. From the next start. |
| Performance Overlay | `[display] perf_overlay` | `PS2X_PERF_OVERLAY` | `on` shows a small read-out in the window's top left corner; `off` is the default. |
| Volume | `[audio] volume` | `PS2X_VOLUME` | `0` to `100`. |
| Mouse Camera | `[input] mouse_look` | | `on` (the default) or `off`. |
| Mouse Sensitivity | `[input] mouse_sensitivity` | | `1.0` is the default. |
| Stick Dead Zone | `[input] deadzone` | `PS2X_DEADZONE` | Percent of a controller stick's travel that reads as the centre, `0` to `90`; the menu offers `0` (off, the default) to `30` in fives. Both sticks. |
| When Unfocused | `[system] unfocused` | `PS2X_UNFOCUSED` | What the game does while its window is in the background (another in front, or minimised): `run` (the default) plays on, `mute` plays on without sound, `pause` waits, silent, until the window is in front again. |
| Interface Language | `[launcher] language` | `PS2X_UI_LANGUAGE` | The language of the menu, the launcher and the setup: `auto` (the system's, the default), `en`, or the code of a catalogue in the `lang` folder beside the program (`ru`, `es`, `fr`). The line is there only while there is a catalogue. |

V-Sync off is what each graphics API did before there was a setting: OpenGL
swaps with an interval of 0, Direct3D 12 presents with a sync interval of 0,
and Vulkan presents mailbox, or immediate where there is no mailbox (first in,
first out only on a card with neither). On is an interval of 1 for the first
two and first in, first out for Vulkan. The window's loop times a frame to a
sixtieth of a second either way, so on a faster screen `on` still shows sixty
frames a second, each on a refresh.

The Performance Overlay reads, for example, `60 fps   100% speed`: the frames
the window showed each second, and how fast the game ran against the clock,
from the vblanks the EE got through (the count `PS2X_PERF_LOG` prints from).
Both are taken over half a second. A game that keeps up reads 100% whatever
its own frame rate is; while the menu holds the game it reads 0%. It is drawn
with the menu, so under OpenGL, Direct3D 12 and Vulkan alike, and not in a
build without `PS2X_ENABLE_DEBUG_UI`. While it is off, the window's loop asks
whether it is on and does nothing more.

The pad code had no dead zone before the setting, and raylib 5.5 has none of
its own, so `0` is the default: a stick is read as it is. With one, a stick
inside it reads as the centre, and from its edge outwards the reading goes the
whole way from the centre to full, in the direction the stick is pushed
(`ps2xInputDeadZone` in `runtime/ps2_input.h`). Keys bound to a stick and the
mouse as the right stick are not touched.

When Unfocused is on a System page that comes after a game's own pages, where
a launcher's own lines join it. `mute` and `pause` silence the game through
the runtime's master volume (`ps2x::audio::setMuted`), a factor on the samples
it plays: the system's volume and mixer are left alone. `pause` holds the game
the way the open menu does, and when the window is in front again the pad is
at rest until every button has been let go. A run driven by `PS2X_PAD_SCRIPT`
plays on whatever is set.

The menu's words are in the player's language where there is a catalogue for
it (`runtime/ps2_lang.h`; "Languages" in `ps2xLauncher/Readme.md` has where
catalogues are read from, the tool that keeps them, and how a game ships its
own). Lines are still added in English, their pages told apart by their
English names, and looked up as the menu is described: a game that knows
nothing of translations has its lines shown as it wrote them, and with no
catalogue to read everything is as it was. Interface Language, on the System
page, changes the menu as it is picked. The face the menu is drawn with is
the system's (Segoe UI, San Francisco, DejaVu Sans and the like, or the file
`PS2X_UI_FONT` names), each of which has Latin, Cyrillic and Greek; with only
the debug library's own face, a language that face cannot draw is put back
to English for the run. Another language's words are longer than the English
the panel was laid out for: the pages' names beside the heading, a line's
name and value, the words under the lines and the keys at the foot are drawn
smaller, down to about three quarters, where they would run out of room.

Each page of the menu ends with two lines that do something when cross is
pressed on them. Restore Defaults puts the page back to what the game's
shipped settings file has. Quit to Desktop ends the program the way closing
its window does: it asks first, with No as the answer it shows; right picks
Yes, cross confirms, circle takes the question back. The launcher has its own
Quit and does not show the line.

The menu is drawn with the debug windows' library: a build without
`PS2X_ENABLE_DEBUG_UI` has the settings file and the environment only.

## Native bodies

A game's hottest generated functions can be given hand-written bodies that do
the same to the bit and take their place when the game starts.
`runtime/ps2_native.h` is what a body sees and what it owes (the same memory,
the same context, the same emulated time, and a decision made before
anything is written); `src/lib/ps2_native.cpp` is the harness. The bodies are
a game's own code written again: they are not part of this library, and a
game's build takes them in from wherever the game keeps them.

A game starts the harness once, from its overrides, with the name its
switches begin with and what the bodies do when nobody says:
`ps2x::native::install(runtime, "MYGAME_NATIVE", "on")`, and calls
`ps2x::native::frame(tick)` once a vertical blank. A body adds itself with a
`ps2x::native::Registration` at namespace scope. Then, with `<NAME>` the name
given:

| Switch | What it does |
|---|---|
| `<NAME>=off` | nothing is put in: the game runs as it was generated |
| `<NAME>=on` | the bodies run |
| `<NAME>=check` | each call runs the body where it cannot be seen, then the original, and the two are compared: the context, the memory a body declares, the scratchpad, VU0's memory, the VIF0 and I/O registers, the cycles; mismatches are printed with what differed |
| `<NAME>=time` | the originals run, timed as the bodies are |
| `<NAME>_SKIP=addr,addr` | these bodies stay out |
| `<NAME>_CHECK_EVERY=n`, `<NAME>_DEEP=n`, `<NAME>_YIELD=n` | check every nth call; compare the whole of memory every nth; make a body leave at a checkpoint every nth, as it must when the scheduler asks |
| `<NAME>_SHOWN=n` | how many mismatches of a function are printed with what differed (4); the rest are only counted |
| `<NAME>_RECORD=<folder>` (with `_RECORD_ADDR`, `_RECORD_CALLS`, `_RECORD_EVERY`, `_RECORD_FROM`, `_RECORD_BURSTS`) | saves calls and what the original made of them, for tests of a body that run without the game |
| `<NAME>_IDENTITY=addr,addr` (with `_IDENTITY_EVERY=n`, `_IDENTITY_PLANT=register\|memory\|cycles\|end`) | a stand-in body for each of these functions, which runs the generated function itself the way a body runs guest code; checked over all of main memory (every nth call), it tests the harness; a plant changes one thing after it, which the check has to find every time |
| `<NAME>_ON=addr,addr` | with `check`, these bodies run as with `on`, not checked: a proven body that is the only way to another one (a function the original reaches past the table, which the body reaches by `Machine::jump`), so that the other is entered through the table and checked |
| `<NAME>_TIME_EVERY=n` | with `on`, one call in n (a power of two; 16) is timed, and the time a call printed is their mean: the bodies' own path reads no clock on the others; 1 times every call (`check` and `time` always do) |
| `<NAME>_REPORT=<seconds>` | how often the counts and times are printed |

A summary is printed when the game ends: calls, calls a body declined (the
original ran), calls checked, mismatches, and the time a call took.

Functions that call functions. A body may call other functions
(`Machine::call`, `jump`, `jumpByTable`: what the function table has at the
address runs, generated code or another body, with the cycles the
original's call lets go by) and may stand for a function that calls itself
or whose callees come back through the scheduler (`Machine::reentered`,
`Machine::detached`: the call then ends as the original's does, its callers
going back to the scheduler too). Registered functions may call one
another: every call checked or recorded keeps its own state. The original of
a call that is checked, timed or recorded is followed to the call's end as
the scheduler follows it, and handed to the scheduler wherever that has
something else to do first (`EeScheduler::wouldOnlyResume`); a body checked runs with the scheduler's clock in a
dry run (`EeScheduler::DryRun`), so guest code it calls lets no time go by
for real. What such code does beyond the EE's memory and registers (a
transfer to VIF1, the GIF or the IOP, a syscall that waits) cannot be held
back: a body that calls such a function cannot be checked.

## Achievements

`runtime/ps2_achievements.h`: a game that has a list of achievements hands it
over when it starts, and the runtime checks the list's rules against the
game's memory once a vertical blank, keeps what is unlocked in a file of the
player's, and shows a pop-up. A game that has no list calls nothing, and
nothing of this runs or is written.

* **The list** is a JSON text the game ships: `"achievements"`, each with an
  `id`, a `title`, a `description`, `points`, a `group` to be listed under and
  a `trigger`. The trigger is a rule in RetroAchievements' syntax, checked by
  rcheevos, whose runtime part is in `third_party/rcheevos` (MIT). An address
  in a rule is the PlayStation 2's as that syntax numbers it: main memory at
  its own guest address, the scratchpad from `0x02000000`. An entry with
  `"enabled": false` stays in the list and is neither checked nor shown, with
  its `"reason"`: that is where a rule waits that nobody has seen fire in the
  game yet.
* **What a game does.** `ps2x::achievements::start(list)` as it starts,
  `frame(rdram, tick)` from its vertical blank (every one of them, menus and
  movies too: a rule compares a word with what it was at the check before),
  `saveLoading()` and `saveLoaded()` around the function that puts a save
  into memory, `casual("cheats")` when a cheat is turned on, and
  `addSettingRow()` among its own lines of the settings menu.
* **The unlock file** is `achievements.json` beside the settings file
  (`unlockFile()`), JSON as well, a line an unlock: the id, the title, the
  points, when, and `"casual"` with the reason where it is one. It is written
  anew at each unlock, into a second file that is then put in its place, and
  read when the game starts; an entry that is in it is not checked again. A
  file that cannot be read as one is kept as `achievements.json.unreadable`
  and a new one begun. A run whose settings file is the null device (a test
  run) writes none.
* **A loaded save unlocks nothing.** A rule is a change seen in one vertical
  blank, with a guard on the game's own clock; the game says when a save goes
  into memory, and the rules are not checked meanwhile and start over
  afterwards, which with rcheevos means that each must be seen false once
  before it can fire; and more than three rules firing in one vertical blank
  are taken for a load nobody announced, and unlock nothing.
* **Casual.** An unlock made while a cheat or a test's switch was on is kept
  as a casual one and listed as such. It stays checked, and becomes a plain
  one the first time its rule fires in a run without.
* **The pop-up** slides in at the window's top right corner, one at a time,
  for six seconds: a cup, the title, what it was for, the points. It is drawn
  with the settings menu's library on the menu's path, so under OpenGL,
  Direct3D 12 and Vulkan alike, and not in a build without
  `PS2X_ENABLE_DEBUG_UI`. The drawing is `src/lib/ps2_achievements_popup_ui.h`,
  which `ps2_settings_menu_ui.cpp` includes: a game's CMake lists no new
  source for it.
* **Languages.** What the runtime and the launcher say of achievements is in
  the player's language (`runtime/ps2_lang.h`): the pop-up's top line and its
  points, the settings' line, the launcher's panel. An entry's title and
  description, and a group's heading, are the list's own and are shown as the
  game wrote them: the list has one language. They could go the same way (a
  lookup where the pop-up and the panel show them, and `tools/lang.py` reading
  the titles and descriptions out of a list into a game's `.pot`); that is not
  built.

| Line | `settings.ini` | Environment | Values |
| --- | --- | --- | --- |
| Achievement Pop-ups | `[achievements] popups` | `PS2X_ACHIEVEMENT_POPUPS` | `on` (the default) or `off`: unlocks are kept all the same. On the System page of a game that has a list. |

| | |
| --- | --- |
| `PS2X_ACHIEVEMENT_PREVIEW=<id>[c][@<seconds>][,...]` | Shows the pop-up of an entry at that emulated time (at once without one), and unlocks nothing. A `c` after the id shows it as a casual one. |
| `PS2X_ACHIEVEMENTS_ALL=1` | Every entry of the list is on, those with `"enabled": false` too: for a run that tries one. |
| `PS2X_ACHIEVEMENT_LIST=<file>` | That file is read in the place of the game's list. |
| `PS2X_ACHIEVEMENTS_FILE=<file>` | The unlock file. |

Every unlock is a line of the log, `[achievements] t=<emulated seconds> unlocked
<id> "<title>" (<points> points)`, and so are the start (how many rules are
checked, how many entries were unlocked before), a save's load and a rule
that does not parse.

**In CMake.** rcheevos is C: `src/lib/ps2_achievements_rcheevos.c` takes its
sources in by their place in the tree and is the one file that needs
rcheevos' include folder, which it is given by itself. With
`-DPS2X_RL_ACHIEVEMENTS_SDK=<folder>`, the folder of RecompLauncher's Recomp
Achievements library (the one holding `sdk/`), unlocks are also told to that
launcher when it started the game
(`src/lib/ps2_achievements_recomplauncher.cpp`, through the `Reporter` of the
header). That library is not in this tree and has a licence of its own, which
a port must read before it builds with it; the default build has none of it.

## The disc overlay

A folder whose files stand in for the disc's own files of the same names
(`runtime/ps2_disc_overlay.h`), for a game that keeps another version of some
of its disc's files beside the release's and lets the player choose:
Drakengard 2 keeps the undub's four archives in `game/undub` and the English
ones in `game/`, and `ps2x::disc::setOverlay(<cd root>/undub)` from its
override at the entry point, when its settings ask for Japanese voices, gives
the game the undub's. Off unless a game sets it.

Each way a game reaches its disc goes through it:

- **A search by name**, `sceCdSearchFile` (`Kernel/Stubs/Helpers/Support.h`,
  `registerCdFile`): the overlay's file is given sector numbers of its own,
  as a file of a folder is, and the sector reads that follow (`sceCdRead`,
  `sceCdReadChain`, `sceCdStRead`) read it. On a disc image too: the image's
  own file of that name is passed over.
- **A `cdrom0:` path through the file system**: `sceOpen` and the rest, and
  the IOP's module loader (`PS2Vfs::resolveHostPath`), and `LoadExecPS2`
  (`translatePs2Path`).
- **The IOP's own disc**, the image ps2xIOP builds from the folder for its
  CDVD calls: each file is looked up through the host's `cdrom0:` path, so the
  overlay's file is on that disc at its own size.

The folder is read once, when it is set: its files' paths inside it, compared
without regard to case, are the disc paths they stand for (`MODULES/X.IRX` in
it is that file of the disc's `MODULES`). Each file it serves is said once in
the log, with the way it was asked for: `[disc] d_voice.bin: the overlay's
<path> (sceCdSearchFile)`.

## Instruction Patching
You can patch specific instructions in the recompiled code to fix game issues or implement custom behavior.

## Crash report

A program that dies says so where its errors go (the log file of a windowed
port, see `ps2xLauncher/Readme.md`, else the terminal), in lines that begin
with `[crash]`: what happened, the address, the thread, the stack, and where
the emulated CPU was. `include/ps2_crash_report.h` has the whole description;
`ps2x::installCrashReport()` installs it, and the runtime's `main` and the
launcher's `run` both call it, so a port has nothing to do.

```
[crash] access violation (0xC0000005) writing address 0x0000000000000000, at 0x00007ff6c0aa2b3c on thread 1234
[crash] at game.exe+0x1a2b3c, thread "GameThread"
[crash] game.exe: time stamp 0x67512345, size 0x1c94000
[crash] stack:
[crash]    0  game.exe+0x1a2b3c
[crash]    1  game.exe+0x1a2a00
[crash]    2  KERNEL32.DLL+0x2dda7
[crash]    3  ntdll.dll+0xc9c5c
[crash] guest pc=0x001a2b3c ra=0x001a2a00 sp=0x01fffe00 (the emulated CPU, on the game thread)
[crash] names, where the system has them (without the build's symbols, the nearest function a library exports):
[crash]    2  BaseThreadInitThunk+0x17
[crash]    3  RtlUserThreadStart+0x2c
[crash] end of the report: the program ends with code 0xC0000005
```

* `module+offset` is what to go by. A release ships no symbols, so the offset
  is resolved against the map or the symbols of the same build, which stay
  with the developer. Link the release with `/MAP` and keep `game.map`:
  `tools/resolve_crash.py game.map game.log` prints the report again with
  the function each of the program's frames is in (a recompiled function's
  name has its guest address). The report's time stamp is the map's
  "Timestamp is", which says whether the map is that build's. With `/DEBUG`
  at the link there is a `.pdb` instead, for a debugger: load the program
  and ask for `game.exe+0x1a2b3c`. Frame 0 is the instruction that faulted;
  every other frame is a return address, the instruction after a call.
* The names are a help where there is one: right when the build's `.pdb` is
  beside the program, and otherwise the nearest function a library exports,
  which for a function that is not exported is the wrong one.
* `guest pc`, `ra` and `sp` are the registers of the context the game thread
  was running guest code with: `pc` is as fresh as the last store of it that
  the compiler kept, so it names the recompiled function, often the branch
  before the fault. The line is missing when no guest code was running.
* 32 frames are written (48 when the stack begins in `abort()`), and `...`
  ends a stack that goes on. A stack overflow has its outermost frames
  written as well, under "the outermost frames of the stack": the first
  frames are the functions calling each other, those are what began it.
* After the report the program ends at once with the exit code it would have
  had (the exception's, or 0xC0000409 for `abort()` and `std::terminate`).
  Windows' own crash handling is not started.

| | |
| --- | --- |
| `PS2X_CRASH_REPORT=0` | No report: the program dies as the system has it die, for a debugger that is to be asked in when it does. (Under a debugger that is already attached, the report stands down by itself on Windows.) |
| `PS2X_CRASH_TEST=<emulated seconds>[:kind]` | The game thread crashes on purpose at that time, to see the report: `null` (a write through a null pointer, the default), `terminate`, `overflow` (which commits the game thread's whole stack first), `abort`. |

Windows is the tested one. On macOS and Linux the lines come from signal
handlers and `backtrace()`; there is no report of a stack overflow there, and
none at all on Android and the Vita.

## Limitations

* Graphics and sound output require external implementations
* Some PS2-specific hardware features may not be fully supported
* Performance may vary based on the complexity of the game
