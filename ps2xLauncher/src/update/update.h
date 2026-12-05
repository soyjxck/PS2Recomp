// Updates from a port's GitHub releases, for the launcher (src/ui/launcher.cpp).
// Windows only for now: updatesSupported() says so, and elsewhere a check
// finds nothing and an install fails with a sentence.
//
// The check: when the launcher opens, it reads the repository's list of
// releases (not GitHub's "latest release", which leaves pre-releases out) and
// takes the newest whose version is above this build's and which has a zip
// for this platform with a SHA-256 digest.
//
// The install, once the player asks for it, in <program folder>/.update:
//   1. the zip is downloaded and checked against its size and the digest
//      GitHub lists for it;
//   2. it is unpacked (update/zip.h checks every entry's CRC-32);
//   3. each file is swapped in: the old one becomes <name>.old (Windows lets
//      a running program and its loaded DLLs be renamed) and the new one
//      takes its name. If one cannot be, every file swapped so far is put
//      back, so the folder is as it was.
// Never written: what UpdateTarget::keep names (the installed game with its
// memory cards) and, when the player has one, a file of
// UpdateTarget::keepIfPresent (the settings: the release's are the defaults).
// Then the launcher starts the new program and closes. Its first start
// removes the .old files and the work folder (updateCleanup) and says it was
// updated.
//
// The approach follows King Kong Recompiled's updater (MIT): the release's
// hash checked before anything is installed, files staged and then swapped
// with every old one put back on a failure, the game and the player's data
// never written.
//
// Tests, with the game's prefix (UpdateTarget::envPrefix):
//   <PREFIX>_UPDATE_AS=<version>  checks as that version
//   <PREFIX>_UPDATE_API=<file>    reads the release list from a file instead
//                                 of GitHub
//   <PREFIX>_UPDATE_ZIP=<zip>     installs that file in place of the download
//                                 (checked against the list's digest all the
//                                 same)
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace ps2x::launcher
{
    namespace fs = std::filesystem;

    // What the updater has to know of a game. Filled from the game's
    // description; copied by whatever runs on a thread.
    struct UpdateTarget
    {
        std::string repository;  // on GitHub, "owner/name": "soyjxck/dod2-recomp"
        std::string assetSuffix; // how the release's zip for this platform ends: "-win64.zip"
        std::string version;     // this build's: "0.1.0-alpha", "v0.1.0 alpha"
        std::string program;     // the file a release must hold, and what is started after one: "drakengard2.exe"
        std::string envPrefix;   // of the test switches above: "DRAKENGARD2"
        // Paths in the program folder, '/' separated, compared without regard
        // to case. One ending in '/' is a folder with all that is in it.
        std::vector<std::string> keep;          // never written: "game/"
        std::vector<std::string> keepIfPresent; // left alone when the player has one: "settings.ini"
    };

    // Whether this platform's program can be updated this way. Where it
    // cannot the launcher shows no update.
    bool updatesSupported();

    // A release the check found.
    struct Release
    {
        std::string tag;    // "v0.4.2-alpha"
        std::string label;  // "0.4.2 alpha", as the ports name their versions
        std::string page;   // the release's page on GitHub
        std::string notes;  // its notes, as written there (Markdown)
        std::string date;   // "2026-11-02"
        std::string url;    // the zip
        std::string name;   // the zip's file name
        uint64_t size = 0;  // its size
        std::string sha256; // its digest, 64 lowercase hex digits
    };

    // True when version `a` ("0.4.2-alpha", "v0.4.2 alpha", "0.5.0") is above
    // `b`: the numbers first, then a final release above a release candidate
    // above a beta above an alpha.
    bool versionNewer(const std::string &a, const std::string &b);

    // Whether `version` is a release's ("0.1.0-alpha", "v1.2"): numbers with a
    // point between them at its start. What a build from a source tree calls
    // itself ("dev", "992d085-dirty") is not, and such a build is never
    // offered an update.
    bool isReleaseVersion(const std::string &version);

    // The newest release in GitHub's release list `json` above version
    // `current` with an asset ending in `assetSuffix` that carries a SHA-256
    // digest. False when there is none (`err` says why when the list itself
    // was not readable).
    bool pickRelease(const std::string &json, const std::string &current, const std::string &assetSuffix, Release *out,
                     std::string *err);

    // Another launcher installs and updates the game: it was started by
    // RecompLauncher or Quiver Launcher, which set RECOMPLAUNCHER=1 for the
    // games they start (and for the setup step they run). The check is then
    // not made and the launcher has no line for it, so this updater never
    // replaces files that launcher put there.
    bool updatesByOtherLauncher();

    // This build's version as the check compares it (<PREFIX>_UPDATE_AS, else
    // the target's).
    std::string updateCurrentVersion(const UpdateTarget &target);

    // The check, on a thread of its own that nothing waits for: a slow answer
    // never holds up Play or Quit (the thread then ends by itself).
    struct UpdateCheck
    {
        bool found = false; // once collected
        Release release;
        std::string error;

        void start(const UpdateTarget &target);
        bool collect(); // true once, the frame it has finished

        struct State
        {
            std::atomic<bool> finished{false};
            bool found = false;
            Release release;
            std::string error;
        };
        std::shared_ptr<State> state;
    };

    // The download and install, on a thread of its own.
    struct UpdateJob
    {
        enum Step
        {
            kDownloading,
            kChecking,
            kUnpacking,
            kInstalling,
            kDone
        };
        std::atomic<int> step{kDownloading};
        std::atomic<uint64_t> done{0}, total{1}; // of the step: bytes, or files
        std::atomic<bool> cancel{false};         // heeded until the files are swapped in
        bool ok = false;                         // once collected
        bool changed = false;                    // a failure left the folder changed (files could not be put back)
        std::string error;

        ~UpdateJob(); // cancels and waits
        // `dir` is the program folder (updateProgramDir()).
        void start(const UpdateTarget &target, const fs::path &dir, const Release &release);
        bool collect(); // true once, the frame it has finished (joined)
        bool running() const { return thread.joinable(); }
        std::string what() const; // the step, for the progress line

        std::thread thread;
        std::atomic<bool> finished{false};
    };

    // At start: the .old files and the work folder an update left are removed
    // (on a thread, retried while the program that made them is still
    // closing). True when the last start was an update's, and *from is the
    // version it came from.
    bool updateCleanup(const UpdateTarget &target, const fs::path &dir, std::string *from);

    // The folder this program runs from: what an update replaces files in.
    fs::path updateProgramDir();

    // Starts dir/<program> afresh, with no arguments. False if it could not be.
    bool updateRestart(const UpdateTarget &target, const fs::path &dir);

    // An https page (a release's) in the player's browser.
    void openInBrowser(const std::string &url);
}
