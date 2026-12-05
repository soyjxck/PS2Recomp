// .zip reading for the updater: see update/zip.h. What is wrong with an
// archive is said in the player's language (runtime/ps2_lang.h): the
// launcher shows it.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "update/zip.h"
#include "update/file.h"
#include "update/inflate.h"
#include "runtime/ps2_lang.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ps2x::launcher
{
    namespace fs = std::filesystem;
    using updatefile::File;
    using updatefile::utf8;

    namespace
    {
        uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
        uint32_t le32(const uint8_t *p) { return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16) | static_cast<uint32_t>(p[3]) << 24; }

        // The records of a .zip (PKWARE's APPNOTE): their signatures and fixed sizes.
        constexpr uint32_t kEndSig = 0x06054b50u;     // the end of the central directory
        constexpr uint32_t kCentralSig = 0x02014b50u; // an entry in the central directory
        constexpr uint32_t kLocalSig = 0x04034b50u;   // an entry's own header, before its data
        constexpr size_t kEndSize = 22, kCentralSize = 46, kLocalSize = 30;
    }

    bool zipList(const fs::path &zip, std::vector<ZipEntry> *entries, std::string *err)
    {
        entries->clear();
        std::error_code ec;
        const uint64_t size = fs::file_size(zip, ec);
        File in(zip, "rb");
        if (ec || in.f == nullptr || size < kEndSize)
        {
            *err = tr("cannot read the archive");
            return false;
        }
        // The end of central directory record: in the last 64 KB (its comment's most) and its own size.
        const uint64_t tail = std::min<uint64_t>(size, 65536u + kEndSize);
        std::vector<uint8_t> last(static_cast<size_t>(tail));
        if (!in.seek(size - tail) || !in.read(last.data(), last.size()))
        {
            *err = tr("cannot read the archive");
            return false;
        }
        size_t end = SIZE_MAX;
        for (size_t i = last.size() - kEndSize + 1; i-- > 0;)
        {
            if (le32(&last[i]) == kEndSig)
            {
                end = i;
                break;
            }
        }
        if (end == SIZE_MAX)
        {
            *err = tr("not a .zip archive");
            return false;
        }
        const uint32_t count = le16(&last[end + 10]), directorySize = le32(&last[end + 12]), directoryAt = le32(&last[end + 16]);
        if (directoryAt == 0xFFFFFFFFu || count == 0xFFFFu)
        {
            *err = tr("a ZIP64 archive, which is not read here");
            return false;
        }
        if (static_cast<uint64_t>(directoryAt) + directorySize > size)
        {
            *err = tr("the archive is cut short");
            return false;
        }
        std::vector<uint8_t> directory(directorySize);
        if (!in.seek(directoryAt) || (directorySize != 0 && !in.read(directory.data(), directory.size())))
        {
            *err = tr("cannot read the archive");
            return false;
        }
        for (size_t p = 0, i = 0; i < count; ++i)
        {
            if (p + kCentralSize > directory.size() || le32(&directory[p]) != kCentralSig)
            {
                *err = tr("the archive's directory is damaged");
                return false;
            }
            ZipEntry entry;
            const uint16_t flags = le16(&directory[p + 8]);
            entry.method = le16(&directory[p + 10]);
            entry.crc = le32(&directory[p + 16]);
            entry.csize = le32(&directory[p + 20]);
            entry.usize = le32(&directory[p + 24]);
            const uint16_t nameSize = le16(&directory[p + 28]), extraSize = le16(&directory[p + 30]), commentSize = le16(&directory[p + 32]);
            entry.header = le32(&directory[p + 42]);
            if (p + kCentralSize + nameSize > directory.size())
            {
                *err = tr("the archive's directory is damaged");
                return false;
            }
            entry.name.assign(reinterpret_cast<const char *>(&directory[p + kCentralSize]), nameSize);
            entry.dir = !entry.name.empty() && entry.name.back() == '/';
            if (flags & 1u)
            {
                *err = tr("an encrypted archive");
                return false;
            }
            if (!entry.dir && entry.method != 0 && entry.method != 8)
            {
                *err = trf("the archive uses a compression that is not read here ({1})", entry.method);
                return false;
            }
            if (entry.csize == 0xFFFFFFFFu || entry.usize == 0xFFFFFFFFu || entry.header == 0xFFFFFFFFu)
            {
                *err = tr("a ZIP64 archive, which is not read here");
                return false;
            }
            if (entry.name.empty() || entry.name.find("..") != std::string::npos || entry.name[0] == '/' || entry.name[0] == '\\')
            {
                *err = tr("the archive names a file outside its folder");
                return false;
            }
            if (entry.header + kLocalSize > size || entry.csize > size)
            {
                *err = tr("the archive is cut short");
                return false;
            }
            entries->push_back(entry);
            p += kCentralSize + static_cast<size_t>(nameSize) + extraSize + commentSize;
        }
        return true;
    }

    bool zipExtract(const fs::path &zip, const ZipEntry &entry, const fs::path &dest,
                    const std::function<bool(uint64_t)> &progress, std::string *err)
    {
        File in(zip, "rb");
        uint8_t local[kLocalSize];
        if (in.f == nullptr || !in.seek(entry.header) || !in.read(local, sizeof(local)) || le32(local) != kLocalSig ||
            !in.seek(entry.header + kLocalSize + le16(&local[26]) + le16(&local[28]))) // past its name and extra field
        {
            *err = trf("cannot read {1} from the archive", entry.name);
            return false;
        }
        std::error_code ec;
        fs::create_directories(dest.parent_path(), ec);
        File out(dest, "wb");
        if (out.f == nullptr)
        {
            *err = trf("cannot write {1}", utf8(dest));
            return false;
        }
        uint32_t crc = 0;
        uint64_t left = entry.csize, written = 0, taken = 0;
        bool cutShort = false, cancelled = false, unwritten = false;
        // The entry's next bytes as they are in the archive.
        const auto read = [&](uint8_t *to, size_t room) -> size_t
        {
            const size_t size = static_cast<size_t>(std::min<uint64_t>(room, left));
            if (size == 0)
                return 0;
            if (!in.read(to, size))
            {
                cutShort = true;
                return 0;
            }
            left -= size;
            taken += size;
            if (progress && !progress(taken))
            {
                cancelled = true;
                return 0;
            }
            return size;
        };
        // The file's next bytes.
        const auto write = [&](const uint8_t *from, size_t size)
        {
            if (written + size > entry.usize)
                return false; // more than the directory says: not the file it lists
            crc = zipCrc32(crc, from, size);
            written += size;
            if (std::fwrite(from, 1, size, out.f) != size)
                unwritten = true;
            return !unwritten;
        };
        bool whole = true;
        if (entry.method == 8)
        {
            whole = inflateRaw(read, write);
        }
        else
        {
            std::vector<uint8_t> buffer(1u << 16);
            for (size_t size; whole && (size = read(buffer.data(), buffer.size())) != 0;)
                whole = write(buffer.data(), size);
        }
        if (whole && std::fflush(out.f) != 0)
            unwritten = true;
        if (cancelled)
            *err = tr("cancelled");
        else if (unwritten)
            *err = tr("disk full or not writable");
        else if (cutShort)
            *err = tr("the archive is cut short");
        else if (!whole || written != entry.usize || crc != entry.crc)
            *err = trf("{1} in the archive is damaged (its checksum does not match)", entry.name);
        else
            return true;
        return false;
    }
}
