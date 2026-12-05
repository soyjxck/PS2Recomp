#include "MiniTest.h"
#include "update/inflate.h"
#include "update/sha256.h"
#include "update/update.h"
#include "update/zip.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The launcher's updater (ps2xLauncher/src/update): the parts that need no
// network and no window. Versions, the choice of a release from GitHub's
// list, SHA-256, DEFLATE and .zip reading.

namespace
{
    using namespace ps2x::launcher;
    namespace fs = std::filesystem;

    std::vector<uint8_t> fromHex(const std::string &hex)
    {
        std::vector<uint8_t> bytes;
        for (size_t i = 0; i + 1 < hex.size(); i += 2)
            bytes.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
        return bytes;
    }

    // Sixty lines of text, and the DEFLATE stream zlib makes of them at its
    // best level: one block with codes of its own.
    std::string sixtyLines()
    {
        std::string text;
        for (int i = 0; i < 60; ++i)
            text += "line " + std::to_string(i) + " of the text, and some more of it\n";
        return text;
    }
    const char kSixtyLinesPacked[] =
        "8dd53b6e42311040d13eabf00252c4f381b01c248c82043c297945968fd8c1a9e7567364cffdf65ce36b6cd7b1ffacb1affffd739c9f97f1b73dd678"
        "6cbfeb3dbaed1ff77737b10bec12bbc2aeb13b6077c4ee1bbb93ee994154642ac95493a9285355a6b24c75990a3355265426f8ada84ca84ca84ca84c"
        "a84ca84ca84ca84caa4caa4cf237a632a932a932a932a932a932a932a532a532a532c51746654a654a654a654a654a655a655a655a655a659a8fbfca"
        "b4cab4cab4ca34c8bc00";
    constexpr uint32_t kSixtyLinesCrc = 3823570155u;

    // A stream unpacked whole from memory; false if it is refused.
    bool unpack(const std::vector<uint8_t> &packed, std::string *out)
    {
        size_t at = 0;
        out->clear();
        return inflateRaw(
            [&](uint8_t *to, size_t room)
            {
                // a few bytes at a time, so that every refill is exercised
                const size_t size = std::min<size_t>({room, packed.size() - at, 7u});
                std::copy_n(packed.begin() + static_cast<std::ptrdiff_t>(at), size, to);
                at += size;
                return size;
            },
            [&](const uint8_t *from, size_t size)
            {
                out->append(reinterpret_cast<const char *>(from), size);
                return true;
            });
    }

    // DEFLATE written by hand: bits from each byte's lowest, a code's first
    // bit first.
    struct BitWriter
    {
        std::vector<uint8_t> bytes;
        uint32_t hold = 0;
        int held = 0;

        void bits(uint32_t value, int count)
        {
            for (int i = 0; i < count; ++i)
            {
                hold |= ((value >> i) & 1u) << held;
                if (++held == 8)
                    align();
            }
        }
        void code(uint32_t value, int count)
        {
            for (int i = count - 1; i >= 0; --i)
                bits((value >> i) & 1u, 1);
        }
        void align()
        {
            if (held != 0)
                bytes.push_back(static_cast<uint8_t>(hold));
            hold = 0;
            held = 0;
        }
        // with the standard's codes
        void literal(uint8_t value)
        {
            if (value < 144)
                code(0x30u + value, 8);
            else
                code(0x190u + (value - 144u), 9);
        }
    };

    std::vector<uint8_t> noise(size_t size)
    {
        std::vector<uint8_t> bytes(size);
        uint32_t state = 20261128u;
        for (uint8_t &byte : bytes)
        {
            state = state * 1103515245u + 12345u;
            byte = static_cast<uint8_t>(state >> 16);
        }
        return bytes;
    }

    // A .zip put together in memory.
    struct ZipMaker
    {
        std::vector<uint8_t> bytes, directory;
        uint16_t count = 0;

