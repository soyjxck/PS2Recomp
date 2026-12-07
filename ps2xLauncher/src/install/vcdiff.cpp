// The decoder of patches: see install/vcdiff.h. RFC 3284 has the format;
// what xdelta3 adds to it is said where it is read. What it says of a patch
// that cannot be applied it says in the player's language (runtime/ps2_lang.h).
#include "install/vcdiff.h"
#include "game.h"
#include "runtime/ps2_lang.h"

#include "../../../ps2xRuntime/third_party/xz-embedded/xz.h" // XZ Embedded, compiled into the runtime; by its path (CMakeLists.txt says why)

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <system_error>

namespace ps2x::launcher::vcdiff
{
    namespace
    {
        constexpr uint8_t kMagic[4] = {0xD6, 0xC3, 0xC4, 0x00};

        // The header's indicator.
        constexpr uint8_t kHeaderSecondary = 0x01, kHeaderCodeTable = 0x02, kHeaderApplication = 0x04;
        // A window's indicator: where it copies from, and (xdelta3's) a checksum of its result.
        constexpr uint8_t kFromSource = 0x01, kFromTarget = 0x02, kWindowAdler32 = 0x04;
        // A window's delta indicator: which of its sections are compressed (xdelta3's secondary compression).
        constexpr uint8_t kDataCompressed = 0x01, kInstructionsCompressed = 0x02, kAddressesCompressed = 0x04;
        constexpr int kSecondaryLzma = 2;

        // Bounds that no patch of a disc comes near, so that a damaged one
        // asks for no absurd amount of memory: xdelta3 makes windows of 8 MB
        // by default and of 16 MB at most.
        constexpr uint64_t kMostWindow = 64ull << 20;
        constexpr uint64_t kMostSection = 128ull << 20;
        // The largest LZMA dictionary taken: xdelta3's -9 has 64 MB.
        constexpr uint32_t kMostDictionary = 64u << 20;

        // ---- the instructions (RFC 3284, 5.6) ----------------------------

        enum : uint8_t { kNoop = 0, kAdd = 1, kRun = 2, kCopy = 3 };

        struct Half
        {
            uint8_t type = kNoop, size = 0, mode = 0;
        };

        struct Code
        {
            Half first, second;
        };

        constexpr int kNear = 4, kSame = 3; // the default address cache

        // The default code table, as the RFC builds it.
        const std::array<Code, 256> &codeTable()
        {
            static const std::array<Code, 256> table = []
            {
                std::array<Code, 256> t{};
                size_t i = 0;
                t[i++] = {{kRun, 0, 0}, {}};
                for (uint8_t size = 0; size <= 17; ++size)
                    t[i++] = {{kAdd, size, 0}, {}};
                for (uint8_t mode = 0; mode < 2 + kNear + kSame; ++mode)
                {
                    t[i++] = {{kCopy, 0, mode}, {}};
                    for (uint8_t size = 4; size <= 18; ++size)
                        t[i++] = {{kCopy, size, mode}, {}};
                }
                for (uint8_t mode = 0; mode < 2 + kNear + kSame; ++mode)
                {
                    const uint8_t mostCopy = mode < 6 ? 6 : 4;
                    for (uint8_t add = 1; add <= 4; ++add)
                        for (uint8_t copy = 4; copy <= mostCopy; ++copy)
                            t[i++] = {{kAdd, add, 0}, {kCopy, copy, mode}};
                }
                for (uint8_t mode = 0; mode < 2 + kNear + kSame; ++mode)
                    t[i++] = {{kCopy, 4, mode}, {kAdd, 1, 0}};
                return t;
            }();
            return table;
        }

        // The addresses of COPY, each window's own (RFC 3284, 5.1 to 5.4).
        struct AddressCache
        {
            uint64_t nearby[kNear] = {};
            int next = 0;
            uint64_t same[kSame * 256] = {};

            void reset()
            {
                std::memset(nearby, 0, sizeof(nearby));
                std::memset(same, 0, sizeof(same));
                next = 0;
            }

