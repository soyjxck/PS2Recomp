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

Each page of the menu ends with two lines that do something when cross is
pressed on them. Restore Defaults puts the page back to what the game's
shipped settings file has. Quit to Desktop ends the program the way closing
its window does: it asks first, with No as the answer it shows; right picks
Yes, cross confirms, circle takes the question back. The launcher has its own
Quit and does not show the line.

The menu is drawn with the debug windows' library: a build without
`PS2X_ENABLE_DEBUG_UI` has the settings file and the environment only.

## Instruction Patching
You can patch specific instructions in the recompiled code to fix game issues or implement custom behavior.

## Limitations

* Graphics and sound output require external implementations
* Some PS2-specific hardware features may not be fully supported
* Performance may vary based on the complexity of the game
