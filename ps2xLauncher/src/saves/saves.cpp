// Saves in and out of a card folder: see saves.h. The layouts here are the
// ones these files are known to have (a card's: Sony's, as ps2sdk's mcman
// reads it; the others as their tools write them).
#include "saves/saves.h"
#include "install/iso.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <fstream>
#include <system_error>

namespace ps2x::launcher::saves
{
    namespace fs = std::filesystem;

    namespace
    {
        // A card entry's mode.
        constexpr uint16_t kRead = 0x0001, kWrite = 0x0002, kExecute = 0x0004, kFile = 0x0010, kDir = 0x0020,
                           k0400 = 0x0400, kPocketStation = 0x0800, kPlayStation = 0x1000, kExists = 0x8000;
        constexpr uint16_t kFileMode = kRead | kWrite | kExecute | kFile | k0400 | kExists;
        constexpr uint16_t kDirMode = kRead | kWrite | kExecute | kDir | k0400 | kExists;
        constexpr size_t kEntry = 512;         // a card entry: one in a .psu, two to a cluster
        constexpr size_t kPsuCluster = 1024;   // a .psu pads each file to this
        constexpr uintmax_t kMostRead = 1u << 30; // no file a save is kept in is larger (a 1 GB card)
        constexpr size_t kMostSave = 64u << 20;   // nor a save once unpacked

        uint16_t u16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
        uint32_t u32(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
                   static_cast<uint32_t>(p[3]) << 24;
        }
        void put16(uint8_t *p, uint16_t v)
        {
            p[0] = static_cast<uint8_t>(v);
            p[1] = static_cast<uint8_t>(v >> 8);
        }
        void put32(uint8_t *p, uint32_t v)
        {
            for (int i = 0; i < 4; ++i)
                p[i] = static_cast<uint8_t>(v >> (8 * i));
        }

        // A card's time: a byte unused, second, minute, hour, day, month, year (16 bits).
        CardTime timeAt(const uint8_t *p)
        {
            CardTime t;
            t.second = p[1];
            t.minute = p[2];
            t.hour = p[3];
            t.day = p[4];
            t.month = p[5];
            t.year = u16(p + 6);
            return t;
        }
        void putTime(uint8_t *p, const CardTime &t)
        {
            p[0] = 0;
            p[1] = t.second;
            p[2] = t.minute;
            p[3] = t.hour;
            p[4] = t.day;
            p[5] = t.month;
            put16(p + 6, t.year);
        }
        bool none(const CardTime &t) { return t.year == 0 && t.month == 0 && t.day == 0; }

        // Now, in Japan's time, as a console keeps it.
        CardTime now()
        {
            const std::time_t at = std::time(nullptr) + 9 * 3600;
            std::tm tm{};
#if defined(_WIN32)
            gmtime_s(&tm, &at);
#else
            gmtime_r(&at, &tm);
#endif
            CardTime t;
            t.second = static_cast<uint8_t>(tm.tm_sec);
            t.minute = static_cast<uint8_t>(tm.tm_min);
            t.hour = static_cast<uint8_t>(tm.tm_hour);
            t.day = static_cast<uint8_t>(tm.tm_mday);
            t.month = static_cast<uint8_t>(tm.tm_mon + 1);
            t.year = static_cast<uint16_t>(tm.tm_year + 1900);
            return t;
        }

        std::string nameAt(const uint8_t *p, size_t most)
        {
            size_t n = 0;
            while (n < most && p[n] != 0)
                ++n;
            return std::string(reinterpret_cast<const char *>(p), n);
        }

