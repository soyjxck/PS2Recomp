#ifndef PS2X_LAUNCHER_H
#define PS2X_LAUNCHER_H

// A recompiled game as a player gets it: one program that installs the game
// from the player's own disc the first time it is started (the setup), opens
// on a launcher each time after that (Play, the settings, the game's files)
// and then runs the game on the runtime.
//
// The game's own main() describes the game and hands over:
//
//   int ps2x_runtime_main(int argc, char *argv[]);   // ps2xRuntime/src/main.cpp,
//                                                    // compiled with PS2X_RUNTIME_MAIN
//   int main(int argc, char *argv[])
//   {
//       ps2x::launcher::Game game;
//       game.name = "Drakengard 2";
//       ...
//       game.runtimeMain = &ps2x_runtime_main;
//       return ps2x::launcher::run(argc, argv, game);
//   }
//
// What the program then takes on its command line (`program` is Game::program):
//
//   program                      the installed game: the setup first while it
//                                is not installed, else the launcher (unless
//                                the settings switch it off), then the game
//   program --play               the installed game at once, no launcher
//   program --launcher           the launcher, whatever the settings say
//   program --setup              the setup, even when the game is installed
//   program --install <disc> [<patch>]
//                                the same install from the command line
//                                (<disc>: the .iso, or the folder holding the
//                                disc's files; <patch>: a patch of it the
//                                game knows, Game::discVariants)
//   program --prepare [--game=<disc>]
//                                the same install for a launcher that runs it
//                                with no window (RecompLauncher, Quiver
//                                Launcher): "progress <0 to 1> <step>" lines
//                                on stdout, and nothing done where the game
//                                is installed already
//   program --check <disc>       says on stdout whether that .iso or folder
//                                is the game's disc, by the setup's check,
//                                and returns 0 if it is, else 1; nothing is
//                                installed (of a patch: whether the game
//                                knows it)
//   program --patch <patch> <file> <result>
//                                applies a patch (an .xdelta: VCDIFF as
//                                xdelta3 writes it) to a file, into a new one
//   program --import-saves <file or folder> [--card=2] [--replace] [--all]
//                                puts the game's saves (Game::saveFolders)
//                                from a memory card (PCSX2's .ps2, or its
//                                folder card) or a save (.psu, .max, .sps,
//                                .xps, or a save's folder) on the installed
//                                game's card (game/mc0; --card=2: game/mc1).
//                                A save there already is kept unless
//                                --replace; --all takes other games' too
//   program --export-save <name> <file.psu> [--card=2]
//                                writes the save of that folder of the card
//                                as a .psu, for an emulator, a console or
//                                another port
//   program --list-saves [<file or folder>]
//                                lists the saves on the installed game's
//                                cards, or in a card or save file
//   program <guest executable>   the runtime on that file, as it is: what the
//                                test and recording scripts of a source tree do
//
// The game is installed beside the program (in ~/Library/Application Support
// on a Mac, when the program sits in an .app bundle), or in the folder
// <ENVIRONMENT>_INSTALL_BASE names: its disc's files in game/, settings.ini
// beside them. Built without PS2X_ENABLE_DEBUG_UI there are no windows: the
// command line installs, and the game starts at once.
//
// The launcher, the setup and the settings menu speak the player's language
// where there is a catalogue for it in the lang folder beside the program
// (runtime/ps2_lang.h; Readme.md, "Languages"). What a game says of itself
// here it says in English: its name, its credits' roles and owners, their
// note, and the lines it adds to the settings menu are looked up as they
// are shown. A game that ships a catalogue of its own for them marks them
// with TR_NOOP("...") for tools/lang.py; one that does not is shown as it
// is written.
//
// Readme.md beside this library has the settings, the tests' switches and how
// a game's CMake takes it in.

#include <cstdint>
#include <filesystem>
#include <vector>

namespace ps2x::launcher
{
    struct Colour
    {
        uint8_t red = 0, green = 0, blue = 0;
    };

    // A picture, four bytes a pixel: red, green, blue, alpha.
    struct Picture
    {
        std::vector<uint8_t> rgba;
        int width = 0, height = 0;
    };

    // A variable the installed game is started with unless it is set already.
    struct EnvironmentDefault
    {
        const char *name = "";
        const char *value = "";
    };