            void update(uint64_t address)
            {
                nearby[next] = address;
                next = (next + 1) % kNear;
                same[address % (kSame * 256)] = address;
            }
        };

        // An integer of the format: seven bits a byte, the first the
        // highest, every byte but the last with its top bit set. xdelta3
        // writes positions in the source as 64-bit ones.
        bool varint(const uint8_t *&at, const uint8_t *end, uint64_t *value)
        {
            uint64_t v = 0;
            for (int i = 0; i < 10 && at < end; ++i)
            {
                const uint8_t byte = *at++;
                if (v > (~0ull >> 7))
                    return false;
                v = (v << 7) | (byte & 0x7F);
                if ((byte & 0x80) == 0)
                {
                    *value = v;
                    return true;
                }
            }
            return false;
        }

        uint32_t adler32(const uint8_t *data, size_t size)
        {
            uint32_t a = 1, b = 0;
            while (size != 0)
            {
                const size_t run = std::min<size_t>(size, 5552); // the most bytes before the sums must be reduced
                for (size_t i = 0; i < run; ++i)
                {
                    a += data[i];
                    b += a;
                }
                a %= 65521;
                b %= 65521;
                data += run;
                size -= run;
            }
            return (b << 16) | a;
        }

        // ---- the patch, read in order ----------------------------------

        class Reader
        {
        public:
            bool open(const fs::path &path)
            {
                in.open(path, std::ios::binary);
                if (!in)
                    return false;
                std::error_code ec;
                total = static_cast<uint64_t>(fs::file_size(path, ec));
                buffer.resize(4u << 20);
                return !ec;
            }

            uint64_t position() const { return start + at; }
            uint64_t size() const { return total; }
            bool atEnd() { return at == end && !fill(); }

            bool byte(uint8_t *out) { return bytes(out, 1); }

            bool bytes(uint8_t *out, size_t size)
            {
                while (size != 0)
                {
                    if (at == end && !fill())
                        return false;
                    const size_t take = std::min(size, end - at);
                    std::memcpy(out, buffer.data() + at, take);
                    at += take;
                    out += take;
                    size -= take;
                }
                return true;
            }

            bool varint(uint64_t *value)
            {
                uint64_t v = 0;
                for (int i = 0; i < 10; ++i)
                {
                    uint8_t b = 0;
                    if (!byte(&b) || v > (~0ull >> 7))
                        return false;
                    v = (v << 7) | (b & 0x7F);
                    if ((b & 0x80) == 0)
                    {
                        *value = v;
                        return true;
                    }
                }
                return false;
            }

        private:
            bool fill()
            {
                start += end;
                at = end = 0;
                in.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
                end = static_cast<size_t>(in.gcount());
                return end != 0;
            }

            std::ifstream in;
            std::vector<uint8_t> buffer;
            size_t at = 0, end = 0;
            uint64_t start = 0, total = 0;
        };

        // The start of the patch: the magic, the header's indicator and what it says follows.
        bool header(Reader &reader, Header *out, std::string *err)
        {
            uint8_t magic[4] = {}, indicator = 0;
            if (!reader.bytes(magic, 4) || std::memcmp(magic, kMagic, 3) != 0 || !reader.byte(&indicator))
            {
                *err = tr("this is not a VCDIFF patch (the .xdelta files xdelta3 makes)");
                return false;
            }
            if (magic[3] != 0 || (indicator & ~(kHeaderSecondary | kHeaderCodeTable | kHeaderApplication)) != 0)
            {
                *err = tr("the patch is of a later version of the format, which is not supported");
                return false;
            }
            *out = Header();
            if (indicator & kHeaderSecondary)
            {
                uint8_t id = 0;
                if (!reader.byte(&id))
                {
                    *err = tr("the patch is cut short (an incomplete download?)");
                    return false;
                }
                if (id != kSecondaryLzma)
                {
                    *err = tr("the patch is compressed in a way that is not supported (xdelta3's DJW or FGK): make it "
                              "again with -S lzma or -S none");
                    return false;
                }
                out->secondary = id;
            }
            if (indicator & kHeaderCodeTable)
            {
                *err = tr("the patch has a code table of its own, which is not supported");
                return false;
            }
            if (indicator & kHeaderApplication)
            {
                uint64_t size = 0;
                if (!reader.varint(&size) || size > 65536)
                {
                    *err = tr("the patch is damaged (its header)");
                    return false;
                }
                out->application.resize(static_cast<size_t>(size));
                if (!reader.bytes(reinterpret_cast<uint8_t *>(out->application.data()), out->application.size()))
                {
                    *err = tr("the patch is cut short (an incomplete download?)");
                    return false;
                }
            }
            return true;
        }

