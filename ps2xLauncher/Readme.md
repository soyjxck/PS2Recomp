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
program --install <disc>     the same install from the command line
program --prepare [--game=<disc>]
                             the same install for another launcher: no
                             window, its progress as lines
program --check <disc>       says whether an .iso or a folder is the game's
                             disc, and installs nothing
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

**The launcher** (`src/ui/launcher.cpp`): Play, Settings, Quit, over a picture
of the game's own.

- *Settings* shows the lines of the game's settings menu (F2 in the game: the
  runtime's lines and the game's, from the same tables), the launcher's own
  lines at the end of the System page, and the keyboard's keys. A change is
  written to `settings.ini` at once, on the key's own line, with every comment
  and every other line left as it was. Restore Defaults goes back to the
  values of the settings file the port ships.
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
Interface Language on the System page changes it later.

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

## What a game gives

`include/ps2x_launcher.h` has the description, `ps2x::launcher::Game`: the
game's name and title, the program's name, the prefix of its environment
variables, its version, the disc's serial, executable and SHA-1, an accent
colour, the function that adds its lines to the settings menu, the settings
file it ships, where its releases are, and the runtime's entry point. What a
game leaves out is not shown: `credits` and `creditsNote` are the Credits
panel, `githubUrl` and `kofiUrl` the footer's links, and a launcher without
them has neither. Two things are worth a word:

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
| `<PREFIX>_SETUP_ADD=<path>` | Adds a file or folder as the setup's buttons would. |
| `<PREFIX>_SETUP_AUTO=<n>` | Presses the primary button of the setup's next n pages. With `<PREFIX>_LAUNCHER_AUTO=quit` as well, the page an install ends on is closed once saved, and the launcher behind it quits: the test ends by itself. |
| `<PREFIX>_SETUP_GRAB=<prefix>` | Every page of the setup saved as `<prefix>_<n>.png`. |
| `<PREFIX>_LAUNCHER_OPEN=settings[:<n>]`, `update`, `credits` or `language` | Opens a panel of the launcher at start; n is the settings page, from 0. `language` is the first start's Language page, whatever has been chosen; in the setup too, where it is the first of the pages `<PREFIX>_SETUP_AUTO` presses through. |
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
