# ps2xLauncher

A recompiled game as a player gets it: one program that installs the game from
the player's own disc the first time it is started, opens on a launcher each
time after that, and then runs the game on the runtime. The library is the
same for every game; a game's `main()` describes the game and hands over.

```
program                      the installed game: the setup first while it is
                             not installed, else the launcher, then the game
program --play               the installed game at once, without the launcher
program --launcher           the launcher, whatever the settings say
program --setup              the setup, even when the game is installed
program --install <disc> [<patch>]
                             the same install from the command line, with a
                             patch of the disc the game knows (an undub)
program --prepare [--game=<disc>]
                             the same install for another launcher: no
                             window, its progress as lines
program --check <disc>       says whether an .iso or a folder is the game's
                             disc (or a variant of it), or whether a file is
                             a patch the game knows, and installs nothing
program --patch <patch> <file> <result>
                             applies a patch (an .xdelta file) to a file,
                             into a new one
program <guest executable>   the runtime on that file, as it is
```

`--check` is the setup's own check of what a player adds (`SYSTEM.CNF`'s
executable, and its SHA-1), for support and for scripts: one line on stdout,
`<path>: <the game>, disc image (3.27 GB to install)` or `<path>: <what is
wrong, and what to do>`, and 0 or 1 returned.

## What a player sees

**The setup** (`src/ui/setup.cpp`): Welcome, Game Disc, Install. The player
adds the disc as an `.iso` or as the folder holding its files, by a picker or
by dropping it on the window. It is checked as it is added: `SYSTEM.CNF` must
boot the game's executable, and that file must have the SHA-1 of the release
the build was recompiled from. The disc's files are copied into `game/` beside
the program, into a staging folder first and the executable last, so that a
failure, a cancel or a crash leaves nothing that looks installed. The memory
cards in `game/mc0` and `game/mc1` are never touched.

