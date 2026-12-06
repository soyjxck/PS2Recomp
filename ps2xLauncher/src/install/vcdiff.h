// A decoder of patches: VCDIFF (RFC 3284) as xdelta3 writes it, the format
// the community's patches of a disc come in (an undub, a translation). The
// setup applies the one a game knows (Game::discPatches) as it installs, and
// `program --patch` applies any to a file, so that a player needs no other
// tool on any system.
//
// What it takes of the format: the default code table and address cache,
// windows that copy from the source (VCD_SOURCE) or from the result made so
// far (VCD_TARGET), and xdelta3's own additions: an application header,
// 64-bit source positions, the Adler-32 of each window's result (checked),
// and the secondary compression of a window's three sections with LZMA, which
// xdelta3 writes as one .xz stream for each kind of section, carried on from
// window to window (decoded with XZ Embedded, ps2xRuntime/third_party). Not
// taken: a code table of the patch's own, and xdelta3's two other secondary
// compressors (DJW, FGK), which its command line uses only when asked.
//
// Nothing is held whole: a window's result (8 MB as xdelta3 makes them) and
// its sections at a time, and the source through a cache of blocks.
#pragma once

#include "install/iso.h"

#include <cstdint>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace ps2x::launcher::vcdiff
{
    // Where the decoder reads the file the patch was made against.
    class Source
    {
    public:
        virtual ~Source() = default;
        virtual uint64_t size() const = 0;
        // False where the range is not all in the file, or a read fails.
        virtual bool read(uint64_t offset, uint8_t *to, size_t size) = 0;
    };

    // Where the result goes, in order from its first byte. `read` gives back
    // bytes written before, for a window that copies from them (VCD_TARGET).
    class Target
    {
    public:
        virtual ~Target() = default;
        virtual bool write(const uint8_t *data, size_t size, std::string *err) = 0;
        virtual bool read(uint64_t offset, uint8_t *to, size_t size) = 0;
    };

    // The start of a patch.
    struct Header
    {
        int secondary = 0;       // xdelta3's secondary compressor: 0 none, 2 LZMA
        std::string application; // xdelta3's: the names of the two files it was made from, "target//source/"
    };

    // Is `patch` a VCDIFF file, and one this decoder takes? False with `err`
    // (one sentence) where it is not.
    bool readHeader(const fs::path &patch, Header *header, std::string *err);

    // The patch applied: `source` read as it asks, the result written to
    // `target` window by window. progress(done, total) is in bytes of the
    // patch read, and returns false to cancel. False with `err` (one
    // sentence) where the patch is damaged, is not for this source (a window
    // whose result does not have the Adler-32 the patch gives for it), or a
    // write fails.
    bool apply(const fs::path &patch, Source &source, Target &target,
               const std::function<bool(uint64_t, uint64_t)> &progress, std::string *err);

    // A file as the source: read through a cache of 1 MB blocks.
    class FileSource : public Source
    {
    public:
        bool open(const fs::path &file);
        uint64_t size() const override { return bytes; }
        bool read(uint64_t offset, uint8_t *to, size_t size) override;

    private:
        struct Block
        {
            uint64_t index = ~0ull;
            uint64_t used = 0;
            std::vector<uint8_t> data;
        };
        std::ifstream in;
        uint64_t bytes = 0, clock = 0;
        std::vector<Block> blocks;
        const Block *block(uint64_t index);
    };

    // --patch <patch> <source> <result>: the patch applied to a file, the
    // result written next to `result` and moved into place once whole.
    // Says what it does on stdout; 0 when done, 1 with the reason.
    int patchCli(const fs::path &patch, const fs::path &source, const fs::path &result);
}
