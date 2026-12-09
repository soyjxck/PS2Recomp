#include "MiniTest.h"
#include "game.h"
#include "install/install.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The launcher's installer (ps2xLauncher/src/install) without a window: the
// disc's check, and the install another launcher asks for with --prepare, on
// a made-up disc of three small files in a folder.

namespace ps2x::launcher
{
    namespace
    {
        Game g_tested;
    }

    // What the program's own source (ps2xLauncher/src/app.cpp) gives the
    // installer's: the game, which here is the tests' made-up one.
    const Game &game()
    {
        return g_tested;
    }

    std::string productName()
    {
        return std::string(game().name) + " Recompiled";
    }

    std::string environmentName(const char *name)
    {
        return std::string(game().environment) + "_" + name;
    }
}

namespace
{
    using namespace ps2x::launcher;

    const char kBootFile[] = "TEST_000.01";

    struct Scratch
    {
        fs::path dir;
        Scratch()
        {
            std::error_code ec;
            // a name no other run of the tests has at the same time
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            dir = fs::temp_directory_path(ec) /
                  ("ps2x_install_tests_" + std::to_string(now) + "_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
        }
        ~Scratch()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    };

    void write(const fs::path &path, const std::string &bytes)
    {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    // A folder holding a disc's files: SYSTEM.CNF, which boots `boot`, that
    // file with `executable` in it, and a file of data in a folder.
    fs::path makeDisc(const fs::path &dir, const std::string &boot, const std::string &executable)
    {
        write(dir / "SYSTEM.CNF", "BOOT2 = cdrom0:\\" + boot + ";1\r\nVER = 1.00\r\nVMODE = NTSC\r\n");
        write(dir / boot, executable);
        write(dir / "DATA" / "FILE.BIN", std::string(5000, 'd'));
        return dir;
    }

    // The game the installer is to take `disc` for.
    void describe(const fs::path &disc)
    {
        static std::string sha1;
        sha1 = sha1File(disc / kBootFile);
        ps2x::launcher::g_tested = Game();
        ps2x::launcher::g_tested.name = "Test Game";
        ps2x::launcher::g_tested.program = "testgame";
        ps2x::launcher::g_tested.environment = "PS2X_INSTALL_TEST";
        ps2x::launcher::g_tested.serial = "TEST-00001";
        ps2x::launcher::g_tested.release = "US";
        ps2x::launcher::g_tested.bootFile = kBootFile;
        ps2x::launcher::g_tested.bootSha1 = sha1.c_str();
    }

    bool startsWith(const std::string &text, const char *with)
    {
        return text.rfind(with, 0) == 0;
    }

    // --prepare with these arguments; the lines it says come back.
    int prepared(const fs::path &base, const std::vector<std::string> &arguments, std::vector<std::string> *lines)
    {
        lines->clear();
        return prepare(base, arguments, [lines](const std::string &line) { lines->push_back(line); });
    }
}

void register_ps2_launcher_install_tests()
{
    MiniTest::Case("LauncherInstall", [](TestCase &tc)
                   {
        tc.Run("the game's disc is told from another pressing, another game and a folder that is no disc", [](TestCase &t)
               {
            Scratch scratch;
            const fs::path disc = makeDisc(scratch.dir / "disc", kBootFile, "the game's executable");
            describe(disc);

            Source source;
            std::string err;
            t.IsTrue(identify(disc, &source, &err), "the disc itself: " + err);
            t.IsFalse(source.image, "a folder, not an image");
            t.Equals(source.files, size_t(3), "its three files");

            const fs::path pressing = makeDisc(scratch.dir / "pressing", kBootFile, "another pressing's executable");
            t.IsFalse(identify(pressing, &source, &err), "the same serial with another executable");
            t.IsFalse(source.set(), "which leaves nothing to install");
            t.IsTrue(err.find("SHA-1") != std::string::npos, "and is told by its hash: " + err);

            const fs::path other = makeDisc(scratch.dir / "other", "OTHR_000.02", "the game's executable");
            t.IsFalse(identify(other, &source, &err), "another game's disc");
            t.IsTrue(err.find("OTHR-00002") != std::string::npos, "named by its serial: " + err);

            write(scratch.dir / "plain" / "README.TXT", "no disc");
            t.IsFalse(identify(scratch.dir / "plain", &source, &err), "a folder without SYSTEM.CNF");
            t.IsFalse(identify(scratch.dir / "missing", &source, &err), "a folder that is not there");

            // --check: the same answer as a line
            std::string said;
            t.IsTrue(checkDisc(disc, &said), "--check takes the disc");
            t.Equals(said, utf8(disc) + ": Test Game (US) TEST-00001, folder (0.00 GB to install)", "and says what it is");
            t.IsFalse(checkDisc(other, &said), "and not another game's");
            t.IsTrue(startsWith(said, (utf8(other) + ": this is OTHR-00002").c_str()), "of which it says why: " + said);
        });

        tc.Run("--prepare installs the disc, says how far it is, and leaves an installed game alone", [](TestCase &t)
               {
            Scratch scratch;
            const fs::path disc = makeDisc(scratch.dir / "disc", kBootFile, "the game's executable");
            const fs::path base = scratch.dir / "base";
            describe(disc);
            const std::string given = "--game=" + utf8(disc);

            std::vector<std::string> lines;
            t.Equals(prepared(base, {given}, &lines), 0, "the install succeeds");
            t.IsTrue(lines.size() >= 3, "with a line for the check, the copy and the end");
            if (!lines.empty())
            {
                t.Equals(lines.front(), std::string("progress 0.000 Checking your files"), "the first line");
                t.Equals(lines.back(), std::string("progress 1.000 Installed"), "the last line");
            }
            for (const std::string &line : lines)
                t.IsTrue(startsWith(line, "progress ") && line.find('\n') == std::string::npos, "a progress line: " + line);
            t.IsTrue(installed(base).ready(), "the game counts as installed");
            t.IsTrue(fs::exists(base / "game" / "SYSTEM.CNF") && fs::exists(base / "game" / kBootFile) &&
                         fs::exists(base / "game" / "DATA" / "FILE.BIN"),
                     "its files are in game/");
            t.IsFalse(fs::exists(base / "game" / "setup.partial"), "and nothing is left of the copy's own folder");

            t.Equals(prepared(base, {given}, &lines), 0, "the same disc again");
            t.IsTrue(!lines.empty() && lines.back() == "progress 1.000 Already installed", "has nothing to do");
            t.Equals(prepared(base, {}, &lines), 0, "and so has no disc at all");
            t.IsTrue(!lines.empty() && lines.back() == "progress 1.000 Already installed", "once the game is installed");
        });

        tc.Run("--prepare names the input a wrong disc came in, and asks for the disc where there is no game", [](TestCase &t)
               {
            Scratch scratch;
            const fs::path disc = makeDisc(scratch.dir / "disc", kBootFile, "the game's executable");
            const fs::path other = makeDisc(scratch.dir / "other", "OTHR_000.02", "another game's executable");
            const fs::path base = scratch.dir / "base";
            describe(disc);

            std::vector<std::string> lines;
            t.Equals(prepared(base, {"--game=" + utf8(other)}, &lines), 1, "another game's disc is refused");
            bool named = false;
            for (const std::string &line : lines)
                named = named || startsWith(line, "wrong-input game ");
            t.IsTrue(named, "by a wrong-input line with the input's name");
            t.IsTrue(!lines.empty() && !startsWith(lines.back(), "progress ") && !startsWith(lines.back(), "wrong-input "),
                     "and the reason is the last line");
            t.IsFalse(installed(base).ready(), "nothing is installed");

            t.Equals(prepared(base, {}, &lines), 1, "no disc and no game");
            t.IsTrue(!lines.empty() && startsWith(lines.back(), "The game is not installed yet"), "asks for the disc");
        });

        tc.Run("a port made for a variant with an executable of its own takes the release only with its patch", [](TestCase &t)
               {
            // As Ys V: recompiled from the executable the English patch makes
            // of the Japanese disc's, with a data file of its own as well.
            Scratch scratch;
            const std::string translatedExecutable = "the translated executable";
            const fs::path release = makeDisc(scratch.dir / "release", kBootFile, "the game's executable");
            const fs::path translated = makeDisc(scratch.dir / "translated", kBootFile, translatedExecutable);
            write(translated / "DATA" / "FILE.BIN", std::string(6000, 't'));
            const fs::path mixed = makeDisc(scratch.dir / "mixed", kBootFile, translatedExecutable);
            const fs::path base = scratch.dir / "base";
            describe(release);
            static std::string translatedSha1;
            translatedSha1 = sha1File(translated / kBootFile);
            DiscVariant variant;
            variant.name = "translation";
            variant.files = {{kBootFile, translatedExecutable.size(), ""}, {"DATA/FILE.BIN", 6000, ""}};
            variant.bootSha1 = translatedSha1.c_str();
            variant.patch.name = "translation.xdelta";
            ps2x::launcher::g_tested.discVariants = {variant};
            ps2x::launcher::g_tested.releaseAlone = false;

            Source source;
            std::string err;
            t.IsTrue(identify(release, &source, &err), "the release is the game's disc: " + err);
            t.Equals(source.variant, -1, "and not the variant");
            t.IsTrue(needsPatch(source, Patch(), &err), "but not the game without the patch");
            t.IsTrue(err.find("translation.xdelta") != std::string::npos, "which is named: " + err);
            t.IsFalse(install(base, source, [](uint64_t, uint64_t, const std::string &) { return true; }, &err),
                      "the release alone is not installed");
            t.IsFalse(installed(base).ready(), "nothing is");

            std::vector<std::string> lines;
            t.Equals(prepared(base, {"--game=" + utf8(release)}, &lines), 1, "--prepare refuses it too");
            bool wrong = false;
            for (const std::string &line : lines)
                wrong = wrong || startsWith(line, "wrong-input game ");
            t.IsTrue(wrong, "as a wrong input");
            t.IsFalse(installed(base).ready(), "and installs nothing");

            t.IsTrue(identify(translated, &source, &err), "a disc of the variant, by its own executable: " + err);
            t.Equals(source.variant, 0, "is the variant");
            t.IsFalse(needsPatch(source, Patch(), &err), "and needs nothing more");
            t.Equals(prepared(base, {"--game=" + utf8(translated)}, &lines), 0, "--prepare installs it");
            const Status now = installed(base);
            t.IsTrue(now.ready(), "the game counts as installed with the variant's executable");
            t.Equals(now.variant, 0, "as the variant");

            t.IsFalse(identify(mixed, &source, &err), "the variant's executable with the release's data");
            t.IsTrue(err.find("same version") != std::string::npos, "is a modified copy: " + err);
        });
    });
}
