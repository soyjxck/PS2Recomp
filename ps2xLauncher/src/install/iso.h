// The installer's disc reader: an ISO 9660 image, or a folder holding the
// disc's files, checked to be the game's disc (Game::serial) by SYSTEM.CNF and
// the hash of its executable, then copied into the install. The whole install
// is install/install.h.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace ps2x::launcher
{
    namespace fs = std::filesystem;

    // A path as UTF-8, for messages and the UI.
    std::string utf8(const fs::path &p);
    fs::path pathFromUtf8(const std::string &text);

    // What the system says of an error, as UTF-8 (in the system's own
    // language), for a message that says why.
    std::string errorText(const std::error_code &ec);

    // SHA-1 of a file as lowercase hex; "" if it cannot be read.
    std::string sha1File(const fs::path &p);

    // A disc to install from. Paths use '/' and the disc's upper case; offset
    // is the byte offset in the image (unused for a folder).
    struct DiscFile
    {
        std::string path;
        fs::path source; // a folder's own file, whatever its case
        uint64_t offset = 0;
        uint64_t size = 0;
    };

    struct Disc
    {
        bool isImage = false;
        fs::path source;
        std::vector<DiscFile> files;
        uint64_t total = 0;
    };

    // List the disc and check it is the right one. On failure `err` is one
    // sentence saying what is wrong and what to do.
    bool openDisc(const fs::path &source, Disc *disc, std::string *err);

    // Read one of the disc's files whole (SYSTEM.CNF, the executable).
    bool readDiscFile(const Disc &disc, const std::string &path, std::vector<uint8_t> *out);

    // Copy the disc's files into `dest` (created). progress(done, total)
    // returns false to cancel.
    bool copyDisc(const Disc &disc, const fs::path &dest, const std::function<bool(uint64_t, uint64_t)> &progress,
                  std::string *err);
}