    // A file of a variant of the game's disc (DiscVariant): its path on the
    // disc, its size, by which the variant is told apart without reading
    // it, and its SHA-1, checked as it is installed.
    struct VariantFile
    {
        const char *path = ""; // "D_VOICE.BIN", from the disc's root, as the disc names it
        uint64_t size = 0;
        const char *sha1 = ""; // lowercase hex, or "" for none
    };

    // The patch that makes a variant out of the release's disc image, which
    // a player brings: VCDIFF, as xdelta3 writes it. The setup applies it as
    // it installs, and nothing of it ships with the port.
    struct VariantPatch
    {
        const char *name = "";     // its file's name as published, which the setup looks for beside an image
        uint64_t size = 0;         // its size, and
        const char *headSha1 = ""; // the SHA-1 of its first megabyte: how it is known, cheaply
        uint64_t imageSize = 0;    // the size of the release's image it applies to (a Redump image), and
        const char *imageMd5 = ""; // that image's MD5, as Redump lists it, for the message that names it
    };

    // A version of the game's disc that the community made from the release
    // the build was recompiled from: an undub, a translation. Its executable
    // is the release's (Game::bootSha1), so the recompiled code runs it,
    // unless it has one of its own (bootSha1); files of its own (`files`,
    // all of them) tell it apart. The setup
    // installs it from a disc of it (an image or a folder) or from the
    // release's image and its patch, and keeps it beside the release's files
    // (in `folder`) or in their place, as the player chooses.
    struct DiscVariant
    {
        // What it is, after "the": "undub v1.0a (Japanese voices)". In the
        // player's language where the game's catalogue has it.
        const char *name = "";
        std::vector<VariantFile> files;
        // Where its files go when it is kept beside the release's, inside
        // the game's folder: "undub" for game/undub. The game gives them to
        // the runtime as its disc overlay (runtime/ps2_disc_overlay.h) when
        // its settings ask for them. "" for a variant that is only ever
        // installed in the place of the release.
        const char *folder = "";
        // The setup's choice to keep the release's files beside it, as the
        // player knows them ("Keep the English voices as well"); "" says it
        // with the release's name.
        const char *keepLabel = "";
        // What the settings file is given once it is installed beside the
        // release, so that the game plays it ("game.voices=japanese"), and
        // the sentence that says how to go back ("Voices, on the Sound page
        // of the settings, switches between the two."). "" for neither.
        const char *setting = "";
        const char *settingNote = "";
        VariantPatch patch; // a patch with no name for none
        // The SHA-1 of its executable where it has one of its own: a
        // translation that rewrites it, the build then being recompiled from
        // the variant's (Ys V's English patch). "" for the release's. With
        // one, the executable is one of `files` too.
        const char *bootSha1 = "";
    };

    // An entry of the launcher's Credits panel: whose work it is, what it
    // does in the port, and its owner's line (who holds it, under which
    // licence). The last two may be "", and are shown in the player's
    // language where the game's catalogue has them; the name is a name.
    struct Credit
    {
        const char *name = "";  // "PS2Recomp"
        const char *role = "";  // "The recompiler and the runtime."
        const char *owner = ""; // "ran-j and its contributors. GPL-3.0."
    };

    struct Game
    {
        // "Drakengard 2": in sentences and window titles ("Drakengard 2
        // Recompiled"). A sentence has it in the player's language, where the
        // game's catalogue gives it another; the title is the same in all.
        const char *name = "";
        // The title at the top left of the launcher: the word, and a mark
        // after it in the accent colour ("DRAKENGARD", "2"; the mark may be "").
        const char *titleWord = "";
        const char *titleMark = "";
        // "drakengard2": the program's name, for the usage text and the log
        // file (drakengard2.log).
        const char *program = "";
        // "DRAKENGARD2": what the environment variables start with
        // (DRAKENGARD2_INSTALL_BASE, DRAKENGARD2_LAUNCHER, the tests' switches).
        const char *environment = "";
        // "v0.1.0", or whatever the build calls this tree.
        const char *version = "";