        // A card entry: its mode, its length (bytes of a file, entries of a
        // folder, "." and ".." counted), its times, its first cluster, its name.
        struct Entry
        {
            uint16_t mode = 0;
            uint32_t length = 0;
            CardTime created, modified;
            uint32_t cluster = 0;
            std::string name;
        };
        Entry entryAt(const uint8_t *p)
        {
            Entry e;
            e.mode = u16(p);
            e.length = u32(p + 0x04);
            e.created = timeAt(p + 0x08);
            e.cluster = u32(p + 0x10);
            e.modified = timeAt(p + 0x18);
            e.name = nameAt(p + 0x40, 32);
            return e;
        }
        void putEntry(uint8_t *p, uint16_t mode, uint32_t length, const CardTime &created, const CardTime &modified,
                      const std::string &name)
        {
            std::memset(p, 0, kEntry);
            put16(p, mode);
            put32(p + 0x04, length);
            putTime(p + 0x08, created);
            putTime(p + 0x18, modified);
            std::memcpy(p + 0x40, name.data(), std::min<size_t>(name.size(), 31));
        }
        bool isDir(uint16_t mode) { return (mode & (kDir | kExists)) == (kDir | kExists); }
        bool isFile(uint16_t mode) { return (mode & (kFile | kExists)) == (kFile | kExists); }

        bool readWhole(const fs::path &file, std::vector<uint8_t> *bytes, std::string *error)
        {
            std::error_code ec;
            const uintmax_t size = fs::file_size(file, ec);
            if (ec)
            {
                *error = "cannot read " + utf8(file) + ": " + errorText(ec);
                return false;
            }
            if (size > kMostRead)
            {
                *error = utf8(file) + " is too large to hold saves";
                return false;
            }
            std::ifstream in(file, std::ios::binary);
            bytes->resize(static_cast<size_t>(size));
            if (!in || (size != 0 && !in.read(reinterpret_cast<char *>(bytes->data()), static_cast<std::streamsize>(size))))
            {
                *error = "cannot read " + utf8(file);
                return false;
            }
            return true;
        }

        std::string lower(std::string text)
        {
            for (char &c : text)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return text;
        }

        // ---- a whole card ----------------------------------------------------

        const char kCardMagic[] = "Sony PS2 Memory Card Format ";

        class Card
        {
        public:
            bool open(const std::vector<uint8_t> &image, std::string *error)
            {
                m_image = &image;
                const uint8_t *sb = image.data();
                if (image.size() < 0x154 || std::memcmp(sb, kCardMagic, 28) != 0)
                {
                    *error = "not a PS2 memory card";
                    return false;
                }
                m_pageSize = u16(sb + 0x28);
                m_pagesPerCluster = u16(sb + 0x2A);
                m_clustersPerCard = u32(sb + 0x30);
                m_allocOffset = u32(sb + 0x34);
                m_allocEnd = u32(sb + 0x38);
                m_rootCluster = u32(sb + 0x3C);
                for (size_t i = 0; i < m_indirect.size(); ++i)
                    m_indirect[i] = u32(sb + 0x50 + 4 * i);
                m_clusterSize = static_cast<size_t>(m_pageSize) * m_pagesPerCluster;
                if (m_pageSize < kEntry || m_pageSize > 8192 || m_pagesPerCluster == 0 || m_pagesPerCluster > 16 ||
                    m_clusterSize % kEntry != 0 || m_clustersPerCard == 0 || m_allocEnd == 0 ||
                    m_allocOffset >= m_clustersPerCard)
                {
                    *error = "the memory card's first page is damaged";
                    return false;
                }
                // Each page with its spare bytes (ECC) after it, as PCSX2 and
                // most dumps keep them, or without.
                const uint64_t pages = static_cast<uint64_t>(m_clustersPerCard) * m_pagesPerCluster;
                const size_t spare = (m_pageSize + 127u) / 128u * 4u;
                if (image.size() >= pages * (m_pageSize + spare))
                    m_rawPage = m_pageSize + spare;
                else if (image.size() >= pages * m_pageSize)
                    m_rawPage = m_pageSize;
                else
                {
                    *error = "the memory card's file is cut short";
                    return false;
                }
                return true;
            }

            // An absolute cluster's bytes.
            bool cluster(uint32_t n, std::vector<uint8_t> *out) const
            {
                if (n >= m_clustersPerCard)
                    return false;
                out->resize(m_clusterSize);
                for (uint32_t p = 0; p < m_pagesPerCluster; ++p)
                {
                    const uint64_t at = (static_cast<uint64_t>(n) * m_pagesPerCluster + p) * m_rawPage;
                    std::memcpy(out->data() + static_cast<size_t>(p) * m_pageSize, m_image->data() + at, m_pageSize);
                }
                return true;
            }

