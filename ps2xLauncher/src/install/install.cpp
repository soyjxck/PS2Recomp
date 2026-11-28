// The installer's core: see install/install.h.
#include "install/install.h"
#include "install/sha1.h"
#include "game.h"

#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace ps2x::launcher
{
    namespace
    {
        fs::path gameDir(const fs::path &base) { return base / "game"; }
        fs::path staging(const fs::path &base) { return base / "game" / "setup.partial"; }

        // Put `from` at `to`, replacing what is there (a file copied off a
        // disc by hand is read-only, which stops a rename over it on
        // Windows). The file that was there goes only as the new one takes
        // its place: where that fails, it is still there.
        bool moveOver(const fs::path &from, const fs::path &to, std::string *err)
        {
            std::error_code ec;
            fs::create_directories(to.parent_path(), ec);
            if (fs::exists(to, ec))
                fs::permissions(to, fs::perms::owner_write, fs::perm_options::add, ec);
            ec.clear();
            fs::rename(from, to, ec);
            if (ec)
            {
                *err = "could not move " + utf8(to.filename()) + " into place: " + ec.message();
                return false;
            }
            return true;
        }
    }

    fs::path executablePath()
    {
        std::error_code ec;
#if defined(_WIN32)
        std::vector<wchar_t> buffer(32768);
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length != 0 && length < buffer.size())
            return fs::path(std::wstring(buffer.data(), length));
#elif defined(__APPLE__)
        uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        std::vector<char> buffer(size + 1u, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) == 0)
        {
            const fs::path resolved = fs::canonical(fs::path(buffer.data()), ec);
            return ec ? fs::path(buffer.data()) : resolved;
        }
#else
        const fs::path self = fs::read_symlink("/proc/self/exe", ec);
        if (!ec)
            return self;
#endif
        return fs::current_path(ec) / game().program;
    }

    fs::path installBase()
    {
        const std::string variable = environmentName("INSTALL_BASE");
#if defined(_WIN32)
        // As UTF-16: the folder may have a name outside the code page.
        if (const wchar_t *named = _wgetenv(std::wstring(variable.begin(), variable.end()).c_str()); named && *named)
            return fs::absolute(fs::path(named));
#else
        if (const char *named = std::getenv(variable.c_str()); named && *named)
            return fs::absolute(fs::path(named));
#endif
        const fs::path self = executablePath();
#if defined(__APPLE__)
        // Inside an .app bundle nothing may be written beside the executable.
        if (utf8(self).find(".app/Contents/MacOS/") != std::string::npos)
            if (const char *home = std::getenv("HOME"); home && *home)
                return fs::path(home) / "Library" / "Application Support" / productName();
#endif
        return self.parent_path();
    }

    std::string bootPath()
    {
        return std::string("game/") + game().bootFile;
    }

    Status installed(const fs::path &base)
    {
        std::error_code ec;
        Status status;
        // The executable is moved into place last: with it, the copy is whole.
        status.disc = fs::exists(gameDir(base) / "SYSTEM.CNF", ec) &&
                      sha1File(gameDir(base) / game().bootFile) == game().bootSha1;
        return status;
    }

    void clearStaging(const fs::path &base)
    {
        std::error_code ec;
        fs::remove_all(staging(base), ec);
    }

    bool identify(const fs::path &p, Source *source, std::string *err)
    {
        *source = Source();
        Disc disc;
        if (!openDisc(p, &disc, err))
            return false;
        source->path = p;
        source->image = disc.isImage;
        source->bytes = disc.total;
        source->files = disc.files.size();
        return true;
    }

    uint64_t freeBytes(const fs::path &base)
    {
        std::error_code ec;
        fs::path p = fs::absolute(base, ec);
        while (!p.empty() && !fs::exists(p, ec) && p != p.parent_path())
            p = p.parent_path();
        const fs::space_info space = fs::space(p, ec);
        return ec ? 0 : static_cast<uint64_t>(space.available);
    }

    bool install(const fs::path &base, const Source &source,
                 const std::function<bool(uint64_t, uint64_t, const std::string &)> &progress, std::string *err)
    {
        std::error_code ec;
        const fs::path folder = gameDir(base), stage = staging(base);
        fs::create_directories(folder, ec);
        if (ec)
        {
            *err = "could not create " + utf8(folder) + ": " + ec.message();
            return false;
        }
        fs::remove_all(stage, ec); // a run that was cut short

        Disc disc;
        if (!openDisc(source.path, &disc, err))
            return false;
        // The install's own folder given as the disc: there is nothing to copy.
        if (!disc.isImage && fs::equivalent(source.path, folder, ec))
            return true;

        if (!progress(0, disc.total, "Copying the game"))
        {
            *err = "cancelled";
            return false;
        }
        if (!copyDisc(
                disc, stage, [&](uint64_t done, uint64_t total) { return progress(done, total, "Copying the game"); },
                err))
        {
            fs::remove_all(stage, ec);
            return false;
        }

        // Into place, the executable last: installed() goes by it.
        progress(disc.total, disc.total, "Finishing");
        for (int last = 0; last < 2; ++last)
            for (const DiscFile &file : disc.files)
            {
                if ((file.path == game().bootFile) != (last == 1))
                    continue;
                const fs::path relative = pathFromUtf8(file.path);
                if (!moveOver(stage / relative, folder / relative, err))
                {
                    fs::remove_all(stage, ec);
                    return false;
                }
            }
        fs::remove_all(stage, ec);
        if (!installed(base).ready())
        {
            *err = "the copy in " + utf8(folder) + " does not check out (a failing drive?)";
            return false;
        }
        return true;
    }

    int installCli(const fs::path &base, const fs::path &sourcePath)
    {
        Source source;
        std::string err;
        if (!identify(sourcePath, &source, &err))
        {
            std::printf("%s: %s\n", utf8(sourcePath).c_str(), err.c_str());
            return 1;
        }
        std::printf("%s: %s (%s) %s, %s\n", utf8(sourcePath).c_str(), game().name, game().release, game().serial,
                    source.image ? "disc image" : "folder");
        const uint64_t space = freeBytes(base);
        std::printf("installing %.2f GB into %s (%.1f GB free)\n", source.bytes / 1073741824.0, utf8(base).c_str(),
                    space / 1073741824.0);
        if (space != 0 && source.bytes > space)
        {
            std::printf("not enough space\n");
            return 1;
        }
        int lastPercent = -1;
        std::string step;
        const bool ok = install(
            base, source,
            [&](uint64_t done, uint64_t total, const std::string &what)
            {
                const int percent = total != 0 ? static_cast<int>(done * 100 / total) : 100;
                if (percent != lastPercent || what != step)
                {
                    if (what != step && !step.empty())
                        std::printf("\n");
                    lastPercent = percent;
                    step = what;
                    std::printf("\r%-24s %3d%%", what.c_str(), percent);
                    std::fflush(stdout);
                }
                return true;
            },
            &err);
        std::printf("\n");
        if (!ok)
        {
            std::printf("install failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("installed\n");
        return 0;
    }
}
