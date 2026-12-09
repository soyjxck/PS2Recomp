// The commands that bring saves in and take them out (ps2x_launcher.h):
//   --import-saves <file or folder> [--card=2] [--replace] [--all]
//   --export-save <name> <file.psu> [--card=2]
//   --list-saves [<file or folder>] [--card=2]
// The installed game's cards are the folders beside its executable, mc0
// and mc1 (the runtime's MemoryCard.cpp).
#include "saves/saves.h"
#include "game.h"
#include "install/install.h"
#include "runtime/ps2_lang.h"

#include <cstdio>
#include <string>
#include <vector>

namespace ps2x::launcher
{
    namespace
    {
        struct Options
        {
            std::vector<std::string> plain; // what is not an option, in order
            int card = 1;
            bool replace = false, all = false, bad = false;
        };

        Options options(const std::vector<std::string> &arguments)
        {
            Options o;
            for (const std::string &argument : arguments)
            {
                if (argument == "--card=1" || argument == "--card=2")
                    o.card = argument.back() - '0';
                else if (argument == "--replace")
                    o.replace = true;
                else if (argument == "--all")
                    o.all = true;
                else if (argument.rfind("--", 0) == 0)
                {
                    std::fprintf(stderr, "%s\n", trf("{1} is not an option this command takes", argument).c_str());
                    o.bad = true;
                }
                else
                    o.plain.push_back(argument);
            }
            return o;
        }

        fs::path cardFolder(const fs::path &base, int card)
        {
            return base / pathFromUtf8(bootPath()).parent_path() / (card == 2 ? "mc1" : "mc0");
        }

        std::vector<std::string> gamePrefixes()
        {
            std::vector<std::string> out;
            for (const char *prefix : game().saveFolders)
                out.emplace_back(prefix);
            return out;
        }

        size_t bytesOf(const saves::Save &save)
        {
            size_t total = 0;
            for (const saves::File &file : save.files)
                total += file.data.size();
            return total;
        }

        void list(const std::vector<saves::Save> &found)
        {
            const std::vector<std::string> prefixes = gamePrefixes();
            for (const saves::Save &save : found)
            {
                const bool ours = !prefixes.empty() && saves::matches(save.name, prefixes);
                std::printf("  %-32s %s%s\n", save.name.c_str(),
                            trnf(save.files.size(), "{1} KB in {2} file", "{1} KB in {2} files", (bytesOf(save) + 1023) / 1024,
                                 save.files.size())
                                .c_str(),
                            ours ? fill(" ({1})", {gameName()}).c_str() : "");
            }
        }

        // The saves of a card folder, each read as a folder.
        saves::Found onCard(const fs::path &card)
        {
            std::error_code ec;
            if (!fs::is_directory(card, ec))
                return {};
            return saves::read(card);
        }
    }

    int importSavesCli(const fs::path &base, const std::vector<std::string> &arguments)
    {
        const Options o = options(arguments);
        if (o.bad || o.plain.size() != 1)
            return 2;
        const fs::path from = pathFromUtf8(o.plain[0]);
        const saves::Found found = saves::read(from);
        if (!found.error.empty())
        {
            std::printf("%s\n", trf("No saves taken from {1}: {2}", utf8(from), found.error).c_str());
            return 1;
        }
        const std::vector<std::string> prefixes = o.all ? std::vector<std::string>() : gamePrefixes();
        const fs::path card = cardFolder(base, o.card);
        int taken = 0, failed = 0, kept = 0, others = 0;
        for (const saves::Save &save : found.saves)
        {
            if (!saves::matches(save.name, prefixes))
            {
                ++others;
                continue;
            }
            std::string error;
            switch (saves::put(save, card, o.replace, &error))
            {
            case saves::Put::Added:
                std::printf("%s\n", trf("{1}: added", save.name).c_str());
                ++taken;
                break;
            case saves::Put::Replaced:
                std::printf("%s\n", trf("{1}: replaced", save.name).c_str());
                ++taken;
                break;
            case saves::Put::Kept:
                std::printf("%s\n", trf("{1}: on the card already, left as it is (--replace replaces it)", save.name).c_str());
                ++kept;
                break;
            case saves::Put::Failed:
                std::printf("%s\n", trf("{1}: not added: {2}", save.name, error).c_str());
                ++failed;
                break;
            }
        }
        if (others != 0)
            std::printf("%s\n", trnf(static_cast<uint64_t>(others), "{1} save of another game left out (--all takes every save)",
                                     "{1} saves of other games left out (--all takes every save)", others)
                                     .c_str());
        if (taken + kept + failed == 0)
        {
            std::printf("%s\n", trf("No saves of {1} in {2} ({3})", gameName(), utf8(from), found.kind).c_str());
            return 1;
        }
        std::printf("%s\n", trf("Memory card {1}: {2}", o.card, utf8(card)).c_str());
        return failed != 0 ? 1 : 0;
    }

    int exportSaveCli(const fs::path &base, const std::vector<std::string> &arguments)
    {
        const Options o = options(arguments);
        if (o.bad || o.all || o.replace || o.plain.size() != 2)
            return 2;
        const fs::path folder = cardFolder(base, o.card) / pathFromUtf8(o.plain[0]);
        const fs::path to = pathFromUtf8(o.plain[1]);
        std::error_code ec;
        if (!saves::validName(o.plain[0]) || !fs::is_directory(folder, ec))
        {
            std::printf("%s\n", trf("No save named {1} on memory card {2}", o.plain[0], o.card).c_str());
            return 1;
        }
        saves::Save save;
        std::string error;
        if (!saves::readFolder(folder, &save, &error) || !saves::writePsu(save, to, &error))
        {
            std::printf("%s\n", trf("{1} not written: {2}", utf8(to), error).c_str());
            return 1;
        }
        std::printf("%s\n", trnf(save.files.size(), "{1} written: {2}, {3} file", "{1} written: {2}, {3} files", utf8(to),
                                 save.name, save.files.size())
                                .c_str());
        return 0;
    }

    int listSavesCli(const fs::path &base, const std::vector<std::string> &arguments)
    {
        const Options o = options(arguments);
        if (o.bad || o.all || o.replace || o.plain.size() > 1)
            return 2;
        if (o.plain.size() == 1)
        {
            const fs::path from = pathFromUtf8(o.plain[0]);
            const saves::Found found = saves::read(from);
            if (!found.error.empty())
            {
                std::printf("%s: %s\n", utf8(from).c_str(), found.error.c_str());
                return 1;
            }
            std::printf("%s: %s\n", utf8(from).c_str(), found.kind.c_str());
            list(found.saves);
            return 0;
        }
        for (int card = 1; card <= 2; ++card)
        {
            const fs::path folder = cardFolder(base, card);
            const saves::Found found = onCard(folder);
            std::printf("%s\n", trf("Memory card {1}: {2}", card, utf8(folder)).c_str());
            if (!found.error.empty())
                std::printf("  %s\n", found.error.c_str());
            else if (found.saves.empty())
                std::printf("  %s\n", tr("no saves"));
            list(found.saves);
        }
        return 0;
    }
}