        static void le(std::vector<uint8_t> &to, uint32_t value, int size)
        {
            for (int i = 0; i < size; ++i)
                to.push_back(static_cast<uint8_t>(value >> (8 * i)));
        }
        void add(const std::string &name, uint16_t method, const std::vector<uint8_t> &packed, uint32_t size, uint32_t crc)
        {
            std::vector<uint8_t> fields;
            le(fields, 20, 2);     // version needed
            le(fields, 0, 2);      // flags
            le(fields, method, 2);
            le(fields, 0, 4);      // time and date
            le(fields, crc, 4);
            le(fields, static_cast<uint32_t>(packed.size()), 4);
            le(fields, size, 4);
            le(fields, static_cast<uint32_t>(name.size()), 2);
            le(fields, 0, 2);      // extra field
            const uint32_t at = static_cast<uint32_t>(bytes.size());
            le(directory, 0x02014b50u, 4);
            le(directory, 20, 2);  // version made by
            directory.insert(directory.end(), fields.begin(), fields.end());
            le(directory, 0, 2);   // comment
            le(directory, 0, 2);   // disk
            le(directory, 0, 2);   // attributes
            le(directory, 0, 4);
            le(directory, at, 4);
            directory.insert(directory.end(), name.begin(), name.end());
            le(bytes, 0x04034b50u, 4);
            bytes.insert(bytes.end(), fields.begin(), fields.end());
            bytes.insert(bytes.end(), name.begin(), name.end());
            bytes.insert(bytes.end(), packed.begin(), packed.end());
            ++count;
        }
        void stored(const std::string &name, const std::string &text)
        {
            add(name, 0, std::vector<uint8_t>(text.begin(), text.end()), static_cast<uint32_t>(text.size()),
                zipCrc32(0, text.data(), text.size()));
        }
        std::vector<uint8_t> finish() const
        {
            std::vector<uint8_t> all = bytes;
            const uint32_t at = static_cast<uint32_t>(all.size());
            all.insert(all.end(), directory.begin(), directory.end());
            le(all, 0x06054b50u, 4);
            le(all, 0, 2);
            le(all, 0, 2);
            le(all, count, 2);
            le(all, count, 2);
            le(all, static_cast<uint32_t>(directory.size()), 4);
            le(all, at, 4);
            le(all, 0, 2);
            return all;
        }
    };

    // A folder of the tests' own under the system's temporary one, removed
    // when it goes out of scope.
    struct Scratch
    {
        fs::path dir;
        Scratch()
        {
            std::error_code ec;
            // a name no other run of the tests has at the same time
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            dir = fs::temp_directory_path(ec) /
                  ("ps2x_update_tests_" + std::to_string(now) + "_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
        }
        ~Scratch()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
        fs::path write(const char *name, const std::vector<uint8_t> &bytes) const
        {
            const fs::path path = dir / name;
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            return path;
        }
        static std::string read(const fs::path &path)
        {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
    };

    const char kReleaseList[] = R"JSON([
      {"tag_name": "v9.0.0", "draft": true, "html_url": "https://github.com/o/r/releases/tag/v9.0.0", "body": "a draft",
       "assets": [{"name": "r-9.0.0-win64.zip", "size": 9,
                   "digest": "sha256:0000000000000000000000000000000000000000000000000000000000000000",
                   "browser_download_url": "https://github.com/o/r/releases/download/v9.0.0/r-9.0.0-win64.zip"}]},
      {"tag_name": "v0.1.5-alpha", "draft": false, "html_url": "https://github.com/o/r/releases/tag/v0.1.5-alpha", "body": "older",
       "published_at": "2026-11-01T10:00:00Z",
       "assets": [{"name": "r-0.1.5-alpha-win64.zip", "size": 1,
                   "digest": "sha256:1111111111111111111111111111111111111111111111111111111111111111",
                   "browser_download_url": "https://github.com/o/r/releases/download/v0.1.5-alpha/r-0.1.5-alpha-win64.zip"}]},
      {"tag_name": "v0.2.0-alpha", "draft": false, "html_url": "https://github.com/o/r/releases/tag/v0.2.0-alpha",
       "body": "## New\n\n- a dash — and \"quotes\"\n", "published_at": "2026-11-28T12:34:56Z",
       "assets": [{"name": "r-0.2.0-alpha-linux.tar.gz", "size": 5,
                   "digest": "sha256:2222222222222222222222222222222222222222222222222222222222222222",
                   "browser_download_url": "https://github.com/o/r/releases/download/v0.2.0-alpha/r-0.2.0-alpha-linux.tar.gz"},
                  {"name": "r-0.2.0-alpha-win64.zip", "size": 1447,
                   "digest": "SHA256:ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef0123456789",
                   "browser_download_url": "https://github.com/o/r/releases/download/v0.2.0-alpha/r-0.2.0-alpha-win64.zip"}]},
      {"tag_name": "v0.3.0-alpha", "draft": false, "html_url": "https://github.com/o/r", "body": "nothing for Windows", "assets": []},
      {"tag_name": "v0.4.0-alpha", "draft": false, "html_url": "https://elsewhere.example/", "body": "a link that is not GitHub's",
       "assets": [{"name": "r-0.4.0-alpha-win64.zip", "size": 3,
                   "digest": "sha256:3333333333333333333333333333333333333333333333333333333333333333",
                   "browser_download_url": "https://elsewhere.example/r-0.4.0-alpha-win64.zip"}]},
      {"tag_name": "v0.5.0-alpha", "draft": false, "html_url": "https://github.com/o/r", "body": "no digest",
       "assets": [{"name": "r-0.5.0-alpha-win64.zip", "size": 3,
                   "browser_download_url": "https://github.com/o/r/releases/download/v0.5.0-alpha/r-0.5.0-alpha-win64.zip"}]}
    ])JSON";
}

