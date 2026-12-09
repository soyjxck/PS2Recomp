#include "MiniTest.h"
#include "saves/saves.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The launcher's saves (ps2xLauncher/src/saves): cards, .psu, .max and
// SharkPort files made here by the layouts those files have, read back; a
// save put on a card folder, kept, replaced; LZARI through an encoder made
// after LZARI.C.

namespace
{
    namespace fs = std::filesystem;
    using namespace ps2x::launcher::saves;
    using Bytes = std::vector<uint8_t>;

    struct Scratch
    {
        fs::path dir;
        Scratch()
        {
            std::error_code ec;
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            dir = fs::temp_directory_path(ec) /
                  ("ps2x_saves_tests_" + std::to_string(now) + "_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
        }
        ~Scratch()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    };

    void writeFile(const fs::path &path, const Bytes &bytes)
    {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    Bytes readFile(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    Bytes pattern(size_t n, uint32_t seed)
    {
        Bytes b(n);
        for (size_t i = 0; i < n; ++i)
        {
            seed = seed * 1103515245u + 12345u;
            b[i] = i % 3 ? static_cast<uint8_t>(seed >> 16) : static_cast<uint8_t>('A' + i % 26);
        }
        return b;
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

    constexpr uint16_t kFileMode = 0x8417, kDirMode = 0x8427;

    // A card entry as a card has it.
    void entry(uint8_t *p, uint16_t mode, uint32_t length, uint32_t cluster, const std::string &name)
    {
        std::memset(p, 0, 512);
        put16(p, mode);
        put32(p + 4, length);
        p[8 + 6] = 0xEA; // created: year 2026
        p[8 + 7] = 0x07;
        put32(p + 0x10, cluster);
        std::memcpy(p + 0x40, name.data(), name.size());
    }

    // A small card: 128 clusters of two 512-byte pages, the indirect table
    // in cluster 8, the table in 9, what is allocated from cluster 16 on.
    struct CardMaker
    {
        static constexpr uint32_t kClusters = 128, kAllocOffset = 16, kAllocEnd = 100;
        Bytes image = Bytes(kClusters * 1024, 0xFF);
        CardMaker()
        {
            std::memset(image.data(), 0, 1024);
            std::memcpy(image.data(), "Sony PS2 Memory Card Format 1.2.0.0", 35);
            put16(&image[0x28], 512);
            put16(&image[0x2A], 2);
            put16(&image[0x2C], 16);
            put16(&image[0x2E], 0xFF00);
            put32(&image[0x30], kClusters);
            put32(&image[0x34], kAllocOffset);
            put32(&image[0x38], kAllocEnd);
            put32(&image[0x3C], 0);
            put32(&image[0x50], 8); // the indirect table
            image[0x150] = 2;
            std::memset(&image[8 * 1024], 0, 1024);
            put32(&image[8 * 1024], 9); // the table
            for (uint32_t i = 0; i < 256; ++i)
                put32(&image[9 * 1024 + 4 * i], 0x7FFFFFFFu); // free
        }
        uint8_t *cluster(uint32_t relative) { return &image[(kAllocOffset + relative) * 1024]; }
        void link(uint32_t from, uint32_t to) { put32(&image[9 * 1024 + 4 * from], 0x80000000u | to); }
        void end(uint32_t at) { put32(&image[9 * 1024 + 4 * at], 0xFFFFFFFFu); }
        // `data` in the clusters given, in order, chained.
        void place(const Bytes &data, const std::vector<uint32_t> &clusters)
        {
            for (size_t i = 0; i < clusters.size(); ++i)
            {
                uint8_t *at = cluster(clusters[i]);
                std::memset(at, 0, 1024);
                const size_t from = i * 1024;
                if (from < data.size())
                    std::memcpy(at, data.data() + from, std::min<size_t>(1024, data.size() - from));
                if (i + 1 < clusters.size())
                    link(clusters[i], clusters[i + 1]);
                else
                    end(clusters[i]);
            }
        }
        // The image with 16 bytes of spare after each page, as PCSX2 keeps it.
        Bytes withEcc() const
        {
            Bytes out;
            for (size_t page = 0; page < image.size() / 512; ++page)
            {
                out.insert(out.end(), image.begin() + static_cast<std::ptrdiff_t>(page * 512),
                           image.begin() + static_cast<std::ptrdiff_t>(page * 512 + 512));
                out.insert(out.end(), 16, 0);
            }
            return out;
        }
    };

    struct Made
    {
        Bytes icon = pattern(964, 1), game = pattern(3000, 2), other = pattern(700, 3);
        CardMaker card;
    };

    // Two saves, a deleted one and a PlayStation save on a card. The game's
    // save has a file over three clusters out of order, and an empty file.
    Made makeCard()
    {
        Made m;
        CardMaker &c = m.card;
        Bytes root(5 * 512, 0);
        entry(&root[0], kDirMode, 5, 0, ".");
        entry(&root[512], kDirMode, 0, 0, "..");
        entry(&root[1024], kDirMode, 5, 3, "BISLPM-66360YS5"); // its 5 entries, "." and ".." counted
        entry(&root[1536], kDirMode & 0x7FFF, 3, 20, "DELETED"); // not in use any more
        entry(&root[2048], kDirMode | 0x1000, 3, 21, "BESCES-00000PS1");
        c.place(root, {0, 1, 2});
        Bytes save(5 * 512, 0);
        entry(&save[0], kDirMode, 0, 0, ".");
        entry(&save[512], kDirMode, 0, 0, "..");
        entry(&save[1024], kFileMode, 964, 5, "icon.sys");
        entry(&save[1536], kFileMode, 3000, 6, "GAMEFILE0");
        entry(&save[2048], kFileMode, 0, 0xFFFFFFFFu, "EMPTY");
        c.place(save, {3, 4, 10});
        c.place(m.icon, {5});
        c.place(m.game, {6, 9, 7});
        return m;
    }

    void addOther(Made &m)
    {
        CardMaker &c = m.card;
        // A second save in the root: the root grows to 6 entries.
        Bytes root(6 * 512, 0);
        std::memcpy(root.data(), c.cluster(0), 1024);
        std::memcpy(root.data() + 1024, c.cluster(1), 1024);
        std::memcpy(root.data() + 2048, c.cluster(2), 512);
        put32(&root[4], 6);
        entry(&root[2560], kDirMode, 3, 30, "BASLUS-21373DOD2");
        c.place(root, {0, 1, 2});
        Bytes save(3 * 512, 0);
        entry(&save[0], kDirMode, 0, 0, ".");
        entry(&save[512], kDirMode, 0, 0, "..");
        entry(&save[1024], kFileMode, 700, 32, "DATA");
        c.place(save, {30, 31});
        c.place(m.other, {32});
    }

    const File *fileNamed(const Save &save, const std::string &name)
    {
        for (const File &f : save.files)
            if (f.name == name)
                return &f;
        return nullptr;
    }

    // ---- LZARI, encoded as LZARI.C does ---------------------------------------
    class LzariEncoder
    {
    public:
        LzariEncoder()
        {
            m_cum[kSymbols] = 0;
            for (int sym = kSymbols; sym >= 1; --sym)
            {
                m_toSym[sym - 1] = sym;
                m_toChar[sym] = sym - 1;
                m_freq[sym] = 1;
                m_cum[sym - 1] = m_cum[sym] + 1;
            }
            m_freq[0] = 0;
            m_pos[kN] = 0;
            for (int i = kN; i >= 1; --i)
                m_pos[i - 1] = m_pos[i] + 10000u / static_cast<uint32_t>(i + 200);
        }

        Bytes encode(const Bytes &in)
        {
            std::array<uint8_t, kN> window{};
            std::fill(window.begin(), window.begin() + (kN - kF), static_cast<uint8_t>(' '));
            int r = kN - kF;
            size_t i = 0;
            while (i < in.size())
            {
                // The longest match at a distance the decoder can reach.
                int bestLength = 0, bestDistance = 0;
                const int most = static_cast<int>(std::min<size_t>(kF, in.size() - i));
                for (int d = 1; d <= kN - kF && most >= 3; ++d)
                {
                    int length = 0;
                    while (length < most)
                    {
                        const uint8_t b = length < d ? window[static_cast<size_t>((r - d + length) & (kN - 1))]
                                                     : in[i + static_cast<size_t>(length - d)];
                        if (b != in[i + static_cast<size_t>(length)])
                            break;
                        ++length;
                    }
                    if (length > bestLength)
                    {
                        bestLength = length;
                        bestDistance = d;
                    }
                }
                int count = 1;
                if (bestLength >= 3)
                {
                    character(256 - 3 + bestLength);
                    position(bestDistance - 1);
                    count = bestLength;
                }
                else
                    character(in[i]);
                for (int k = 0; k < count; ++k)
                {
                    window[static_cast<size_t>(r)] = in[i++];
                    r = (r + 1) & (kN - 1);
                }
            }
            ++m_shifts;
            output(m_low < kQ1 ? 0 : 1);
            if (m_mask != 0x80)
                m_out.push_back(m_buffer);
            return m_out;
        }

    private:
        static constexpr int kN = 4096, kF = 60, kSymbols = 256 - 3 + 1 + kF;
        static constexpr uint32_t kQ1 = 1u << 15, kQ2 = 2 * kQ1, kQ3 = 3 * kQ1, kQ4 = 4 * kQ1;

        void bit(int b)
        {
            if (b)
                m_buffer |= m_mask;
            if ((m_mask >>= 1) == 0)
            {
                m_out.push_back(m_buffer);
                m_buffer = 0;
                m_mask = 0x80;
            }
        }
        void output(int b)
        {
            bit(b);
            for (; m_shifts > 0; --m_shifts)
                bit(!b);
        }
        void narrow(uint32_t upper, uint32_t lower, uint32_t total)
        {
            const uint32_t range = m_high - m_low;
            m_high = m_low + static_cast<uint32_t>(static_cast<uint64_t>(range) * upper / total);
            m_low += static_cast<uint32_t>(static_cast<uint64_t>(range) * lower / total);
            for (;;)
            {
                if (m_high <= kQ2)
                    output(0);
                else if (m_low >= kQ2)
                {
                    output(1);
                    m_low -= kQ2;
                    m_high -= kQ2;
                }
                else if (m_low >= kQ1 && m_high <= kQ3)
                {
                    ++m_shifts;
                    m_low -= kQ1;
                    m_high -= kQ1;
                }
                else
                    break;
                m_low += m_low;
                m_high += m_high;
            }
        }
        void character(int ch)
        {
            const int sym = m_toSym[ch];
            narrow(m_cum[sym - 1], m_cum[sym], m_cum[0]);
            update(sym);
        }
        void position(int p) { narrow(m_pos[p], m_pos[p + 1], m_pos[0]); }
        void update(int sym)
        {
            if (m_cum[0] >= kQ1 - 1)
            {
                uint32_t c = 0;
                for (int i = kSymbols; i > 0; --i)
                {
                    m_cum[i] = c;
                    m_freq[i] = (m_freq[i] + 1) >> 1;
                    c += m_freq[i];
                }
                m_cum[0] = c;
            }
            int i = sym;
            while (m_freq[i] == m_freq[i - 1])
                --i;
            if (i < sym)
            {
                const int chI = m_toChar[i], chSym = m_toChar[sym];
                m_toChar[i] = chSym;
                m_toChar[sym] = chI;
                m_toSym[chI] = sym;
                m_toSym[chSym] = i;
            }
            ++m_freq[i];
            while (--i >= 0)
                ++m_cum[i];
        }

        Bytes m_out;
        uint8_t m_buffer = 0, m_mask = 0x80;
        uint32_t m_low = 0, m_high = kQ4;
        int m_shifts = 0;
        std::array<int, kSymbols> m_toSym{};
        std::array<int, kSymbols + 1> m_toChar{};
        std::array<uint32_t, kSymbols + 1> m_freq{}, m_cum{};
        std::array<uint32_t, kN + 1> m_pos{};
    };

    // A .max of these files, laid out as Action Replay MAX does.
    Bytes makeMax(const std::string &folder, const std::vector<std::pair<std::string, Bytes>> &files)
    {
        Bytes raw;
        for (const auto &[name, data] : files)
        {
            const size_t at = raw.size();
            raw.resize(at + 36, 0);
            put32(&raw[at], static_cast<uint32_t>(data.size()));
            std::memcpy(&raw[at + 4], name.data(), name.size());
            raw.insert(raw.end(), data.begin(), data.end());
            raw.resize((raw.size() + 8 + 15) / 16 * 16 - 8, 0);
        }
        const Bytes packed = LzariEncoder().encode(raw);
        Bytes out(0x5C, 0);
        std::memcpy(out.data(), "Ps2PowerSave", 12);
        std::memcpy(&out[0x10], folder.data(), folder.size());
        put32(&out[0x50], static_cast<uint32_t>(packed.size() + 4));
        put32(&out[0x54], static_cast<uint32_t>(files.size()));
        put32(&out[0x58], static_cast<uint32_t>(raw.size()));
        out.insert(out.end(), packed.begin(), packed.end());
        return out;
    }

    // A SharkPort save of these files.
    Bytes makeShark(const std::string &folder, const std::vector<std::pair<std::string, Bytes>> &files)
    {
        Bytes out;
        const char magic[] = "\x0D\0\0\0SharkPortSave";
        out.insert(out.end(), magic, magic + 17);
        out.resize(out.size() + 4, 0); // the kind
        for (const std::string &text : {folder, std::string("2026-12-09"), std::string("a comment")})
        {
            const size_t at = out.size();
            out.resize(at + 4);
            put32(&out[at], static_cast<uint32_t>(text.size()));
            out.insert(out.end(), text.begin(), text.end());
        }
        out.resize(out.size() + 4, 0); // the size of what follows
        auto header = [&](const std::string &name, uint32_t size, uint16_t mode) {
            const size_t at = out.size();
            out.resize(at + 98, 0);
            put16(&out[at], 98);
            std::memcpy(&out[at + 2], name.data(), name.size());
            put32(&out[at + 66], size);
            put16(&out[at + 78], static_cast<uint16_t>(mode >> 8 | mode << 8));
        };
        header(folder, static_cast<uint32_t>(files.size() + 2), kDirMode);
        for (const auto &[name, data] : files)
        {
            header(name, static_cast<uint32_t>(data.size()), kFileMode);
            out.insert(out.end(), data.begin(), data.end());
        }
        out.resize(out.size() + 4, 0); // the checksum
        return out;
    }
}

void register_ps2_launcher_saves_tests()
{
    MiniTest::Case("LauncherSaves", [](TestCase &tc)
                   {
        tc.Run("a card's saves are read with its ECC and without, its deleted and PlayStation saves left out", [](TestCase &t)
               {
            Scratch scratch;
            Made m = makeCard();
            addOther(m);
            for (const bool ecc : {false, true})
            {
                const fs::path file = scratch.dir / (ecc ? "ecc.ps2" : "plain.ps2");
                writeFile(file, ecc ? m.card.withEcc() : m.card.image);
                const Found found = read(file);
                const std::string how = ecc ? " (with ECC)" : " (without ECC)";
                t.Equals(found.error, std::string(), "no error" + how);
                t.Equals(found.saves.size(), size_t(2), "two saves" + how);
                if (found.saves.size() != 2)
                    continue;
                const Save &ys = found.saves[0];
                t.Equals(ys.name, std::string("BISLPM-66360YS5"), "the game's save first" + how);
                t.Equals(ys.files.size(), size_t(3), "its three files" + how);
                const File *icon = fileNamed(ys, "icon.sys"), *game = fileNamed(ys, "GAMEFILE0"), *empty = fileNamed(ys, "EMPTY");
                t.IsTrue(icon && icon->data == m.icon, "icon.sys whole" + how);
                t.IsTrue(game && game->data == m.game, "GAMEFILE0 whole, from its clusters out of order" + how);
                t.IsTrue(empty && empty->data.empty(), "the empty file" + how);
                t.Equals(found.saves[1].name, std::string("BASLUS-21373DOD2"), "the other game's save" + how);
                t.IsTrue(found.saves[1].files.size() == 1 && found.saves[1].files[0].data == m.other, "its file" + how);
                t.Equals(ys.created.year, uint16_t(2026), "the time read" + how);
            } });

        tc.Run("a card whose chain ends early, or that is cut short, reads as damaged", [](TestCase &t)
               {
            Scratch scratch;
            Made m = makeCard();
            m.card.end(9); // GAMEFILE0's chain stops at its second cluster
            writeFile(scratch.dir / "cut.ps2", m.card.image);
            Found found = read(scratch.dir / "cut.ps2");
            t.IsTrue(found.saves.empty() && !found.error.empty(), "a damaged save is not taken");

            Made whole = makeCard();
            Bytes shorter(whole.card.image.begin(), whole.card.image.begin() + 4096);
            writeFile(scratch.dir / "short.ps2", shorter);
            found = read(scratch.dir / "short.ps2");
            t.IsTrue(found.saves.empty() && !found.error.empty(), "a card cut short is refused");
        });

        tc.Run("a save goes out as a .psu and comes back the same", [](TestCase &t)
               {
            Scratch scratch;
            Save save;
            save.name = "BISLPM-66360YS5";
            save.files = {{"icon.sys", pattern(964, 5)}, {"GAMEFILE0", pattern(2049, 6)}, {"EMPTY", {}}};
            std::string error;
            t.IsTrue(writePsu(save, scratch.dir / "out.psu", &error), "written: " + error);
            const Bytes bytes = readFile(scratch.dir / "out.psu");
            t.Equals(bytes.size(), size_t(3 * 512 + (512 + 1024) + (512 + 3072) + 512), "entries and files padded to 1 KB");
            const Found found = read(scratch.dir / "out.psu");
            t.Equals(found.error, std::string(), "read back");
            t.IsTrue(found.saves.size() == 1 && found.saves[0].name == save.name, "the save's name");
            if (found.saves.size() == 1)
            {
                t.Equals(found.saves[0].files.size(), size_t(3), "three files");
                for (size_t i = 0; i < 3 && i < found.saves[0].files.size(); ++i)
                {
                    t.Equals(found.saves[0].files[i].name, save.files[i].name, "file name " + std::to_string(i));
                    t.IsTrue(found.saves[0].files[i].data == save.files[i].data, "file bytes " + std::to_string(i));
                }
                t.IsTrue(found.saves[0].modified.year >= 2026, "a time given where the save had none");
            }
            t.IsFalse(fs::exists(scratch.dir / "out.psu.part"), "nothing left beside it");
        });

        tc.Run("a save is put on a card folder, kept there, and replaced whole", [](TestCase &t)
               {
            Scratch scratch;
            const fs::path card = scratch.dir / "mc0";
            Save first;
            first.name = "BISLPM-66360YS5";
            first.files = {{"icon.sys", pattern(964, 7)}, {"GAMEFILE0", pattern(100, 8)}, {"GAMEFILE1", pattern(50, 9)}};
            std::string error;
            t.IsTrue(put(first, card, false, &error) == Put::Added, "added: " + error);
            t.IsTrue(readFile(card / "BISLPM-66360YS5" / "GAMEFILE1") == first.files[2].data, "its file on the card");

            Save second = first;
            second.files = {{"icon.sys", pattern(964, 10)}, {"GAMEFILE0", pattern(200, 11)}};
            t.IsTrue(put(second, card, false, &error) == Put::Kept, "kept without --replace");
            t.IsTrue(readFile(card / "BISLPM-66360YS5" / "GAMEFILE0") == first.files[1].data, "the first save still");

            t.IsTrue(put(second, card, true, &error) == Put::Replaced, "replaced: " + error);
            t.IsTrue(readFile(card / "BISLPM-66360YS5" / "GAMEFILE0") == second.files[1].data, "the second save's file");
            t.IsFalse(fs::exists(card / "BISLPM-66360YS5" / "GAMEFILE1"), "the first save's other file gone");
            t.IsFalse(fs::exists(card / "BISLPM-66360YS5.new") || fs::exists(card / "BISLPM-66360YS5.old"),
                      "nothing left beside it");

            Save bad = first;
            bad.name = "a/b";
            t.IsTrue(put(bad, card, false, &error) == Put::Failed, "a name a card cannot have is refused");
        });

        tc.Run("folders: PCSX2's folder card, a card such as ours, one save", [](TestCase &t)
               {
            Scratch scratch;
            const fs::path pcsx2 = scratch.dir / "Mcd001.ps2";
            writeFile(pcsx2 / "_pcsx2_superblock", pattern(64, 12));
            writeFile(pcsx2 / "_pcsx2_index", pattern(10, 13));
            writeFile(pcsx2 / "BISLPM-66360YS5" / "icon.sys", pattern(964, 14));
            writeFile(pcsx2 / "BISLPM-66360YS5" / "_pcsx2_meta_directory", pattern(512, 15));
            writeFile(pcsx2 / "BASLUS-21373DOD2" / "DATA", pattern(30, 16));
            Found found = read(pcsx2);
            t.Equals(found.error, std::string(), "read");
            t.Equals(found.saves.size(), size_t(2), "its two saves");
            if (found.saves.size() == 2)
            {
                t.Equals(found.saves[1].name, std::string("BISLPM-66360YS5"), "by name");
                t.Equals(found.saves[1].files.size(), size_t(1), "PCSX2's own files left out");
            }

            found = read(pcsx2 / "BISLPM-66360YS5");
            t.IsTrue(found.saves.size() == 1 && found.saves[0].name == "BISLPM-66360YS5", "a save's folder is that save");

            t.IsTrue(matches("bislpm-66360YS5", {"BISLPM-66360"}), "names match without case");
            t.IsFalse(matches("BASLUS-21373DOD2", {"BISLPM-66360", "BISLPM-65926"}), "another game's does not");
            t.IsTrue(matches("ANYTHING", {}), "no prefixes: any");
        });

        tc.Run("LZARI: what LZARI.C's encoding makes decodes to what went in", [](TestCase &t)
               {
            Bytes text;
            for (int i = 0; i < 400; ++i)
            {
                const std::string line = "Adol " + std::to_string(i % 37) + " reached the harbour of North Afroca. ";
                text.insert(text.end(), line.begin(), line.end());
            }
            const Bytes noise = pattern(3000, 17);
            text.insert(text.end(), noise.begin(), noise.end());
            text.insert(text.end(), 200, 0);
            const Bytes packed = LzariEncoder().encode(text);
            t.IsTrue(packed.size() < text.size(), "it packs");
            Bytes out;
            t.IsTrue(lzariDecode(packed.data(), packed.size(), text.size(), &out), "decoded");
            t.IsTrue(out == text, "the same bytes");
            const Bytes start(text.begin(), text.begin() + 1000);
            t.IsTrue(lzariDecode(packed.data(), packed.size(), 1000, &out) && out == start, "a part of it");
        });

        tc.Run("Action Replay MAX and SharkPort saves are read", [](TestCase &t)
               {
            Scratch scratch;
            const std::vector<std::pair<std::string, Bytes>> files = {
                {"icon.sys", pattern(964, 18)}, {"GAMEFILE0", pattern(5001, 19)}, {"B", pattern(7, 20)}};
            writeFile(scratch.dir / "save.max", makeMax("BISLPM-66360YS5", files));
            writeFile(scratch.dir / "save.xps", makeShark("BISLPM-66360YS5", files));
            for (const char *name : {"save.max", "save.xps"})
            {
                const Found found = read(scratch.dir / name);
                t.Equals(found.error, std::string(), std::string(name) + " read");
                t.IsTrue(found.saves.size() == 1 && found.saves[0].name == "BISLPM-66360YS5", std::string(name) + ": the save");
                if (found.saves.size() != 1)
                    continue;
                t.Equals(found.saves[0].files.size(), files.size(), std::string(name) + ": its files");
                for (size_t i = 0; i < files.size() && i < found.saves[0].files.size(); ++i)
                    t.IsTrue(found.saves[0].files[i].name == files[i].first && found.saves[0].files[i].data == files[i].second,
                             std::string(name) + ": file " + std::to_string(i));
            }
            Bytes cut = makeMax("BISLPM-66360YS5", files);
            cut.resize(cut.size() / 2);
            writeFile(scratch.dir / "cut.max", cut);
            t.IsTrue(read(scratch.dir / "cut.max").saves.empty(), "a .max cut short is refused");
            writeFile(scratch.dir / "junk.bin", pattern(4000, 21));
            t.IsFalse(read(scratch.dir / "junk.bin").error.empty(), "a file of no kind is refused");
        });
    });
}