**Variants of the disc.** A game may know versions of its disc that the
community made from the release (`Game::discVariants`: Drakengard 2 knows
swosho's undub). The recompiled code runs them because their executable is
the release's; files of their own, by their sizes, tell them apart, cheaply,
and each is checked by its SHA-1 as it is installed. The setup takes one in
two ways:

- *A disc of it*, an image or a folder, added as the release is. With the
  release installed already, its own files go into its folder inside
  `game/` (`DiscVariant::folder`, `game/undub`) and the rest is left as it
  is; else it is installed as the game.
- *The release's image and the patch that makes it* (`DiscVariant::patch`),
  an `.xdelta` the player brings: added with the image, dropped with it, or
  found beside it by its size. It is known by its size and the SHA-1 of its
  first megabyte, and taken only with the image it was made for (Redump's,
  by its size; the patch's own checksums stop it on any other). The setup
  copies the release's files and applies the patch to the image, writing of
  the image it makes only the variant's own files, found by that image's
  folders as its first bytes come: nothing is held whole, and no patched
  image is ever written. `src/install/variant.cpp` does it, with the decoder
  below.

Its files then go beside the release's, in its folder, or in their place, as
the player chooses on the Install page ("Keep the English voices as well",
`DiscVariant::keepLabel`; a release installed already is not copied again).
Beside them, the game asks the runtime for the variant's files in their
place when its settings say so (the runtime's disc overlay,
`runtime/ps2_disc_overlay.h`), and the setup gives the settings file what
the variant asks of it once it is installed (`DiscVariant::setting`,
`game.voices=japanese`). The Game Files page says what is installed ("the US
release, with the undub v1.0a (Japanese voices) beside it"), and that a
variant added later needs the release's image again: the patch reads the
whole image. A game that describes no variants has a setup as it was.

**A variant with an executable of its own.** A translation may rewrite the
executable (Ys V's English patch does), and the port is then recompiled
from the variant's: `DiscVariant::bootSha1` names it, the executable is one
of the variant's `files`, and the setup takes a disc whose executable is
either. `Game::releaseAlone = false` says the release is not the game by
itself: the setup installs it only with a patch that makes such a variant
(the Patch card says "Needed", and Next waits for it), `--install` and
`--prepare` look for the patch beside the image when none is named, and
the release is never kept beside the variant. A disc whose executable and
other files are of different versions is refused as a modified copy.

**The launcher** (`src/ui/launcher.cpp`): Play, Settings, Quit, over a picture
of the game's own.

- *Settings* shows the lines of the game's settings menu (F2 in the game: the
  runtime's lines and the game's, from the same tables), the launcher's own
  lines at the end of the System page, and the keyboard's keys. A change is
  written to `settings.ini` at once, on the key's own line, with every comment
  and every other line left as it was. Restore Defaults goes back to the
  values of the settings file the port ships.
- *Achievements*, in the menu of a game that gives a list
  (`Game::achievements`), with how many the player has under the word: every
  entry of the list that is on, under the list's headings, with its points and
  whether and when it was unlocked, All, Unlocked and Locked to choose from,
  and how far along the player is at the top (`src/ui/achievements_panel.cpp`).
  It reads the list and the player's `achievements.json` with the runtime's
  readers (`runtime/ps2_achievements.h`) and writes nothing.
- *Game Files*, in the footer, opens the setup again.
- *Credits*, in the footer of a game that names any: whose work the port is
  built on, each with what it does there and its owner's line, and a note of
  the game's at the foot.
- At the footer's right, of a game that gives their addresses: links to the
  port's page on GitHub and to its author's on Ko-fi, each with its icon.
  They open in the player's browser, by the system's own handler for links.
- *Update*, in the footer when the port's GitHub repository has a newer
  release (Windows): its notes, and Install Update, which replaces the
  program's files, never the installed game or the player's settings, and
  starts the new one (`src/update`).

**Language**, a page in the place of everything but the title, is what
either opens on the first time, where there is a translation to choose and
nothing has chosen yet: each language under its own name, the system's
picked. The answer is `[launcher] language` in the settings file, and
Interface Language on the System page changes it later ("Languages", below).

The game then runs in a process of its own (`program --play`), which the
launcher's process waits for: the runtime opens the first window of its
process, as it always has, and what the game prints goes where the launcher's
output goes.

Both windows are Dear ImGui in a raylib window, the libraries the runtime's
debug windows use, so a build without `PS2X_ENABLE_DEBUG_UI` has neither: it
installs from the command line and starts the game at once. The look
(`src/ui/look.h`) is one for both: Inter, built in from `fonts/inter`, the
game's accent colour, and widgets that the mouse, the keyboard and a
controller all reach.

## Patches

The community's patches of a disc (an undub, a translation) come as `.xdelta`
files: VCDIFF (RFC 3284) as xdelta3 writes it. `src/install/vcdiff.cpp`
decodes them, so that a player needs no other tool on any system: the
default code table and address cache, windows that copy from the source
(`VCD_SOURCE`) or from the result made so far (`VCD_TARGET`), and what
xdelta3 adds: an application header, 64-bit positions in the source, the
Adler-32 of each window's result (checked: a patch applied to another file
than the one it was made for, or a damaged one, stops at the first window
that comes out wrong), and its secondary compression with LZMA. That last is
one `.xz` stream for each kind of section (data, instructions, addresses),
begun by the first window and carried on by the others, read with XZ
Embedded, which the runtime compiles from its `third_party/xz-embedded`
(0BSD). Not taken: a code table of the patch's own, and xdelta3's DJW and
FGK compressors, which it uses only when told to (`-S djw`). Nothing is
held whole: a window's result at a time (8 MB as xdelta3 makes them), and
the source read through a cache of 1 MB blocks.

`program --patch <patch> <file> <result>` applies one to a file, into
`<result>.partial` first and moved into place once whole; the result has
every byte xdelta3's `-d` gives it.

## Saves

The installed game's memory cards are folders beside its executable,
`game/mc0` and `game/mc1`, a save one folder in them as on a console's card
(the runtime's `MemoryCard.cpp`). `src/saves` brings saves in from what
players keep them in, and takes them out:

- `program --import-saves <file or folder> [--card=2] [--replace] [--all]`
  puts saves on card 1 (`--card=2`: card 2). It reads a whole card, as PCSX2
  (`.ps2`) and console dumps keep one, with the 16 bytes of ECC after each
  page or without; PCSX2's folder card; a card folder such as ours; and one
  save: `.psu` (uLaunchELF, the EMS adapter), `.max` (Action Replay MAX,
  packed with Haruhiko Okumura's LZARI, decoded in `src/saves/lzari.cpp`),
  `.sps` and `.xps` (SharkPort, X-Port), or a save's folder. Of a card it
  takes the game's saves, the folders `Game::saveFolders` names (all where it
  names none; `--all` takes every save). A save that is on the card already
  is left as it is unless `--replace`, and is then replaced whole. Each save
  is written beside the card's first (`<name>.new`) and moved in once whole.
  PlayStation saves on a PS2 card are left out. Not read: CodeBreaker's
  `.cbs` (encrypted) and the PS3's `.psv`.
- `program --export-save <name> <file.psu> [--card=2]` writes the card's
  save of that folder as a `.psu`, which PCSX2 (its memory card manager),
  uLaunchELF and the card tools take.
- `program --list-saves [<file or folder>]` lists the saves on the two
  cards, or in a card or save file, the game's marked.

They answer in a line per save and return 0, or 1 with the reason (a damaged
card, a name a card cannot have).

## Under another launcher

RecompLauncher and Quiver Launcher install, set up, update and start a port
from a `recomplauncher.json` in its release (the game's own file: this
library has none). What the program does for them:

- `program --prepare --game=<disc>` is the setup with no window
  (`src/install/install.h`, `prepare`), for the manifest's `prepare` step.
  The disc is the `.iso` or the folder, checked as the setup checks it. On
  stdout, a line at a time and each written out at once:
  `progress <0 to 1> <what it is doing>` as it goes, and
  `wrong-input game <why>` for a disc that is not the game's. It returns 0
  once the game is installed, else 1 with the reason on the last line. A game
  that is installed already is left alone, with a disc or without one
  (`progress 1.000 Already installed`), so the step can run again after each
  update.
- A player who has no `settings.ini` when `--prepare` runs gets the port's
  with `[launcher] show = off`: Play in the other launcher then starts the
  game at once, and Launcher at Start, on this launcher's System page, turns
  this one back on. Settings that are there are left as they are.
- While `RECOMPLAUNCHER` is set in the environment (and is not `0`), as both
  set it for what they start, the launcher asks GitHub for nothing and has no
  Check for Updates line: the other launcher brings the releases.

## Languages

The launcher, the setup and the settings menu in the game say what they say
in the player's language where there is a catalogue for it, and in English
where there is none: `runtime/ps2_lang.h` in ps2xRuntime has the mechanism,
which is the one Drakengard 3 Recompiled's launcher has.

- **In the source** a sentence is written in English and looked up by that
  wording: `tr("Play")`, `trf("Needs {1}; {2} free.", a, b)` for one with
  parts filled in, `trc("heading", "Install")` where the same English is two
  things, `trnf(n, "{1} file", "{1} files", n)` for one that depends on a
  count, and `TR_NOOP("...")` for one that is only stored (a line of the
  settings table, a key's name) and looked up where it is drawn. A sentence
  is one string, never joined from translated pieces. A new source file
  includes `runtime/ps2_lang.h` and calls them; inside `namespace ps2x`
  they need no prefix.
- **A catalogue** is a gettext `.po` file named for its language's code
  (`ru.po`, `pt-BR.po`). An entry that is empty or marked fuzzy shows in
  English. `../lang/ps2x.pot` is the list of this library's strings, and
  `../lang/ru.po`, `es.po` and `fr.po` are its translations. Where a sentence
  is word for word one of Drakengard 3 Recompiled's, the translation is that
  port's (its Russian was proofread by a native speaker); the others are
  first versions, which no native speaker has read yet.
- **Where they are read from**: a folder named `lang` beside the program,
  then `lang` where the game is started from; in it `<code>.po`, then
  `<code>.po` in each folder inside it, the one named `ps2x` last. A port
  ships this library's catalogues as `lang/ps2x/<code>.po` and its own as
  `lang/<game>/<code>.po`. `PS2X_LANG_DIR` names other folders instead (a
  list, as `PATH` is one), for a build run from its source tree.
- **A game's own text** (its name, its credits, the lines it adds to the
  settings) is handed over in English and looked up the same way. The game
  marks it with `TR_NOOP` and ships a catalogue for it; one that does neither
  is shown as it is written.
- **The language** is `PS2X_UI_LANGUAGE`, else `[launcher] language` in the
  settings file, else the system's: `auto`, `en`, or a catalogue's code (a
  region finds its language: `ru-RU` finds `ru.po`). The line for it, on the
  System page of the settings and of the menu in the game, is there while a
  catalogue is. A language is offered there, on the first start's page and
  to `auto` once its catalogue gives it a name: the entry `English` with the
  context `language`, which this library's list has and a game's has not. The command line's `--install`, `--check` and `--prepare`
  speak it too; `--help` and the log stay English.
- **The typefaces**: Inter has Latin, Cyrillic and Greek, and so have the
  system's faces the menu in the game is drawn with; both are drawn from as
  letters are asked for, so nothing lists them. A language in another script
  needs a face added. Where the game's menu finds only the debug library's
  own face, which has Latin alone, a language it cannot draw is put back to
  English for that run, with a line in the log.

`../tools/lang.py` keeps the lists and the catalogues in step with the
source:

```
python tools/lang.py update            lang/ps2x.pot written again from the tr() calls, each lang/<code>.po
                                       brought in line (new strings empty, gone ones set aside)
python tools/lang.py check             fails if that has not been done, or a translation has other
                                       placeholders, plural forms or ends than its English; lists what is
                                       empty or fuzzy (--complete: those fail too)
python tools/lang.py new <code>        an empty catalogue with the language's plural rule
python tools/lang.py pseudo <file>     a made-up translation of every string, for tests
                ... --game <folder>    the same for a game's own strings: <folder>/src into
                                       <folder>/lang/<name>.pot (--name <name> the first time), without the
                                       strings this library's list has already
```

A catalogue made by `pseudo`, read as `PS2X_UI_LANGUAGE=qps`, shows in plain
English only what the source did not mark; `PS2X_UI_LANGUAGE_LOG=1` lists
those strings on stderr. `PS2X_UI_LANGUAGE_SYSTEM=ru-RU:en-US` stands in for
the system's languages. `ps2xTest/src/ps2_lang_tests.cpp` has the tests of the
reader, and reads the catalogues here whole.

Other languages' sentences are longer than the English the pages were laid
out for. Buttons, cards, the settings' lines and wrapped text grow with their
words; a value in a settings line, a button's name on the Controls page and
the label of a line are cut with "..." where they would run out of their room
(`Kit::fitLine`), and the menu in the game draws a line that is too long
smaller.

## What a game gives

`include/ps2x_launcher.h` has the description, `ps2x::launcher::Game`: the
game's name and title, the program's name, the prefix of its environment
variables, its version, the disc's serial, executable and SHA-1, an accent
colour, the function that adds its lines to the settings menu, the settings
file it ships, where its releases are, and the runtime's entry point. What a
game leaves out is not shown: `credits` and `creditsNote` are the Credits
panel, `githubUrl` and `kofiUrl` the footer's links, `achievements` (the
list's text) the Achievements entry of the menu, and a launcher without them
has none of these; `saveFolders` (the start of each memory card folder the
game reads) is which saves `--import-saves` takes from a card. Two things
are worth a word:

- **The picture.** Nothing of a game ships with its port, so the picture
  behind the windows is made from the player's install: `Game::keyArt` is
  called on a thread with the game's folder. `ps2x::launcher::movieFrame`
  gives a frame of a PlayStation 2 movie (`.PSS`, alone or inside an archive)
  for it. Without a picture the windows have a plain background in the accent.
- **The settings' lines.** `Game::addSettingRows` is called with no runtime
  made, before the launcher opens; a game whose lines are added by a game
  override calls the same function from there.

In a game's CMake:

```cmake
set(PS2X_BUILD_LAUNCHER ON CACHE BOOL "" FORCE)   # before add_subdirectory(PS2Recomp)
...
target_link_libraries(game PRIVATE ps2_runtime ps2_launcher)
set_property(SOURCE src/main.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${PS2X_LAUNCHER_INCLUDE_DIR}")
set_source_files_properties("${PS2X_RUNTIME_DIR}/src/main.cpp" PROPERTIES
    COMPILE_DEFINITIONS "PS2X_RUNTIME_MAIN=ps2x_runtime_main")
```

The header's directory goes to the one source that includes it. As a usage
requirement of the library it would be on the command line of every unit of
the game, and rebuild them all.

## Settings and environment

`<PREFIX>` is `Game::environment`.

| Setting | Environment | |
| --- | --- | --- |
| `[launcher] show` | `<PREFIX>_LAUNCHER` | `off` starts the game at once. Shift held while starting (Windows) or `--launcher` opens the launcher anyway. |
| `[launcher] updates` | `<PREFIX>_UPDATE_CHECK` | `off`: GitHub is not asked for a newer release. |
| `[launcher] language` | `PS2X_UI_LANGUAGE` | The language of the launcher, the setup and the settings menu: `auto` (the system's), `en`, or a catalogue's code. Nothing set: the first window asks. |
| | `PS2X_LANG_DIR` | The folders catalogues are read from, in place of `lang` beside the program: a list, as `PATH` is one. |
| | `<PREFIX>_INSTALL_BASE` | Where the game is installed, in place of the program's folder. |
| | `RECOMPLAUNCHER` | Set, and not `0`: another launcher updates the port, and GitHub is not asked whatever `[launcher] updates` says. |

## The log

The Windows program is a windowed one, so that a double click opens no
console. What it prints goes where a parent redirects it, else to the console
of the terminal that started it, else to `<program>.log` in the install's
folder (beside the program, unless `<PREFIX>_INSTALL_BASE` says otherwise);
the run before is kept as `<program>.prev.log`. The game's process writes into
the launcher's log.

A crash ends the log with a report, lines that begin with `[crash]`: what
happened, where (`module+offset`, to resolve against the symbols or the map of
the same build), the stack, and where the emulated CPU was. `run` installs it
first thing, in the launcher's process and in the game's.
`ps2xRuntime/Readme.md` ("Crash report") has what the lines mean, and
`PS2X_CRASH_REPORT=0` and `PS2X_CRASH_TEST=<emulated seconds>`, which turn it
off and try it out.

## Tests' switches

| | |
| --- | --- |
| `<PREFIX>_WINDOW_UNFOCUSED=1` | The window opens without taking the focus. |
| `<PREFIX>_WINDOW_HIDDEN=1` | The window is not shown; it is drawn all the same. |
| `<PREFIX>_SETUP_ADD=<path>` | Adds a file or folder as the setup's buttons would; several, separated as `PATH` separates folders (`;` on Windows, `:` elsewhere): an image and a patch. |
| `<PREFIX>_SETUP_KEEP=0` | A variant of the disc goes in the place of the release's files, not beside them. |
| `<PREFIX>_SETUP_AUTO=<n>` | Presses the primary button of the setup's next n pages. With `<PREFIX>_LAUNCHER_AUTO=quit` as well, the page an install ends on is closed once saved, and the launcher behind it quits: the test ends by itself. |
| `<PREFIX>_SETUP_GRAB=<prefix>` | Every page of the setup saved as `<prefix>_<n>.png`. |
| `<PREFIX>_LAUNCHER_OPEN=settings[:<n>]`, `update`, `credits`, `achievements[:<n>]` or `language` | Opens a panel of the launcher at start; n is the settings page, from 0, or which achievements: 0 all, 1 the unlocked, 2 the locked. `language` is the first start's Language page, whatever has been chosen; in the setup too, where it is the first of the pages `<PREFIX>_SETUP_AUTO` presses through. |
| `<PREFIX>_ACHIEVEMENTS_SCROLL=<design units>` | The Achievements panel's list starts that far down. |
| `<PREFIX>_LAUNCHER_KEYS=Down,Space,...` | Presses those keys, one every 12 frames: Up, Down, Left, Right, Space, Enter, Esc, Tab, L1, R1. |
| `<PREFIX>_LAUNCHER_GRAB=<prefix>` | The launcher saved as `<prefix>_0.png` once it has settled. |
| `<PREFIX>_LAUNCHER_AUTO=quit`, `play` or `update` | Closes the launcher once it has settled, presses Play, or installs the update the check finds; the program an update restarts closes by itself, without a check of its own. |
| `<PREFIX>_UPDATE_AS`, `_UPDATE_API`, `_UPDATE_ZIP` | The updater's: `src/update/update.h`. |

The Language page is not shown to a window that one of these switches drives
or hides (it would have nobody to answer it): such a run is in the language
`PS2X_UI_LANGUAGE` names, else the settings file's, else the system's. A test
that reads the windows' text sets `PS2X_UI_LANGUAGE=en`.

## Fonts

Inter 4.1, SIL Open Font License 1.1: `fonts/inter/LICENSE.txt`. A port that
ships the program ships that text with it.

## Icons

The footer's links are drawn with GitHub's mark, from Octicons (MIT), and
Ko-fi's icon, from Simple Icons (CC0): `icons/LICENSE.txt`, which a port that
shows the links ships as well. Both are their owners' trademarks, used only
to link to them. `icons/make_link_icons.py` turns the two pictures beside it
into the outlines of `src/ui/link_icons.h`, which the launcher fills at the
size it draws them.