        // ---- xdelta3's secondary compression ---------------------------

        // One .xz stream for each kind of section, which xdelta3 starts with
        // the first window that compresses that kind and carries on from
        // window to window: each section ends where the stream's data has
        // been flushed, so that it decodes whole by itself.
        struct XzStream
        {
            xz_dec *decoder = nullptr;
            bool ended = false;

            ~XzStream()
            {
                if (decoder)
                    xz_dec_end(decoder);
            }
        };

        // A section's bytes, compressed: the size it decompresses to, and the
        // stream's next piece. `section` is replaced by what it decompresses to.
        bool decompress(XzStream &stream, std::vector<uint8_t> &section, std::vector<uint8_t> &scratch)
        {
            static std::once_flag tables;
            std::call_once(tables, [] { xz_crc32_init(); });
            const uint8_t *at = section.data(), *end = at + section.size();
            uint64_t size = 0;
            if (!varint(at, end, &size) || size == 0 || size > kMostSection)
                return false;
            if (!stream.decoder)
            {
                stream.decoder = xz_dec_init(XZ_DYNALLOC, kMostDictionary);
                if (!stream.decoder)
                    return false;
            }
            else if (stream.ended) // a stream that ended before: a new one begins
            {
                xz_dec_reset(stream.decoder);
                stream.ended = false;
            }
            scratch.resize(static_cast<size_t>(size));
            xz_buf buffer{};
            buffer.in = at;
            buffer.in_size = static_cast<size_t>(end - at);
            buffer.out = scratch.data();
            buffer.out_size = scratch.size();
            for (;;)
            {
                const size_t inBefore = buffer.in_pos, outBefore = buffer.out_pos;
                const xz_ret result = xz_dec_run(stream.decoder, &buffer);
                if (result == XZ_STREAM_END)
                {
                    stream.ended = true;
                    break;
                }
                if (result != XZ_OK)
                    return false;
                if (buffer.in_pos == buffer.in_size && buffer.out_pos == buffer.out_size)
                    break;
                if (buffer.in_pos == inBefore && buffer.out_pos == outBefore)
                    return false; // the section ends before what it says it holds
            }
            if (buffer.in_pos != buffer.in_size || buffer.out_pos != buffer.out_size)
                return false;
            section.swap(scratch);
            return true;
        }
    }

    // ---- the source ------------------------------------------------------

    bool FileSource::open(const fs::path &file)
    {
        in.open(file, std::ios::binary);
        if (!in)
            return false;
        std::error_code ec;
        bytes = static_cast<uint64_t>(fs::file_size(file, ec));
        blocks.assign(32, Block()); // 32 MB: a window's copies come from a few places near each other
        return !ec;
    }

    const FileSource::Block *FileSource::block(uint64_t index)
    {
        constexpr uint64_t kBlock = 1u << 20;
        Block *oldest = &blocks[0];
        for (Block &b : blocks)
        {
            if (b.index == index)
            {
                b.used = ++clock;
                return &b;
            }
            if (b.used < oldest->used)
                oldest = &b;
        }
        const uint64_t at = index * kBlock;
        if (at >= bytes)
            return nullptr;
        oldest->data.resize(static_cast<size_t>(std::min<uint64_t>(kBlock, bytes - at)));
        in.clear();
        in.seekg(static_cast<std::streamoff>(at));
        in.read(reinterpret_cast<char *>(oldest->data.data()), static_cast<std::streamsize>(oldest->data.size()));
        if (static_cast<size_t>(in.gcount()) != oldest->data.size())
        {
            oldest->index = ~0ull;
            return nullptr;
        }
        oldest->index = index;
        oldest->used = ++clock;
        return oldest;
    }