            // The table's entry for an allocatable cluster: the next of its chain.
            bool next(uint32_t n, uint32_t *entry) const
            {
                const uint32_t perCluster = static_cast<uint32_t>(m_clusterSize / 4);
                if (n >= m_allocEnd)
                    return false;
                const uint32_t tableCluster = n / perCluster;
                const uint32_t indirect = tableCluster / perCluster;
                if (indirect >= m_indirect.size())
                    return false;
                std::vector<uint8_t> bytes;
                if (!cluster(m_indirect[indirect], &bytes))
                    return false;
                const uint32_t table = u32(bytes.data() + 4 * (tableCluster % perCluster));
                if (!cluster(table, &bytes))
                    return false;
                *entry = u32(bytes.data() + 4 * (n % perCluster));
                return true;
            }

            // `length` bytes from the chain that starts at allocatable cluster `first`.
            bool data(uint32_t first, size_t length, std::vector<uint8_t> *out) const
            {
                out->clear();
                out->reserve(length);
                uint32_t at = first;
                std::vector<uint8_t> bytes;
                for (uint32_t steps = 0; out->size() < length; ++steps)
                {
                    if (steps > m_allocEnd || !cluster(at + m_allocOffset, &bytes))
                        return false;
                    out->insert(out->end(), bytes.begin(),
                                bytes.begin() + static_cast<std::ptrdiff_t>(std::min(m_clusterSize, length - out->size())));
                    if (out->size() == length)
                        break;
                    uint32_t entry = 0;
                    if (!next(at, &entry) || entry == 0xFFFFFFFFu || (entry & 0x80000000u) == 0)
                        return false; // the chain ends (or was never in use) before the length
                    at = entry & 0x7FFFFFFFu;
                }
                return true;
            }

            // A folder's entries, "." and ".." included.
            bool folder(uint32_t first, uint32_t count, std::vector<Entry> *out) const
            {
                if (count > 0x10000)
                    return false;
                std::vector<uint8_t> bytes;
                if (!data(first, static_cast<size_t>(count) * kEntry, &bytes))
                    return false;
                out->clear();
                for (uint32_t i = 0; i < count; ++i)
                    out->push_back(entryAt(bytes.data() + static_cast<size_t>(i) * kEntry));
                return true;
            }

            bool saves(std::vector<Save> *out, std::string *error) const
            {
                // The root's own count is in its "." entry, the first.
                std::vector<Entry> root;
                if (!folder(m_rootCluster, 1, &root) || !isDir(root[0].mode) || root[0].name != "." ||
                    !folder(m_rootCluster, root[0].length, &root))
                {
                    *error = "the memory card's root folder is damaged";
                    return false;
                }
                for (const Entry &entry : root)
                {
                    if (!isDir(entry.mode) || entry.name == "." || entry.name == ".." ||
                        (entry.mode & (kPlayStation | kPocketStation)) != 0)
                        continue;
                    Save save;
                    save.name = entry.name;
                    save.mode = entry.mode;
                    save.created = entry.created;
                    save.modified = entry.modified;
                    std::vector<Entry> inside;
                    if (!folder(entry.cluster, entry.length, &inside))
                    {
                        *error = "the save " + entry.name + " on the memory card is damaged";
                        return false;
                    }
                    bool damaged = false;
                    for (const Entry &file : inside)
                    {
                        if (!isFile(file.mode))
                            continue; // ".", "..", what was deleted, and folders, which saves do not have
                        File f;
                        f.name = file.name;
                        f.mode = file.mode;
                        f.created = file.created;
                        f.modified = file.modified;
                        if (file.length > kMostSave || (file.length != 0 && !data(file.cluster, file.length, &f.data)))
                        {
                            damaged = true;
                            break;
                        }
                        save.files.push_back(std::move(f));
                    }
                    if (damaged)
                    {
                        *error = "the save " + entry.name + " on the memory card is damaged";
                        return false;
                    }
                    out->push_back(std::move(save));
                }
                return true;
            }

