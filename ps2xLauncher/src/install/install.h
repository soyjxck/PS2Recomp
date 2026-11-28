// The installer's core, shared by the setup window (ui/setup.cpp) and the
// command line (--install <disc>).
//
// What the player gives it: their own disc of the game (Game::serial), as an
// .iso image or as a folder holding the disc's files. install/iso.h checks it
// is that disc. Where it goes, under `base`:
//   game/                the disc's files; the runtime's cdrom0: root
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
        bool set() const { return files != 0; }
    };

    // False with `err` (one sentence: what is wrong and what to do) if it is
    // not the disc. Reads the disc's directory and hashes its executable.
    bool identify(const fs::path &p, Source *source, std::string *err);

    // Free space on the drive `base` is (or will be) on; 0 if unknown.
    uint64_t freeBytes(const fs::path &base);

    // progress(done, total, what) returns false to cancel.
    bool install(const fs::path &base, const Source &source,
                 const std::function<bool(uint64_t, uint64_t, const std::string &)> &progress, std::string *err);

    // --install <disc>: identify, install, report on stdout.
    int installCli(const fs::path &base, const fs::path &source);
}