    bool FileSource::read(uint64_t offset, uint8_t *to, size_t size)
    {
        constexpr uint64_t kBlock = 1u << 20;
        if (offset > bytes || size > bytes - offset)
            return false;
        while (size != 0)
        {
            const Block *b = block(offset / kBlock);
            if (!b)
                return false;
            const size_t within = static_cast<size_t>(offset % kBlock);
            const size_t take = std::min(size, b->data.size() - within);
            std::memcpy(to, b->data.data() + within, take);
            to += take;
            offset += take;
            size -= take;
        }
        return true;
    }

    // ---- the decoder -----------------------------------------------------

    bool readHeader(const fs::path &patch, Header *out, std::string *err)
    {
        Reader reader;
        if (!reader.open(patch))
        {
            *err = tr("the patch could not be opened");
            return false;
        }
        return header(reader, out, err);
    }

    bool apply(const fs::path &patch, Source &source, Target &target,
               const std::function<bool(uint64_t, uint64_t)> &progress, std::string *err)
    {
        Reader reader;
        if (!reader.open(patch))
        {
            *err = tr("the patch could not be opened");
            return false;
        }
        Header head;
        if (!header(reader, &head, err))
            return false;

        const std::array<Code, 256> &table = codeTable();
        XzStream streams[3]; // data, instructions, addresses
        std::vector<uint8_t> sections[3], scratch, result;
        AddressCache cache;
        uint64_t written = 0;

        char where[32];
        const auto damaged = [&](uint64_t at)
        {
            std::snprintf(where, sizeof(where), "%llu", static_cast<unsigned long long>(at));
            *err = trf("the patch is damaged (at byte {1}): download it again", where);
            return false;
        };

        while (!reader.atEnd())
        {
            const uint64_t windowAt = reader.position();
            uint8_t indicator = 0;
            if (!reader.byte(&indicator) || (indicator & ~(kFromSource | kFromTarget | kWindowAdler32)) != 0 ||
                (indicator & (kFromSource | kFromTarget)) == (kFromSource | kFromTarget))
                return damaged(windowAt);

            // Where its copies come from besides itself: a stretch of the
            // source, or of the result made so far.
            uint64_t segmentSize = 0, segmentAt = 0;
            if (indicator & (kFromSource | kFromTarget))
            {
                if (!reader.varint(&segmentSize) || !reader.varint(&segmentAt))
                    return damaged(windowAt);
                const uint64_t whole = (indicator & kFromSource) ? source.size() : written;
                if (segmentAt > whole || segmentSize > whole - segmentAt)
                {
                    if (indicator & kFromTarget)
                        return damaged(windowAt);
                    *err = tr("the patch reads past the end of the file it is applied to: it was made for another "
                              "file");
                    return false;
                }
            }

            uint64_t encoded = 0, windowSize = 0, sizes[3] = {};
            uint8_t delta = 0;
            if (!reader.varint(&encoded))
                return damaged(windowAt);
            const uint64_t encodingAt = reader.position();
            if (!reader.varint(&windowSize) || windowSize > kMostWindow || !reader.byte(&delta) ||
                (delta & ~(kDataCompressed | kInstructionsCompressed | kAddressesCompressed)) != 0 ||
                (delta != 0 && head.secondary == 0))
                return damaged(windowAt);
            for (uint64_t &size : sizes)
                if (!reader.varint(&size) || size > encoded)
                    return damaged(windowAt);
            uint8_t checksum[4] = {};
            if ((indicator & kWindowAdler32) && !reader.bytes(checksum, 4))
                return damaged(windowAt);
            for (int i = 0; i < 3; ++i)
            {
                sections[i].resize(static_cast<size_t>(sizes[i]));
                if (!reader.bytes(sections[i].data(), sections[i].size()))
                {
                    *err = tr("the patch is cut short (an incomplete download?)");
                    return false;
                }
            }
            if (reader.position() - encodingAt != encoded)
                return damaged(windowAt);
            for (int i = 0; i < 3; ++i)
                if ((delta & (1u << i)) && !decompress(streams[i], sections[i], scratch))
                    return damaged(windowAt);

            // The instructions, each with what it takes from the data and
            // the addresses.
            result.resize(static_cast<size_t>(windowSize));
            cache.reset();
            const uint8_t *data = sections[0].data(), *dataEnd = data + sections[0].size();
            const uint8_t *code = sections[1].data(), *codeEnd = code + sections[1].size();
            const uint8_t *addresses = sections[2].data(), *addressesEnd = addresses + sections[2].size();
            uint64_t here = 0;
            while (code < codeEnd)
            {
                const Code &pair = table[*code++];
                for (const Half *half : {&pair.first, &pair.second})
                {
                    if (half->type == kNoop)
                        continue;
                    uint64_t size = half->size;
                    if (size == 0 && !varint(code, codeEnd, &size))
                        return damaged(windowAt);
                    if (size > windowSize - here)
                        return damaged(windowAt);
                    uint8_t *to = result.data() + here;
                    if (half->type == kAdd)
                    {
                        if (size > static_cast<uint64_t>(dataEnd - data))
                            return damaged(windowAt);
                        std::memcpy(to, data, static_cast<size_t>(size));
                        data += size;
                    }
                    else if (half->type == kRun)
                    {
                        if (data >= dataEnd)
                            return damaged(windowAt);
                        std::memset(to, *data++, static_cast<size_t>(size));
                    }
                    else
                    {
                        // The address, in the string of the segment followed by this window's result.
                        const uint64_t herePlus = segmentSize + here;
                        uint64_t address = 0, read = 0;
                        if (half->mode == 0 || half->mode == 1)
                        {
                            if (!varint(addresses, addressesEnd, &read) || (half->mode == 1 && read > herePlus))
                                return damaged(windowAt);
                            address = half->mode == 0 ? read : herePlus - read;
                        }
                        else if (half->mode < 2 + kNear)
                        {
                            if (!varint(addresses, addressesEnd, &read))
                                return damaged(windowAt);
                            address = cache.nearby[half->mode - 2] + read;
                        }
                        else
                        {
                            if (addresses >= addressesEnd)
                                return damaged(windowAt);
                            address = cache.same[(half->mode - (2 + kNear)) * 256 + *addresses++];
                        }
                        cache.update(address);
                        if (address >= herePlus)
                            return damaged(windowAt);
                        uint64_t left = size;
                        if (address < segmentSize)
                        {
                            const uint64_t take = std::min(left, segmentSize - address);
                            const bool ok = (indicator & kFromSource)
                                                ? source.read(segmentAt + address, to, static_cast<size_t>(take))
                                                : target.read(segmentAt + address, to, static_cast<size_t>(take));
                            if (!ok)
                            {
                                *err = tr("a read failed in the file the patch is applied to");
                                return false;
                            }
                            to += take;
                            left -= take;
                            address += take;
                        }
                        if (left != 0)
                        {
                            // From this window's result, which may be the
                            // bytes being made: a run, copied a byte at a time.
                            const uint8_t *from = result.data() + (address - segmentSize);
                            if (from + left <= to)
                                std::memcpy(to, from, static_cast<size_t>(left));
                            else
                                for (uint64_t i = 0; i < left; ++i)
                                    to[i] = from[i];
                        }
                    }
                    here += size;
                }
            }
            if (here != windowSize || data != dataEnd || addresses != addressesEnd)
                return damaged(windowAt);
            if (indicator & kWindowAdler32)
            {
                const uint32_t wanted = static_cast<uint32_t>(checksum[0]) << 24 | static_cast<uint32_t>(checksum[1]) << 16 |
                                        static_cast<uint32_t>(checksum[2]) << 8 | checksum[3];
                if (adler32(result.data(), result.size()) != wanted)
                {
                    std::snprintf(where, sizeof(where), "%llu", static_cast<unsigned long long>(written));
                    *err = trf("the result is wrong from byte {1} on: the file the patch is applied to is not the one "
                               "it was made for, or the patch is damaged",
                               where);
                    return false;
                }
            }
            if (!target.write(result.data(), result.size(), err))
                return false;
            written += windowSize;
            if (!progress(reader.position(), reader.size()))
            {
                *err = tr("cancelled");
                return false;
            }
        }
        return true;
    }