        private:
            const std::vector<uint8_t> *m_image = nullptr;
            uint16_t m_pageSize = 0, m_pagesPerCluster = 0;
            uint32_t m_clustersPerCard = 0, m_allocOffset = 0, m_allocEnd = 0, m_rootCluster = 0;
            std::array<uint32_t, 32> m_indirect{};
            size_t m_clusterSize = 0, m_rawPage = 0;
        };

        // ---- one save ----------------------------------------------------------

        // .psu: the folder's entry (its length counts "." and ".."), "." and
        // "..", then each file's entry and its bytes, padded to 1 KB.
        bool readPsu(const std::vector<uint8_t> &bytes, Save *save, std::string *error)
        {
            *error = "not a .psu save, or a damaged one";
            if (bytes.size() < 3 * kEntry)
                return false;
            const Entry dir = entryAt(bytes.data()), dot = entryAt(bytes.data() + kEntry),
                        dotdot = entryAt(bytes.data() + 2 * kEntry);
            if (!isDir(dir.mode) || dir.length < 2 || !isDir(dot.mode) || !isDir(dotdot.mode) || dot.name != "." ||
                dotdot.name != "..")
                return false;
            save->name = dir.name;
            save->mode = dir.mode;
            save->created = dir.created;
            save->modified = dir.modified;
            size_t at = 3 * kEntry;
            for (uint32_t i = 2; i < dir.length; ++i)
            {
                if (bytes.size() - at < kEntry)
                    return false;
                const Entry entry = entryAt(bytes.data() + at);
                at += kEntry;
                if (!isFile(entry.mode))
                {
                    *error = "the .psu save has a folder inside, which a save cannot have";
                    return false;
                }
                if (bytes.size() - at < entry.length)
                    return false;
                File f;
                f.name = entry.name;
                f.mode = entry.mode;
                f.created = entry.created;
                f.modified = entry.modified;
                f.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                              bytes.begin() + static_cast<std::ptrdiff_t>(at + entry.length));
                save->files.push_back(std::move(f));
                // The last file's padding is left out by some tools.
                at = std::min(bytes.size(), at + (entry.length + kPsuCluster - 1) / kPsuCluster * kPsuCluster);
            }
            error->clear();
            return true;
        }

        // Action Replay MAX: a header of 0x5C bytes (the magic, a CRC, the
        // folder's name, its icon file's name, the compressed size counting
        // the 4 bytes after it, the count of files, the unpacked size), then
        // LZARI. Unpacked, each file is its size (32 bits), its name (32
        // bytes) and its bytes, the next starting 8 bytes short of a
        // multiple of 16.
        const char kMaxMagic[] = "Ps2PowerSave";
        bool readMax(const std::vector<uint8_t> &bytes, Save *save, std::string *error)
        {
            *error = "the Action Replay MAX save is damaged";
            if (bytes.size() < 0x5C || std::memcmp(bytes.data(), kMaxMagic, 12) != 0)
                return false;
            const uint32_t packed = u32(bytes.data() + 0x50), count = u32(bytes.data() + 0x54),
                           unpacked = u32(bytes.data() + 0x58);
            if (unpacked > kMostSave || count > 1024)
                return false;
            // Some writers put the unpacked size where the packed one goes.
            const size_t available = bytes.size() - 0x5C;
            const size_t inSize = packed == unpacked || packed < 4 ? available : std::min<size_t>(available, packed - 4u);
            std::vector<uint8_t> out;
            if (!lzariDecode(bytes.data() + 0x5C, inSize, unpacked, &out))
                return false;
            save->name = nameAt(bytes.data() + 0x10, 32);
            save->mode = kDirMode;
            size_t at = 0;
            for (uint32_t i = 0; i < count; ++i)
            {
                if (out.size() - at < 36)
                    return false;
                const uint32_t length = u32(out.data() + at);
                File f;
                f.name = nameAt(out.data() + at + 4, 32);
                f.mode = kFileMode;
                at += 36;
                if (out.size() - at < length)
                    return false;
                f.data.assign(out.begin() + static_cast<std::ptrdiff_t>(at),
                              out.begin() + static_cast<std::ptrdiff_t>(at + length));
                save->files.push_back(std::move(f));
                at = std::min(out.size(), (at + length + 8 + 15) / 16 * 16 - 8);
            }
            error->clear();
            return true;
        }