void register_ps2_launcher_update_tests()
{
    MiniTest::Case("LauncherUpdate", [](TestCase &tc)
                   {
        tc.Run("versions are ordered by their numbers, then alpha, beta, release candidate, release", [](TestCase &t)
               {
            const struct
            {
                const char *a, *b;
                bool newer;
            } kCases[] = {{"0.2.0", "0.1.9", true}, {"v0.2.0-alpha", "0.1.0", true}, {"0.2.0-alpha", "0.2.0", false},
                          {"0.2.0", "0.2.0-beta", true}, {"0.2.0-beta", "0.2.0-alpha", true}, {"0.2.0-rc", "0.2.0-beta", true},
                          {"0.2.0 alpha", "v0.2.0-alpha", false}, {"0.10.0", "0.9.9", true}, {"1.0", "1.0.0", false},
                          {"0.2.0-beta.2", "0.2.0-beta.1", true}, {"0.2.1-alpha", "0.2.0", true}, {"0.2.0", "0.2.0", false}};
            for (const auto &c : kCases)
                t.IsTrue(versionNewer(c.a, c.b) == c.newer, std::string(c.a) + " against " + c.b);
        });

        tc.Run("a build from a source tree has no release's version", [](TestCase &t)
               {
            for (const char *version : {"0.1.0-alpha", "v0.1.0", "1.2", "v0.1.0-alpha-3-g992d085"})
                t.IsTrue(isReleaseVersion(version), std::string(version) + " is a release's");
            for (const char *version : {"dev", "992d085-dirty", "a5a720c", "", "7", "v", "1."})
                t.IsFalse(isReleaseVersion(version), std::string("'") + version + "' is not");
        });

        tc.Run("a game another launcher started leaves its updates to that launcher", [](TestCase &t)
               {
            // RECOMPLAUNCHER is put back as it was once the test is over.
            const char *was = std::getenv("RECOMPLAUNCHER");
            const std::string before = was ? was : "";
            const auto set = [](const char *value)
            {
#ifdef _WIN32
                _putenv_s("RECOMPLAUNCHER", value); // "" takes it away
#else
                if (*value)
                    setenv("RECOMPLAUNCHER", value, 1);
                else
                    unsetenv("RECOMPLAUNCHER");
#endif
            };
            set("");
            t.IsFalse(updatesByOtherLauncher(), "started by nothing of the kind");
            set("1");
            t.IsTrue(updatesByOtherLauncher(), "RECOMPLAUNCHER=1, as RecompLauncher and Quiver Launcher set it");
            set("0");
            t.IsFalse(updatesByOtherLauncher(), "RECOMPLAUNCHER=0 is off");
            set(before.c_str());
        });

        tc.Run("the newest release with this platform's zip, GitHub's link and a digest is picked", [](TestCase &t)
               {
            Release release;
            std::string err;
            t.IsTrue(pickRelease(kReleaseList, "0.1.0-alpha", "-win64.zip", &release, &err), "one is found");
            t.Equals(release.tag, std::string("v0.2.0-alpha"), "not the draft, the one without a zip, the foreign link or the one without a digest");
            t.Equals(release.label, std::string("0.2.0 alpha"), "its label");
            t.Equals(release.name, std::string("r-0.2.0-alpha-win64.zip"), "the Windows zip, not the other asset");
            t.Equals(release.size, static_cast<uint64_t>(1447), "its size");
            t.Equals(release.sha256, std::string("abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"), "its digest, in lower case");
            t.Equals(release.date, std::string("2026-11-28"), "its day");
            t.Equals(release.notes, std::string("## New\n\n- a dash \xE2\x80\x94 and \"quotes\"\n"), "its notes, escapes read");
            t.Equals(release.page, std::string("https://github.com/o/r/releases/tag/v0.2.0-alpha"), "its page");

            t.IsFalse(pickRelease(kReleaseList, "0.2.0-alpha", "-win64.zip", &release, &err), "nothing for the version that is out");
            t.IsFalse(pickRelease(kReleaseList, "0.2.0", "-win64.zip", &release, &err), "nor for its final release");
            t.IsTrue(err.empty(), "and that is no error");
            t.IsFalse(pickRelease("{\"message\": \"Not Found\"}", "0.1.0", "-win64.zip", &release, &err), "an answer that is no list");
            t.IsFalse(err.empty(), "is an error");
            err.clear();
            t.IsFalse(pickRelease("[{\"tag_name\": \"v1.0.0\", \"assets\": [", "0.1.0", "-win64.zip", &release, &err), "a list cut short");
            t.IsFalse(err.empty(), "is an error too");
        });

        tc.Run("SHA-256 and CRC-32 give the standards' own examples", [](TestCase &t)
               {
            Sha256 empty;
            t.Equals(empty.hex(), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "of nothing");
            Sha256 abc;
            abc.update("abc", 3);
            t.Equals(abc.hex(), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "of abc");
            Sha256 million;
            const std::string piece(977, 'a'); // not a multiple of a block
            for (size_t left = 1000000; left != 0;)
            {
                const size_t size = std::min(left, piece.size());
                million.update(piece.data(), size);
                left -= size;
            }
            t.Equals(million.hex(), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"), "of a million a");
            t.Equals(zipCrc32(0, "123456789", 9), 0xCBF43926u, "the CRC-32 of 123456789");
            t.Equals(zipCrc32(zipCrc32(0, "1234", 4), "56789", 5), 0xCBF43926u, "and in two pieces");
        });

        tc.Run("DEFLATE blocks of each kind unpack to what was packed", [](TestCase &t)
               {
            std::string out;
            t.IsTrue(unpack(fromHex(kSixtyLinesPacked), &out), "a block with codes of its own");
            t.IsTrue(out == sixtyLines(), "is the sixty lines");
            t.Equals(zipCrc32(0, out.data(), out.size()), kSixtyLinesCrc, "with zlib's CRC-32 of them");
            t.IsTrue(unpack(fromHex("cb48cdc9c957c840277514caf38b725200"), &out), "a block with the standard's codes");
            t.Equals(out, std::string("hello hello hello hello, world"), "is the greeting");
            t.IsTrue(unpack(fromHex("010f00f0ff73746f726564206173206974206973"), &out), "a block stored as it is");
            t.Equals(out, std::string("stored as it is"), "is what it says");
        });

        tc.Run("matches reach back the full 32 KB while the output goes round its buffer", [](TestCase &t)
               {
            // 32 KB of noise stored, then the same again a thousand times as
            // matches of the greatest length at the greatest distance.
            const std::vector<uint8_t> first = noise(32768);
            BitWriter w;
            w.bits(0, 1);
            w.bits(0, 2);
            w.align();
            w.bytes.push_back(0x00);
            w.bytes.push_back(0x80);
            w.bytes.push_back(0xFF);
            w.bytes.push_back(0x7F);
            w.bytes.insert(w.bytes.end(), first.begin(), first.end());
            w.bits(1, 1);
            w.bits(1, 2);
            for (int i = 0; i < 1000; ++i)
            {
                w.code(0xC0u + 5u, 8);   // length 258
                w.code(29u, 5);          // distance 24577 and up
                w.bits(32768u - 24577u, 13);
            }
            w.literal('e');
            w.literal(200);
            w.code(0u, 7);
            w.align();
            std::string out;
            t.IsTrue(unpack(w.bytes, &out), "the stream is taken");
            t.Equals(out.size(), static_cast<size_t>(32768 + 258000 + 2), "its length");
            bool same = out.size() == 32768u + 258000u + 2u;
            for (size_t i = 0; same && i < 32768u + 258000u; ++i)
                same = static_cast<uint8_t>(out[i]) == first[i % 32768u];
            t.IsTrue(same, "the noise over and over");
            t.IsTrue(same && out[out.size() - 2] == 'e' && static_cast<uint8_t>(out.back()) == 200, "then the two bytes written out");
        });

        tc.Run("a damaged DEFLATE stream is refused", [](TestCase &t)
               {
            std::string out;
            t.IsFalse(unpack({}, &out), "nothing at all");
            std::vector<uint8_t> cut = fromHex(kSixtyLinesPacked);
            cut.resize(cut.size() - 10);
            t.IsFalse(unpack(cut, &out), "a stream cut short");
            BitWriter kind;
            kind.bits(1, 1);
            kind.bits(3, 2);
            kind.align();
            t.IsFalse(unpack(kind.bytes, &out), "a block of no kind there is");
            BitWriter before;
            before.bits(1, 1);
            before.bits(1, 2);
            before.code(1u, 7); // length 3
            before.code(0u, 5); // distance 1, with nothing unpacked yet
            before.code(0u, 7);
            before.align();
            t.IsFalse(unpack(before.bytes, &out), "a match from before the start");
            t.IsFalse(unpack(fromHex("010f00f0fe73746f726564206173206974206973"), &out), "a stored block whose two lengths disagree");
            BitWriter codes;
            codes.bits(1, 1);
            codes.bits(2, 2);
            codes.bits(0, 5);
            codes.bits(0, 5);
            codes.bits(15, 4);
            for (int i = 0; i < 19; ++i)
                codes.bits(1, 3); // nineteen codes of one bit: there is room for two
            codes.align();
            t.IsFalse(unpack(codes.bytes, &out), "codes that cannot all be");
        });

        tc.Run("a .zip is listed and unpacked, each file checked", [](TestCase &t)
               {
            const Scratch scratch;
            const std::string lines = sixtyLines();
            ZipMaker zip;
            zip.stored("top/a.txt", "hello");
            zip.add("top/sub/", 0, {}, 0, 0);
            zip.add("top/sub/b.txt", 8, fromHex(kSixtyLinesPacked), static_cast<uint32_t>(lines.size()), kSixtyLinesCrc);
            zip.stored("top/empty", "");
            const fs::path path = scratch.write("good.zip", zip.finish());
            std::vector<ZipEntry> entries;
            std::string err;
            t.IsTrue(zipList(path, &entries, &err), "the archive is listed");
            t.Equals(entries.size(), static_cast<size_t>(4), "four entries");
            if (entries.size() == 4)
            {
                t.IsTrue(entries[1].dir && !entries[0].dir && !entries[2].dir, "one of them a folder");
                t.Equals(entries[2].name, std::string("top/sub/b.txt"), "names as stored");
                uint64_t progress = 0;
                t.IsTrue(zipExtract(path, entries[0], scratch.dir / "out" / "a.txt", nullptr, &err), "a stored file is unpacked");
                t.Equals(Scratch::read(scratch.dir / "out" / "a.txt"), std::string("hello"), "and is what was stored");
                t.IsTrue(zipExtract(path, entries[2], scratch.dir / "out" / "sub" / "b.txt",
                                    [&](uint64_t read)
                                    {
                                        progress = read;
                                        return true;
                                    },
                                    &err),
                         "a deflated file is unpacked, its folder made");
                t.IsTrue(Scratch::read(scratch.dir / "out" / "sub" / "b.txt") == lines, "and is the sixty lines");
                t.Equals(progress, entries[2].csize, "having told of every byte it read");
                t.IsTrue(zipExtract(path, entries[3], scratch.dir / "out" / "empty", nullptr, &err), "an empty file is unpacked");
                t.IsTrue(fs::exists(scratch.dir / "out" / "empty") && fs::file_size(scratch.dir / "out" / "empty") == 0, "and is empty");
                t.IsFalse(zipExtract(path, entries[2], scratch.dir / "out" / "stopped.txt", [](uint64_t) { return false; }, &err),
                          "a cancelled one is not");
                t.Equals(err, std::string("cancelled"), "and says so");
            }
        });

        tc.Run("a .zip that is damaged, or names a file outside its folder, is refused", [](TestCase &t)
               {
            const Scratch scratch;
            const std::string lines = sixtyLines();
            std::vector<ZipEntry> entries;
            std::string err;

            std::vector<uint8_t> packed = fromHex(kSixtyLinesPacked);
            packed[packed.size() / 2] ^= 0x10;
            ZipMaker flipped;
            flipped.add("b.txt", 8, packed, static_cast<uint32_t>(lines.size()), kSixtyLinesCrc);
            fs::path path = scratch.write("flipped.zip", flipped.finish());
            t.IsTrue(zipList(path, &entries, &err) && entries.size() == 1, "an archive with a changed byte is listed");
            if (entries.size() == 1)
                t.IsFalse(zipExtract(path, entries[0], scratch.dir / "flipped.txt", nullptr, &err), "but its file is not unpacked");

            ZipMaker wrong;
            wrong.add("a.txt", 0, {'h', 'e', 'l', 'l', 'o'}, 5, 0x12345678u);
            path = scratch.write("wrong.zip", wrong.finish());
            t.IsTrue(zipList(path, &entries, &err) && entries.size() == 1, "one whose checksum is another file's is listed");
            if (entries.size() == 1)
                t.IsFalse(zipExtract(path, entries[0], scratch.dir / "wrong.txt", nullptr, &err), "but not unpacked");

            ZipMaker longer;
            longer.add("b.txt", 8, fromHex(kSixtyLinesPacked), 100, kSixtyLinesCrc);
            path = scratch.write("longer.zip", longer.finish());
            t.IsTrue(zipList(path, &entries, &err) && entries.size() == 1, "one that unpacks to more than it lists is listed");
            if (entries.size() == 1)
                t.IsFalse(zipExtract(path, entries[0], scratch.dir / "longer.txt", nullptr, &err), "but not unpacked");

            for (const char *name : {"../evil.txt", "top/../../evil.txt", "/evil.txt", "\\evil.txt"})
            {
                ZipMaker outside;
                outside.stored(name, "evil");
                path = scratch.write("outside.zip", outside.finish());
                t.IsFalse(zipList(path, &entries, &err), std::string("an archive that names ") + name);
            }

            std::vector<uint8_t> cut = flipped.finish();
            cut.resize(cut.size() - 30);
            t.IsFalse(zipList(scratch.write("cut.zip", cut), &entries, &err), "an archive without its end");
            t.IsFalse(zipList(scratch.write("text.zip", {'n', 'o', 't', ' ', 'a', ' ', 'z', 'i', 'p'}), &entries, &err), "a file that is no archive");
            t.IsFalse(zipList(scratch.dir / "missing.zip", &entries, &err), "a file that is not there");
        });
    });
}