    // ---- --patch ---------------------------------------------------------

    namespace
    {
        class FileTarget : public Target
        {
        public:
            bool open(const fs::path &file)
            {
                path = file;
                out.open(file, std::ios::binary | std::ios::trunc);
                return static_cast<bool>(out);
            }

            bool write(const uint8_t *data, size_t size, std::string *err) override
            {
                out.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
                if (!out)
                {
                    *err = trf("a write failed for {1} (is the drive full?)", utf8(path));
                    return false;
                }
                written += size;
                return true;
            }

            bool read(uint64_t offset, uint8_t *to, size_t size) override
            {
                if (offset > written || size > written - offset)
                    return false;
                out.flush();
                if (!back.is_open())
                    back.open(path, std::ios::binary);
                back.clear();
                back.seekg(static_cast<std::streamoff>(offset));
                back.read(reinterpret_cast<char *>(to), static_cast<std::streamsize>(size));
                return static_cast<size_t>(back.gcount()) == size;
            }

            bool close()
            {
                back.close();
                out.close();
                return static_cast<bool>(out);
            }

        private:
            fs::path path;
            std::ofstream out;
            std::ifstream back;
            uint64_t written = 0;
        };
    }

    int patchCli(const fs::path &patch, const fs::path &sourcePath, const fs::path &resultPath)
    {
        std::error_code ec;
        if (fs::equivalent(resultPath, sourcePath, ec) || fs::equivalent(resultPath, patch, ec))
        {
            std::printf("%s\n", tr("the result must be a new file, not the patch or the file it is applied to"));
            return 1;
        }
        Header head;
        std::string err;
        if (!readHeader(patch, &head, &err))
        {
            std::printf("%s: %s\n", utf8(patch).c_str(), err.c_str());
            return 1;
        }
        FileSource source;
        if (!source.open(sourcePath))
        {
            std::printf("%s: %s\n", utf8(sourcePath).c_str(), tr("it could not be opened"));
            return 1;
        }
        fs::path partial = resultPath;
        partial += ".partial";
        FileTarget target;
        if (!target.open(partial))
        {
            std::printf("%s\n", trf("could not write {1}", utf8(partial)).c_str());
            return 1;
        }
        std::printf("%s\n", trf("applying {1} to {2}", utf8(patch.filename()), utf8(sourcePath.filename())).c_str());
        int lastPercent = -1;
        const bool ok = apply(
            patch, source, target,
            [&](uint64_t done, uint64_t total)
            {
                const int percent = total != 0 ? static_cast<int>(done * 100 / total) : 100;
                if (percent != lastPercent)
                {
                    lastPercent = percent;
                    std::printf("\r%3d%%", percent);
                    std::fflush(stdout);
                }
                return true;
            },
            &err);
        std::printf("\n");
        const bool closed = target.close();
        if (!ok || !closed)
        {
            fs::remove(partial, ec);
            std::printf("%s\n", trf("the patch was not applied: {1}", ok ? trf("a write failed for {1} (is the drive full?)",
                                                                               utf8(partial))
                                                                         : err)
                                    .c_str());
            return 1;
        }
        fs::remove(resultPath, ec);
        fs::rename(partial, resultPath, ec);
        if (ec)
        {
            std::printf("%s\n", trf("could not move {1} into place: {2}", utf8(resultPath.filename()), errorText(ec)).c_str());
            return 1;
        }
        std::printf("%s\n", trf("written: {1}", utf8(resultPath)).c_str());
        return 0;
    }
}
