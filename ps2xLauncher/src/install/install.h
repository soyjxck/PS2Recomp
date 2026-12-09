// The installer's core, shared by the setup window (ui/setup.cpp) and the
// command line (--install <disc>, and --prepare for another launcher).
//
// What the player gives it: their own disc of the game (Game::serial), as an
// .iso image or as a folder holding the disc's files. install/iso.h checks it
// is that disc. Or a variant of it the game knows (Game::discVariants: an
// undub), as a disc of it, or as the release's image and the patch that makes
// it (install/vcdiff.h decodes it; install/variant.cpp applies it). Where it
// goes, under `base`:
//   game/                the disc's files; the runtime's cdrom0: root
//   game/<folder>        a variant's own files, kept beside the release's
//                        (DiscVariant::folder), which the game asks the
//                        runtime for in their place when its settings say
//   game/mc0, game/mc1   the memory cards the runtime keeps there (saves):
//                        never touched by an install
// The disc is copied into game/setup.partial/ and moved into place once it is
// whole, the executable last, so a failure, a cancel or a crash leaves no
// half-installed game that looks installed.
#pragma once

#include "install/iso.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ps2x::launcher
{
    // This program's own file.
    fs::path executablePath();

    // Where the game is installed: <ENVIRONMENT>_INSTALL_BASE if set (tests,
    // and builds run from a source tree); else the folder of the executable,
    // or on a Mac, when that is inside an .app bundle,
    // ~/Library/Application Support/<the game's name> Recompiled.
    fs::path installBase();

    // The executable the game starts from, relative to `base`: "game/SLUS_213.73".
    std::string bootPath();

    // What is installed under `base`.
    struct Status
    {
        bool disc = false;
        int variant = -1;        // which of Game::discVariants game/ holds; -1 the release
        std::vector<int> beside; // variants kept beside it, each in its folder
        bool ready() const { return disc; }
    };
    Status installed(const fs::path &base);

    // Removes what an install that was cut short (a crash, the power) left
    // of its copy: up to the whole disc, which nothing else would remove
    // while the game that was installed before still counts as installed.
    // Not while an install runs.
    void clearStaging(const fs::path &base);

    // What the player picked.
    struct Source
    {
        fs::path path;
        bool image = false;
        uint64_t bytes = 0; // what installing it writes
        size_t files = 0;
        int variant = -1;   // which of Game::discVariants it is; -1 the release
        bool set() const { return files != 0; }
    };

    // A patch the player picked: one that makes a variant of the disc the
    // game knows (Game::discVariants, DiscVariant::patch).
    struct Patch
    {
        fs::path path;
        int variant = -1;
        bool set() const { return variant >= 0; }
    };

    // True where what the player gave is the release alone and the release
    // is not the game by itself (Game::releaseAlone), with `why` the
    // sentence that says what to add.
    bool needsPatch(const Source &source, const Patch &patch, std::string *why);

    // "the US release", "the undub v1.0a (Japanese voices)": a variant (-1
    // for the release), as a sentence names it in the player's language.
    std::string variantName(int variant);
    // What a variant's own files take.
    uint64_t variantBytes(int variant);

    // Does `p` begin as a VCDIFF file does (an .xdelta)?
    bool looksLikePatch(const fs::path &p);
    // Is it a patch the game knows: its size and the SHA-1 of its first
    // megabyte? False with `err` (one sentence) where it is not.
    bool identifyPatch(const fs::path &p, Patch *patch, std::string *err);
    // A patch the game knows in the folder of the image `image`, found by
    // its size: one the player downloaded beside it, whatever its name.
    bool patchBeside(const fs::path &image, Patch *patch);
    // Can `patch` be applied to `source`: the release's image, of the size
    // of the one the patch was made for? False with `err` where not.
    bool patchApplies(const Source &source, const Patch &patch, std::string *err);
    // The patch applied to `image`, and of what it makes only the variant's
    // files written, into `folder`, each checked as the game describes it,
    // and the executable checked to be the release's. Nothing is held
    // whole, and the image the patch makes is never written.
    bool applyPatch(const fs::path &image, const Patch &patch, const fs::path &folder,
                    const std::function<bool(uint64_t, uint64_t)> &progress, std::string *err);

    // False with `err` (one sentence: what is wrong and what to do) if it is
    // not the disc. Reads the disc's directory and hashes its executable.
    bool identify(const fs::path &p, Source *source, std::string *err);

    // Free space on the drive `base` is (or will be) on; 0 if unknown.
    uint64_t freeBytes(const fs::path &base);

    // progress(done, total, what) returns false to cancel.
    bool install(const fs::path &base, const Source &source,
                 const std::function<bool(uint64_t, uint64_t, const std::string &)> &progress, std::string *err);

    // The same with a variant (Game::discVariants): `source` a disc of it,
    // or the release's image with `patch`, which makes it. Its own files go
    // into its folder beside the release's files where `keepRelease` and
    // those are installed already or come with it (canKeepRelease), else in
    // their place, the variant being the game. A release's files that are
    // installed already are not copied again. With no variant (no patch, a
    // disc of the release) it is the install above.
    bool install(const fs::path &base, const Source &source, const Patch &patch, bool keepRelease,
                 const std::function<bool(uint64_t, uint64_t, const std::string &)> &progress, std::string *err);
    // Whether that install can keep the release's files beside the variant.
    bool canKeepRelease(const Status &have, const Source &source, const Patch &patch);
    // The settings file `settings` given what the variant asks of it once it
    // is installed beside the release (DiscVariant::setting), the rest of
    // the file as it was; it is made from the port's where there is none.
    // False where the variant asks nothing or the file cannot be written.
    bool selectVariant(const fs::path &settings, int variant);
    // About what it writes.
    uint64_t installBytes(const Status &have, const Source &source, const Patch &patch, bool keepRelease);

    // --install <disc> [<patch>]: identify, install, report on stdout. A
    // variant goes beside the release's files where it can.
    int installCli(const fs::path &base, const fs::path &source, const fs::path &patch = fs::path());

    // --check <disc>: whether `source` (an .iso, or a folder holding a
    // disc's files) is the game's disc, by the setup's own check (identify),
    // with nothing installed. *said is the line for it:
    //   <path>: Drakengard 2 (US) SLUS-21373, disc image (3.27 GB to install)
    // or "<path>: <what is wrong, and what to do>". checkCli says it on
    // stdout and returns 0 for the game's disc, 1 for anything else.
    bool checkDisc(const fs::path &source, std::string *said);
    int checkCli(const fs::path &source);

    // --prepare [--game=<disc>]: the setup for a launcher that runs it with
    // no window (RecompLauncher's and Quiver Launcher's "prepare" step, a
    // port's recomplauncher.json). `arguments` are those after --prepare:
    // the disc, an .iso or the folder holding its files, comes as
    // --game=<path>, and anything else is left out with a word on stderr. A
    // game that is installed already is left alone, so a run with nothing to
    // do ends at once ("progress 1.000 Already installed"), with a disc or
    // without one. It says, a line at a time and each written out at once:
    //   progress <0 to 1> <what it is doing>
    //   wrong-input game <why>     the disc given is not the game's
    // and returns 0 once the game is installed and ready to play, else 1
    // with the reason on the last line. prepareCli says them on stdout;
    // prepare hands each line to `say`.
    int prepare(const fs::path &base, const std::vector<std::string> &arguments,
                const std::function<void(const std::string &)> &say);
    int prepareCli(const fs::path &base, const std::vector<std::string> &arguments);
}
