// The installer's core: see install/install.h. What it says of an install,
// its steps and what went wrong, it says in the player's language
// (runtime/ps2_lang.h): the setup shows it, and so does a launcher that runs
// --prepare. The words of the lines themselves (progress, wrong-input) and
// what goes to stderr are for programs and logs, and stay as they are.
#include "install/install.h"
#include "install/sha1.h"
#include "game.h"
#include "runtime/ps2_lang.h"
#include "runtime/ps2_settings_store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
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
                *err = trf("could not move {1} into place: {2}", utf8(to.filename()), errorText(ec));
                return false;
            }
            return true;
        }

        // A message on one line, for a launcher that reads lines: runs of
        // spaces and line ends become one space, and what is past `most`
        // bytes is left off (never the middle of a character).
        std::string oneLine(const std::string &text, size_t most)
        {
            std::string line;
            for (const char c : text)
            {
                const unsigned char byte = static_cast<unsigned char>(c);
                const bool space = byte <= 0x20 || byte == 0x7F;
                if (space && (line.empty() || line.back() == ' '))
                    continue;
                line += space ? ' ' : c;
            }
            while (!line.empty() && line.back() == ' ')
                line.pop_back();
            if (line.size() > most)
            {
                size_t end = most;
                while (end > 0 && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80)
                    --end;
                line.resize(end);
            }
            return line;
        }

        // "Drakengard 2 (US) SLUS-21373, disc image": what a disc that was
        // checked is, with what installing it takes if `gigabytes` is given.
        std::string discSaid(const Source &source, const char *gigabytes = nullptr)
        {
            // TRANSLATORS: What a disc is, after the game's name: "Drakengard 2 (US) SLUS-21373, disc image".
            const char *kind = source.image ? tr("disc image") : tr("folder");
            if (source.variant >= 0)
            {
                // TRANSLATORS: A disc of a version the community made, on the command line: the game's name, its
                // region, its serial, "disc image" or "folder", what version ("the undub v1.0a (Japanese voices)")
                // and how much installing it writes.
                if (gigabytes)
                    return trf("{1} ({2}) {3}, {4}: {5} ({6} GB to install)", gameName(), game().release, game().serial,
                               kind, variantName(source.variant), gigabytes);
                return trf("{1} ({2}) {3}, {4}: {5}", gameName(), game().release, game().serial, kind,
                           variantName(source.variant));
            }
            // TRANSLATORS: A disc that was checked, on the command line: the game's name, its region, its
            // serial, "disc image" or "folder", and how much installing it writes.
            if (gigabytes)
                return trf("{1} ({2}) {3}, {4} ({5} GB to install)", gameName(), game().release, game().serial, kind,
                           gigabytes);
            return trf("{1} ({2}) {3}, {4}", gameName(), game().release, game().serial, kind);
        }

        std::string gigabytesOf(uint64_t bytes, const char *format)
        {
            char text[32];
            std::snprintf(text, sizeof(text), format, static_cast<double>(bytes) / 1073741824.0);
            return text;
        }

        std::string upper(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return text;
        }

        // Has `folder` every file of `variant`, at its size?
        bool holds(const fs::path &folder, const DiscVariant &variant)
        {
            if (variant.files.empty())
                return false;
            for (const VariantFile &file : variant.files)
            {
                std::error_code ec;
                if (fs::file_size(folder / pathFromUtf8(file.path), ec) != file.size || ec)
                    return false;
            }
            return true;
        }

        bool isVariantFile(const DiscVariant &variant, const std::string &path)
        {
            for (const VariantFile &file : variant.files)
                if (upper(file.path) == path)
                    return true;
            return false;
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
        if (fs::exists(gameDir(base) / "SYSTEM.CNF", ec))
        {
            const std::string boot = sha1File(gameDir(base) / game().bootFile);
            status.disc = game().releaseAlone && boot == game().bootSha1;
            for (const DiscVariant &variant : game().discVariants)
                status.disc = status.disc || (*variant.bootSha1 && boot == variant.bootSha1);
        }
        // Which variant of the disc, by the sizes of its own files.
        const std::vector<DiscVariant> &variants = game().discVariants;
        for (size_t v = 0; status.disc && v < variants.size(); ++v)
        {
            if (status.variant < 0 && holds(gameDir(base), variants[v]))
                status.variant = static_cast<int>(v);
            if (*variants[v].folder && holds(gameDir(base) / pathFromUtf8(variants[v].folder), variants[v]))
                status.beside.push_back(static_cast<int>(v));
        }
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
        source->variant = disc.variant;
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
        if (needsPatch(source, Patch(), err))
            return false;
        std::error_code ec;
        const fs::path folder = gameDir(base), stage = staging(base);
        fs::create_directories(folder, ec);
        if (ec)
        {
            *err = trf("could not create {1}: {2}", utf8(folder), errorText(ec));
            return false;
        }
        fs::remove_all(stage, ec); // a run that was cut short

        Disc disc;
        if (!openDisc(source.path, &disc, err))
            return false;
        // The install's own folder given as the disc: there is nothing to copy.
        if (!disc.isImage && fs::equivalent(source.path, folder, ec))
            return true;

        const std::string copying = tr("Copying the game");
        if (!progress(0, disc.total, copying))
        {
            *err = tr("cancelled");
            return false;
        }
        if (!copyDisc(
                disc, stage, [&](uint64_t done, uint64_t total) { return progress(done, total, copying); }, err))
        {
            fs::remove_all(stage, ec);
            return false;
        }

        // Into place, the executable last: installed() goes by it.
        progress(disc.total, disc.total, tr("Finishing"));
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
            *err = trf("the copy in {1} does not check out (a failing drive?)", utf8(folder));
            return false;
        }
        return true;
    }

    bool canKeepRelease(const Status &have, const Source &source, const Patch &patch)
    {
        const int variant = patch.set() ? patch.variant : source.variant;
        if (variant < 0 || !*game().discVariants[static_cast<size_t>(variant)].folder || !game().releaseAlone)
            return false;
        // The release's files: they come with the image the patch is applied to, or are installed already.
        return patch.set() || (have.disc && have.variant < 0);
    }

    uint64_t installBytes(const Status &have, const Source &source, const Patch &patch, bool keepRelease)
    {
        const int variant = patch.set() ? patch.variant : source.variant;
        if (variant < 0)
            return source.bytes;
        const bool beside = keepRelease && canKeepRelease(have, source, patch);
        if (beside && have.disc && have.variant < 0)
            return variantBytes(variant);
        return beside ? source.bytes + variantBytes(variant) : source.bytes;
    }

    bool install(const fs::path &base, const Source &source, const Patch &patch, bool keepRelease,
                 const std::function<bool(uint64_t, uint64_t, const std::string &)> &progress, std::string *err)
    {
        const int variant = patch.set() ? patch.variant : source.variant;
        if (variant < 0)
            return install(base, source, progress, err);
        const DiscVariant &described = game().discVariants[static_cast<size_t>(variant)];
        const Status have = installed(base);
        const bool beside = keepRelease && canKeepRelease(have, source, patch);
        const bool releaseThere = have.disc && have.variant < 0;
        if (patch.set() && !patchApplies(source, patch, err))
            return false;

        std::error_code ec;
        const fs::path folder = gameDir(base), stage = staging(base);
        fs::create_directories(folder, ec);
        if (ec)
        {
            *err = trf("could not create {1}: {2}", utf8(folder), errorText(ec));
            return false;
        }
        fs::remove_all(stage, ec); // a run that was cut short
        const auto failed = [&]
        {
            fs::remove_all(stage, ec);
            return false;
        };
        Disc disc;
        if (!openDisc(source.path, &disc, err))
            return false;

        // The disc's files that are copied: with a patch, the release's (all
        // of them beside the variant, else those the variant does not have
        // its own of), unless they are installed already and are kept; from
        // a disc of the variant, its own beside the release's, else all.
        const fs::path own = beside ? stage / pathFromUtf8(described.folder) : stage;
        Disc copy = disc;
        copy.files.clear();
        copy.total = 0;
        for (const DiscFile &file : disc.files)
        {
            const bool variantFile = isVariantFile(described, file.path);
            const bool take = patch.set() ? !(beside && releaseThere) && (beside || !variantFile)
                                          : !beside || variantFile;
            if (take)
            {
                copy.files.push_back(file);
                copy.total += file.size;
            }
        }
        const std::string copying = tr("Copying the game");
        std::map<std::string, std::string> sha1s;
        if (!copy.files.empty())
        {
            if (!progress(0, copy.total, copying))
            {
                *err = tr("cancelled");
                return false;
            }
            if (!copyDisc(
                    copy, patch.set() ? stage : own, [&](uint64_t done, uint64_t total) { return progress(done, total, copying); },
                    err, patch.set() ? nullptr : &sha1s))
                return failed();
        }
        if (patch.set())
        {
            // TRANSLATORS: A step of the install: the patch a player added (an undub) is applied to their disc image.
            const std::string applying = tr("Applying the patch");
            if (!applyPatch(source.path, patch, own,
                            [&](uint64_t done, uint64_t total) { return progress(done, total, applying); }, err))
                return failed();
        }
        else
            for (const VariantFile &file : described.files)
            {
                const std::string sha1 = sha1s[upper(file.path)];
                if (*file.sha1 && sha1 != file.sha1)
                {
                    *err = trf("the disc's {1} is not {2}'s (SHA-1 {3}): a damaged or another copy", file.path,
                               tr(described.name), sha1);
                    return failed();
                }
            }

        // Into place: the disc's files the executable last, as an install
        // of the release goes, where they were written; then the variant's
        // folder, in the place of the one there, if any.
        progress(1, 1, tr("Finishing"));
        const bool intoGame = !(beside && releaseThere);
        for (int last = 0; intoGame && last < 2; ++last)
            for (const DiscFile &file : disc.files)
            {
                if ((file.path == game().bootFile) != (last == 1))
                    continue;
                const fs::path relative = pathFromUtf8(file.path);
                if (!moveOver(stage / relative, folder / relative, err))
                    return failed();
            }
        if (*described.folder)
        {
            const fs::path kept = folder / pathFromUtf8(described.folder);
            fs::remove_all(kept, ec); // the one there before, or, with the variant now the game, one it no longer needs
            if (beside)
            {
                fs::rename(own, kept, ec);
                if (ec)
                {
                    *err = trf("could not move {1} into place: {2}", utf8(kept.filename()), errorText(ec));
                    return failed();
                }
            }
        }
        fs::remove_all(stage, ec);
        const Status now = installed(base);
        const bool there = now.ready() && (beside ? std::find(now.beside.begin(), now.beside.end(), variant) != now.beside.end()
                                                  : now.variant == variant);
        if (!there)
        {
            *err = trf("the copy in {1} does not check out (a failing drive?)", utf8(folder));
            return false;
        }
        return true;
    }

    bool selectVariant(const fs::path &settings, int variant)
    {
        if (variant < 0 || variant >= static_cast<int>(game().discVariants.size()))
            return false;
        const std::string setting = game().discVariants[static_cast<size_t>(variant)].setting;
        const size_t equals = setting.find('=');
        if (equals == std::string::npos)
            return false;
        const std::string key = setting.substr(0, equals), value = setting.substr(equals + 1);
        std::string text;
        if (std::ifstream in(settings, std::ios::binary); in)
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        else
            text = game().defaultSettings;
        text = ps2x::settingsFileWith(text, {{key, value}});
        std::ofstream out(settings, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close();
        if (!out)
            return false;
        ps2x::setSetting(key.c_str(), value.c_str()); // what this program reads of it from now on
        return true;
    }

    int installCli(const fs::path &base, const fs::path &sourcePath, const fs::path &patchPath)
    {
        Source source;
        std::string err;
        if (!identify(sourcePath, &source, &err))
        {
            std::printf("%s: %s\n", utf8(sourcePath).c_str(), err.c_str());
            return 1;
        }
        std::printf("%s: %s\n", utf8(sourcePath).c_str(), discSaid(source).c_str());
        Patch patch;
        if (!patchPath.empty() && (!identifyPatch(patchPath, &patch, &err) || !patchApplies(source, patch, &err)))
        {
            std::printf("%s: %s\n", utf8(patchPath).c_str(), err.c_str());
            return 1;
        }
        // Where the release is not the game alone, the patch the player
        // downloaded beside the image will do.
        if (patchPath.empty() && needsPatch(source, patch, &err) &&
            !(source.image && patchBeside(sourcePath, &patch) && patchApplies(source, patch, &err)))
        {
            std::printf("%s: %s\n", utf8(sourcePath).c_str(), err.c_str());
            return 1;
        }
        const Status have = installed(base);
        const uint64_t bytes = installBytes(have, source, patch, true);
        const uint64_t space = freeBytes(base);
        std::printf("%s\n", trf("installing {1} GB into {2} ({3} GB free)", gigabytesOf(bytes, "%.2f"), utf8(base),
                                gigabytesOf(space, "%.1f"))
                                .c_str());
        if (space != 0 && bytes > space)
        {
            std::printf("%s\n", tr("not enough space"));
            return 1;
        }
        int lastPercent = -1;
        std::string step;
        const bool ok = install(
            base, source, patch, true,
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
            std::printf("%s\n", trf("install failed: {1}", err).c_str());
            return 1;
        }
        std::printf("%s\n", tr("installed"));
        const int variant = patch.set() ? patch.variant : source.variant;
        const Status now = installed(base);
        if (variant >= 0 && std::find(now.beside.begin(), now.beside.end(), variant) != now.beside.end())
        {
            const char *named = std::getenv("PS2X_SETTINGS");
            if (selectVariant(named && *named ? pathFromUtf8(named) : base / "settings.ini", variant))
                std::printf("%s\n", trf("the game plays {1} from now on", variantName(variant)).c_str());
        }
        return 0;
    }

    bool checkDisc(const fs::path &sourcePath, std::string *said)
    {
        Source source;
        std::string err;
        bool ok = false;
        try
        {
            ok = identify(sourcePath, &source, &err);
        }
        catch (const std::exception &thrown)
        {
            err = thrown.what();
        }
        *said = utf8(sourcePath) + ": ";
        if (!ok && looksLikePatch(sourcePath))
        {
            // A patch the game knows is said to be one, and what it makes.
            Patch patch;
            std::string why;
            if (!identifyPatch(sourcePath, &patch, &why))
            {
                *said += why;
                return false;
            }
            // TRANSLATORS: What --check says of a patch: "the patch that makes the undub v1.0a (Japanese voices) from
            // the US disc's image".
            *said += trf("the patch that makes {1} from the {2} disc's image", variantName(patch.variant), game().release);
            return true;
        }
        if (!ok)
        {
            *said += err;
            return false;
        }
        *said += discSaid(source, gigabytesOf(source.bytes, "%.2f").c_str());
        // The release where it is not the game alone: what to add.
        std::string needed;
        if (needsPatch(source, Patch(), &needed))
            *said += ". " + needed;
        return true;
    }

    int checkCli(const fs::path &sourcePath)
    {
        std::string said;
        const bool ok = checkDisc(sourcePath, &said);
        std::printf("%s\n", said.c_str());
        return ok ? 0 : 1;
    }

    int prepare(const fs::path &base, const std::vector<std::string> &arguments,
                const std::function<void(const std::string &)> &say)
    {
        const auto progressLine = [&](double fraction, const std::string &what)
        {
            char number[16];
            std::snprintf(number, sizeof(number), "%.3f", fraction < 0 ? 0.0 : fraction > 1 ? 1.0 : fraction);
            say(std::string("progress ") + number + " " + oneLine(what, 200));
        };
        const auto failed = [&](const std::string &why)
        {
            say(oneLine(why, 600));
            return 1;
        };
        progressLine(0, tr("Checking your files"));

        // The disc, by the name of the argument it comes in.
        const std::string named = "--game=";
        fs::path disc;
        for (const std::string &argument : arguments)
        {
            if (argument.compare(0, named.size(), named) == 0 && argument.size() > named.size())
                disc = pathFromUtf8(argument.substr(named.size()));
            else
                std::fprintf(stderr, "--prepare: %s is not an argument it takes; left out\n", argument.c_str());
        }

        try
        {
            const bool have = installed(base).ready();
            Source source;
            Patch patch;
            if (!disc.empty())
            {
                std::string err;
                if (!identify(disc, &source, &err))
                {
                    say("wrong-input game " + oneLine(err, 300));
                    return failed(utf8(disc.filename().empty() ? disc : disc.filename()) + ": " + err);
                }
                if (have) // what is installed already stays as it is
                {
                    std::fprintf(stderr, "--prepare: %s: %s is installed already\n", utf8(disc).c_str(), game().name);
                    source = Source();
                }
                // Where the release is not the game alone, with the patch the
                // player downloaded beside the image.
                if (needsPatch(source, patch, &err) &&
                    !(source.image && patchBeside(disc, &patch) && patchApplies(source, patch, &err)))
                {
                    say("wrong-input game " + oneLine(err, 300));
                    return failed(utf8(disc.filename().empty() ? disc : disc.filename()) + ": " + err);
                }
            }
            if (!source.set())
            {
                if (!have)
                    return failed(trf("The game is not installed yet: choose your {1} disc (an .iso, or the folder holding "
                                      "the disc's files).",
                                      gameName()));
                progressLine(1, tr("Already installed"));
                return 0;
            }

            const uint64_t space = freeBytes(base);
            if (space != 0 && source.bytes > space)
            {
                return failed(trf("Not enough free space: the install needs {1} GB and the drive has {2} GB.",
                                  gigabytesOf(source.bytes, "%.1f"), gigabytesOf(space, "%.1f")));
            }
            // A line each time the step changes or it gets half a percent further.
            double shown = -1;
            std::string step, err;
            const auto progress = [&](uint64_t done, uint64_t total, const std::string &what)
            {
                const double fraction = total != 0 ? static_cast<double>(done) / static_cast<double>(total) : 1.0;
                if (what != step || fraction - shown >= 0.005)
                {
                    step = what;
                    shown = fraction;
                    progressLine(fraction, what);
                }
                return true;
            };
            const bool ok = patch.set() ? install(base, source, patch, false, progress, &err)
                                        : install(base, source, progress, &err);
            if (!ok)
                return failed(trf("The install failed: {1}", err));
            if (!installed(base).ready())
                return failed(tr("The install finished, but the game is not ready to play."));
        }
        catch (const std::exception &thrown)
        {
            return failed(trf("The install failed: {1}", thrown.what()));
        }
        progressLine(1, tr("Installed"));
        return 0;
    }

    int prepareCli(const fs::path &base, const std::vector<std::string> &arguments)
    {
        // Every line at once: a launcher reads them through a pipe.
        return prepare(base, arguments, [](const std::string &line)
                       {
                           std::printf("%s\n", line.c_str());
                           std::fflush(stdout);
                       });
    }
}