        // The disc the build was recompiled from. Only that one is installed:
        // SYSTEM.CNF must boot `bootFile`, and the file must have this SHA-1.
        const char *serial = "";   // "SLUS-21373"
        const char *release = "";  // "USA", for "the US disc" in messages (a region's code: the same in every language)
        const char *bootFile = ""; // "SLUS_213.73"
        const char *bootSha1 = ""; // lowercase hex
        double discGigabytes = 0;  // about how much space an install takes
        // Versions of that disc the community made that the setup knows (an
        // undub), each with the patch that makes it; none for a game that
        // knows none, whose setup installs the release alone.
        std::vector<DiscVariant> discVariants;
        // False where the release's disc is not the game by itself: the build
        // was recompiled from a variant's executable (DiscVariant::bootSha1;
        // Ys V, from the Japanese disc and the English patch). The setup then
        // installs the release only with a patch that makes such a variant,
        // or a disc of the variant, and never keeps the release beside it.
        bool releaseAlone = true;

        // The accent, and the same lit up (a button under the pointer).
        Colour accent{196, 30, 45}, accentBright{222, 50, 64};

        // Adds the game's own lines to the settings menu (ps2x::addSettingRow,
        // runtime/ps2_settings_menu.h), so that the launcher's Settings show
        // the lines F2 shows in the game. Called once, with no runtime made.
        void (*addSettingRows)() = nullptr;

        // The picture behind the launcher and the setup: something of the
        // game's own, made from the player's install in `gameFolder` (nothing
        // of a game ships with its port). Any thread; false for none, and the
        // window then has a plain background in the accent.
        bool (*keyArt)(const std::filesystem::path &gameFolder, Picture *picture) = nullptr;

        // Where the port's releases are, on GitHub: "owner/repository". The
        // launcher looks there for a newer one and installs it in place
        // (Windows). "" for a port that has none. Not looked at while
        // RECOMPLAUNCHER is set in the environment: the launcher that set it
        // brings the port's releases itself.
        const char *repository = "";

        // The settings file the port ships, as its text. It is written where
        // a player has none, and it is what Restore Defaults goes back to, in
        // the launcher and in the game's own settings menu.
        const char *defaultSettings = "";

        // The game's list of achievements, as its text (the runtime's
        // runtime/ps2_achievements.h says what a list is), or "" for a game
        // without one. With a list the launcher's menu has an Achievements
        // entry: every entry of the list, and what the player has unlocked.
        const char *achievements = "";

        // The launcher's Credits panel, opened by a word in its footer: who
        // made the port, what it is built on with each licence, thanks. In
        // two columns, in this order. Empty for a port that shows none: the
        // footer then has no such word.
        std::vector<Credit> credits;
        // A sentence or two at the panel's foot (where the full notices are,
        // whose the game's names are), or "".
        const char *creditsNote = "";

        // Links at the right of the launcher's footer, each with its icon,
        // opened in the player's browser: the port's page on GitHub, and
        // where its author can be thanked on Ko-fi. Whole https addresses;
        // "" for a link the port does not show.
        const char *githubUrl = "";
        const char *kofiUrl = "";

        // What tools start a game from a source tree with; keep the two in step.
        std::vector<EnvironmentDefault> environmentDefaults;

        // The memory card folders that are the game's, or that it reads: the
        // start of each name ("BISLPM-66360" for Ys V's own; "BISLPM-65926"
        // for Ys IV's, which it links). --import-saves takes only those from
        // a card unless told --all, and --list-saves marks them. Empty: any.
        std::vector<const char *> saveFolders;

        // The runtime's entry point.
        int (*runtimeMain)(int argc, char *argv[]) = nullptr;
    };

    // The whole program: see the top of this file. `game` must outlive the call.
    int run(int argc, char *argv[], const Game &game);

    // For a game's keyArt: a frame of one of its movies. The movie is the
    // PlayStation 2 kind (.PSS, MPEG-2 video in a program stream), alone in
    // `file` or inside an archive of them, where it starts at `start`. The
    // picture is the `frame`-th, counted from 0, of the first group of
    // pictures that starts `skip` bytes into the movie or later (so that a
    // frame far in is found without decoding the movie up to it), without
    // the black bands above and below a wide picture. False where there is
    // no such frame, and in a build without the movie decoder
    // (PS2X_ENABLE_FFMPEG).
    bool movieFrame(const std::filesystem::path &file, uint64_t start, uint64_t skip, int frame, Picture *picture);
}

#endif // PS2X_LAUNCHER_H