        // SharkPort and X-Port: the magic, the save's kind (32 bits), three
        // strings each after its length (the folder's name, a date, a
        // comment), the size of what follows, then the folder's header and
        // each file's (its length first; the name in 64 bytes; the size;
        // 8 bytes; the mode, its bytes swapped; 2 bytes; created; modified),
        // each file's bytes after its header, and a checksum.
        const char kSharkMagic[] = "\x0D\0\0\0SharkPortSave";
        constexpr size_t kSharkMagicSize = 17;
        bool readShark(const std::vector<uint8_t> &bytes, Save *save, std::string *error)
        {
            *error = "the SharkPort / X-Port save is damaged";
            if (bytes.size() < kSharkMagicSize + 4 || std::memcmp(bytes.data(), kSharkMagic, kSharkMagicSize) != 0)
                return false;
            size_t at = kSharkMagicSize + 4;
            for (int s = 0; s < 3; ++s)
            {
                if (bytes.size() - at < 4)
                    return false;
                const uint32_t length = u32(bytes.data() + at);
                at += 4;
                if (bytes.size() - at < length)
                    return false;
                at += length;
            }
            if (bytes.size() - at < 4)
                return false;
            at += 4;
            struct Header
            {
                std::string name;
                uint32_t size = 0;
                uint16_t mode = 0;
                CardTime created, modified;
            };
            auto header = [&](Header *h) {
                if (bytes.size() - at < 98)
                    return false;
                const uint8_t *p = bytes.data() + at;
                const uint16_t length = u16(p);
                if (length < 98 || bytes.size() - at < length)
                    return false;
                h->name = nameAt(p + 2, 64);
                h->size = u32(p + 66);
                const uint16_t swapped = u16(p + 78);
                h->mode = static_cast<uint16_t>(swapped >> 8 | swapped << 8);
                h->created = timeAt(p + 82);
                h->modified = timeAt(p + 90);
                at += length;
                return true;
            };
            Header dir;
            if (!header(&dir) || !isDir(dir.mode) || dir.size < 2)
                return false;
            save->name = dir.name;
            save->mode = dir.mode;
            save->created = dir.created;
            save->modified = dir.modified;
            for (uint32_t i = 2; i < dir.size; ++i)
            {
                Header h;
                if (!header(&h))
                    return false;
                if (!isFile(h.mode))
                {
                    *error = "the SharkPort / X-Port save has a folder inside, which a save cannot have";
                    return false;
                }
                if (bytes.size() - at < h.size)
                    return false;
                File f;
                f.name = h.name;
                f.mode = h.mode;
                f.created = h.created;
                f.modified = h.modified;
                f.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                              bytes.begin() + static_cast<std::ptrdiff_t>(at + h.size));
                at += h.size;
                save->files.push_back(std::move(f));
            }
            error->clear();
            return true;
        }

        bool pcsx2Own(const std::string &name) { return name.rfind("_pcsx2_", 0) == 0; }

        bool checkSave(const Save &save, std::string *error)
        {
            if (!validName(save.name))
            {
                *error = "the save \"" + save.name + "\" has a name a card cannot have";
                return false;
            }
            for (const File &file : save.files)
                if (!validName(file.name))
                {
                    *error = "the save " + save.name + " has a file named \"" + file.name + "\", which a card cannot have";
                    return false;
                }
            return true;
        }
    }

    bool validName(const std::string &name)
    {
        if (name.empty() || name.size() > 31 || name == "." || name == "..")
            return false;
        for (const char c : name)
            if (static_cast<unsigned char>(c) < 0x20 || std::strchr("/\\:*?\"<>|", c) != nullptr)
                return false;
        return true;
    }

    bool matches(const std::string &name, const std::vector<std::string> &prefixes)
    {
        if (prefixes.empty())
            return true;
        const std::string lowered = lower(name);
        return std::any_of(prefixes.begin(), prefixes.end(),
                           [&](const std::string &prefix) { return lowered.rfind(lower(prefix), 0) == 0; });
    }

    bool readFolder(const fs::path &folder, Save *save, std::string *error)
    {
        std::error_code ec;
        save->name = utf8(folder.filename());
        save->mode = kDirMode;
        save->files.clear();
        std::vector<fs::path> files;
        for (const fs::directory_entry &entry : fs::directory_iterator(folder, ec))
        {
            const std::string name = utf8(entry.path().filename());
            if (entry.is_regular_file(ec) && !pcsx2Own(name))
                files.push_back(entry.path());
        }
        if (ec)
        {
            *error = "cannot read " + utf8(folder) + ": " + errorText(ec);
            return false;
        }
        std::sort(files.begin(), files.end());
        for (const fs::path &path : files)
        {
            File f;
            f.name = utf8(path.filename());
            f.mode = kFileMode;
            if (!readWhole(path, &f.data, error))
                return false;
            save->files.push_back(std::move(f));
        }
        return true;
    }

    Found read(const fs::path &from)
    {
        Found found;
        std::error_code ec;
        if (fs::is_directory(from, ec))
        {
            // PCSX2's folder card, or a card such as ours: a save in each
            // folder. A folder with files of its own is one save.
            bool files = false;
            std::vector<fs::path> folders;
            for (const fs::directory_entry &entry : fs::directory_iterator(from, ec))
            {
                const std::string name = utf8(entry.path().filename());
                if (entry.is_directory(ec))
                    folders.push_back(entry.path());
                else if (entry.is_regular_file(ec) && !pcsx2Own(name))
                    files = true;
            }
            if (ec)
            {
                found.error = "cannot read " + utf8(from) + ": " + errorText(ec);
                return found;
            }
            const bool pcsx2 = fs::exists(from / "_pcsx2_superblock", ec);
            if (files && !pcsx2)
            {
                found.kind = "a save's folder";
                Save save;
                if (!readFolder(from, &save, &found.error))
                    return found;
                found.saves.push_back(std::move(save));
            }
            else
            {
                found.kind = pcsx2 ? "a PS2 memory card (PCSX2's folder card)" : "a memory card's folder";
                std::sort(folders.begin(), folders.end());
                for (const fs::path &folder : folders)
                {
                    Save save;
                    if (!readFolder(folder, &save, &found.error))
                    {
                        found.saves.clear();
                        return found;
                    }
                    found.saves.push_back(std::move(save));
                }
            }
        }
        else
        {
            std::vector<uint8_t> bytes;
            if (!readWhole(from, &bytes, &found.error))
                return found;
            Save save;
            if (bytes.size() >= 28 && std::memcmp(bytes.data(), kCardMagic, 28) == 0)
            {
                found.kind = "a PS2 memory card";
                Card card;
                if (!card.open(bytes, &found.error) || !card.saves(&found.saves, &found.error))
                    found.saves.clear();
            }
            else if (bytes.size() >= 12 && std::memcmp(bytes.data(), kMaxMagic, 12) == 0)
            {
                found.kind = "an Action Replay MAX save (.max)";
                if (readMax(bytes, &save, &found.error))
                    found.saves.push_back(std::move(save));
            }
            else if (bytes.size() >= kSharkMagicSize && std::memcmp(bytes.data(), kSharkMagic, kSharkMagicSize) == 0)
            {
                found.kind = "a SharkPort / X-Port save (.sps, .xps)";
                if (readShark(bytes, &save, &found.error))
                    found.saves.push_back(std::move(save));
            }
            else if (readPsu(bytes, &save, &found.error))
            {
                found.kind = "a .psu save";
                found.saves.push_back(std::move(save));
            }
            else
                found.error = "not a memory card or a save this can read (.ps2, .psu, .max, .sps, .xps)";
        }
        for (const Save &save : found.saves)
            if (!checkSave(save, &found.error))
            {
                found.saves.clear();
                break;
            }
        return found;
    }

    Put put(const Save &save, const fs::path &card, bool replace, std::string *error)
    {
        if (!checkSave(save, error))
            return Put::Failed;
        std::error_code ec;
        const fs::path target = card / pathFromUtf8(save.name);
        const bool there = fs::exists(target, ec);
        if (there && !replace)
            return Put::Kept;
        fs::create_directories(card, ec);
        // Written beside it first ("<name>.new"), so that a failure leaves the card as it was.
        const fs::path fresh = card / pathFromUtf8(save.name + ".new"), old = card / pathFromUtf8(save.name + ".old");
        fs::remove_all(fresh, ec);
        fs::remove_all(old, ec);
        ec.clear();
        if (!fs::create_directory(fresh, ec) || ec)
        {
            *error = "cannot write in " + utf8(card) + ": " + (ec ? errorText(ec) : std::string("it is there already"));
            return Put::Failed;
        }
        for (const File &file : save.files)
        {
            std::ofstream out(fresh / pathFromUtf8(file.name), std::ios::binary | std::ios::trunc);
            if (!out || (!file.data.empty() &&
                         !out.write(reinterpret_cast<const char *>(file.data.data()), static_cast<std::streamsize>(file.data.size()))))
            {
                *error = "cannot write " + utf8(fresh / pathFromUtf8(file.name));
                out.close();
                fs::remove_all(fresh, ec);
                return Put::Failed;
            }
        }
        if (there)
        {
            fs::rename(target, old, ec);
            if (ec)
            {
                *error = "cannot replace " + utf8(target) + ": " + errorText(ec);
                fs::remove_all(fresh, ec);
                return Put::Failed;
            }
        }
        fs::rename(fresh, target, ec);
        if (ec)
        {
            *error = "cannot write " + utf8(target) + ": " + errorText(ec);
            std::error_code ignored;
            if (there)
                fs::rename(old, target, ignored);
            fs::remove_all(fresh, ignored);
            return Put::Failed;
        }
        if (there)
            fs::remove_all(old, ec);
        return there ? Put::Replaced : Put::Added;
    }

    bool writePsu(const Save &save, const fs::path &file, std::string *error)
    {
        if (!checkSave(save, error))
            return false;
        const CardTime at = now();
        const CardTime created = none(save.created) ? at : save.created;
        const CardTime modified = none(save.modified) ? at : save.modified;
        std::vector<uint8_t> bytes(3 * kEntry);
        putEntry(bytes.data(), kDirMode, static_cast<uint32_t>(save.files.size() + 2), created, modified, save.name);
        putEntry(bytes.data() + kEntry, kDirMode, 0, created, modified, ".");
        putEntry(bytes.data() + 2 * kEntry, kDirMode, 0, created, modified, "..");
        for (const File &f : save.files)
        {
            const size_t at0 = bytes.size();
            bytes.resize(at0 + kEntry);
            putEntry(bytes.data() + at0, f.mode != 0 ? f.mode : kFileMode, static_cast<uint32_t>(f.data.size()),
                     none(f.created) ? created : f.created, none(f.modified) ? modified : f.modified, f.name);
            bytes.insert(bytes.end(), f.data.begin(), f.data.end());
            bytes.resize(bytes.size() + (kPsuCluster - f.data.size() % kPsuCluster) % kPsuCluster, 0);
        }
        std::error_code ec;
        const fs::path part = fs::path(file).concat(".part");
        {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            if (!out || !out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            {
                *error = "cannot write " + utf8(file);
                out.close();
                fs::remove(part, ec);
                return false;
            }
        }
        fs::rename(part, file, ec);
        if (ec)
        {
            *error = "cannot write " + utf8(file) + ": " + errorText(ec);
            fs::remove(part, ec);
            return false;
        }
        return true;
    }
}
