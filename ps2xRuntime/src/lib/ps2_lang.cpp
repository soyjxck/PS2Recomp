// The text in the player's language: see runtime/ps2_lang.h.
#include "runtime/ps2_lang.h"
#include "runtime/ps2_settings.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <system_error>
#include <unordered_map>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#endif

namespace
{
    namespace fs = std::filesystem;

    // ---- a language's plural rule -----------------------------------------

    // gettext's Plural-Forms expression (C's integer operators over n),
    // worked out as it is read. Both sides of a ?: are worked out, so a
    // division by zero is 0 and not a fault. `bad` is set by anything it
    // cannot read.
    struct PluralRule
    {
        const char *at;
        uint64_t n;
        bool bad = false;
        int depth = 0;

        void spaces()
        {
            while (*at == ' ' || *at == '\t')
                ++at;
        }

        bool take(const char *token)
        {
            spaces();
            const size_t length = std::strlen(token);
            if (std::strncmp(at, token, length) != 0)
                return false;
            at += length;
            return true;
        }

        uint64_t primary()
        {
            spaces();
            if (*at == '(')
            {
                ++at;
                const uint64_t value = choice();
                if (!take(")"))
                    bad = true;
                return value;
            }
            if (*at == 'n')
            {
                ++at;
                return n;
            }
            if (*at == '!' && at[1] != '=')
            {
                ++at;
                return primary() == 0 ? 1u : 0u;
            }
            if (*at < '0' || *at > '9')
            {
                bad = true;
                return 0;
            }
            uint64_t value = 0;
            while (*at >= '0' && *at <= '9')
                value = value * 10 + static_cast<uint64_t>(*at++ - '0');
            return value;
        }

        uint64_t product()
        {
            uint64_t value = primary();
            for (;;)
            {
                if (take("*"))
                    value *= primary();
                else if (take("/"))
                {
                    const uint64_t by = primary();
                    value = by ? value / by : 0;
                }
                else if (take("%"))
                {
                    const uint64_t by = primary();
                    value = by ? value % by : 0;
                }
                else
                    return value;
            }
        }

        uint64_t sum()
        {
            uint64_t value = product();
            for (;;)
            {
                if (take("+"))
                    value += product();
                else if (take("-"))
                    value -= product();
                else
                    return value;
            }
        }

        uint64_t ordered()
        {
            uint64_t value = sum();
            for (;;)
            {
                if (take("<="))
                    value = value <= sum();
                else if (take(">="))
                    value = value >= sum();
                else if (take("<"))
                    value = value < sum();
                else if (take(">"))
                    value = value > sum();
                else
                    return value;
            }
        }

        uint64_t equal()
        {
            uint64_t value = ordered();
            for (;;)
            {
                if (take("=="))
                    value = value == ordered();
                else if (take("!="))
                    value = value != ordered();
                else
                    return value;
            }
        }

        uint64_t both()
        {
            uint64_t value = equal();
            while (take("&&"))
            {
                const uint64_t other = equal();
                value = value && other;
            }
            return value;
        }

        uint64_t either()
        {
            uint64_t value = both();
            while (take("||"))
            {
                const uint64_t other = both();
                value = value || other;
            }
            return value;
        }

        uint64_t choice()
        {
            if (++depth > 64) // nothing a real rule comes near
            {
                bad = true;
                return 0;
            }
            const uint64_t condition = either();
            uint64_t value = condition;
            if (take("?"))
            {
                const uint64_t yes = choice();
                if (!take(":"))
                    bad = true;
                const uint64_t no = choice();
                value = condition ? yes : no;
            }
            --depth;
            return value;
        }
    };

    // ---- a catalogue --------------------------------------------------------

    struct TextHash
    {
        using is_transparent = void;
        size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
    };

    // A language as read: what its files have, the first read of two that
    // have the same sentence.
    struct Catalogue
    {
        std::string code, name;
        struct Entry
        {
            std::string context;
            std::vector<std::string> forms; // one, or the plural forms in the rule's order
        };
        std::unordered_map<std::string, std::vector<Entry>, TextHash, std::equal_to<>> entries; // by the English
        std::string plural = "n != 1";
        unsigned plurals = 2;
        bool ruled = false; // a file has given its rule
        bool named = false; // a file has given the language its own name: it is one to offer

        const Entry *find(const char *context, const char *english) const
        {
            const auto found = entries.find(std::string_view(english));
            if (found == entries.end())
                return nullptr;
            const std::string_view wanted = context ? context : "";
            for (const Entry &entry : found->second)
                if (entry.context == wanted)
                    return &entry;
            return nullptr;
        }

        unsigned formOf(uint64_t count) const
        {
            PluralRule rule{plural.c_str(), count};
            const uint64_t form = rule.choice();
            rule.spaces();
            if (rule.bad || *rule.at)
                return count != 1 ? 1u : 0u;
            return static_cast<unsigned>(std::min<uint64_t>(form, plurals ? plurals - 1u : 0u));
        }
    };

    // A .po file's quoted string in `line` ("..." with C's escapes), added to *out.
    void quoted(std::string_view line, std::string *out)
    {
        const size_t open = line.find('"');
        if (open == std::string_view::npos)
            return;
        for (size_t i = open + 1; i < line.size() && line[i] != '"'; ++i)
        {
            if (line[i] != '\\' || i + 1 >= line.size())
            {
                *out += line[i];
                continue;
            }
            const char c = line[++i];
            *out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
        }
    }

    // The header's "Plural-Forms: nplurals=3; plural=(...);".
    void pluralRule(const std::string &header, Catalogue *catalogue)
    {
        const size_t at = header.find("Plural-Forms:");
        if (at == std::string::npos)
            return;
        const size_t end = header.find('\n', at);
        const std::string line = header.substr(at, end == std::string::npos ? end : end - at);
        const size_t count = line.find("nplurals="), rule = line.find("plural=");
        if (count == std::string::npos || rule == std::string::npos)
            return;
        const int forms = std::atoi(line.c_str() + count + 9);
        std::string expression = line.substr(rule + 7);
        if (const size_t semicolon = expression.find(';'); semicolon != std::string::npos)
            expression.resize(semicolon);
        PluralRule probe{expression.c_str(), 1};
        probe.choice();
        probe.spaces();
        if (forms < 1 || forms > 8 || probe.bad || *probe.at)
            return; // not a rule: English's stays
        catalogue->plurals = static_cast<unsigned>(forms);
        catalogue->plural = expression;
        catalogue->ruled = true;
    }

    // A gettext catalogue's text read into *catalogue: msgctxt, msgid,
    // msgid_plural, msgstr and msgstr[n], with the lines that carry them on.
    // An entry marked fuzzy, or without a translation, is left out (English
    // shows), and so is one the catalogue already has from another file.
    void parse(std::string_view text, Catalogue *catalogue)
    {
        if (text.substr(0, 3) == "\xEF\xBB\xBF")
            text.remove_prefix(3);
        struct
        {
            std::string context, id, plural;
            std::vector<std::string> forms;
            bool fuzzy = false, hasId = false, hasForms = false;
        } entry;
        std::string *field = nullptr;
        const auto flush = [&]
        {
            if (entry.hasId && entry.hasForms)
            {
                if (entry.id.empty())
                {
                    if (!entry.forms.empty() && !catalogue->ruled)
                        pluralRule(entry.forms[0], catalogue);
                }
                else if (!entry.fuzzy && !entry.forms.empty() && !entry.forms[0].empty())
                {
                    auto &list = catalogue->entries[entry.id];
                    bool known = false;
                    for (const Catalogue::Entry &other : list)
                        known = known || other.context == entry.context;
                    if (!known)
                        list.push_back({entry.context, entry.forms});
                }
            }
            entry = {};
            field = nullptr;
        };
        for (size_t at = 0; at <= text.size();)
        {
            size_t end = text.find('\n', at);
            if (end == std::string_view::npos)
                end = text.size();
            std::string_view line = text.substr(at, end - at);
            at = end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.remove_suffix(1);
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
                line.remove_prefix(1);
            if (line.empty())
            {
                flush();
                continue;
            }
            if (line[0] == '#')
            {
                if (line.substr(0, 2) == "#~")
                    continue; // an entry no longer in the source
                if (entry.hasForms)
                    flush(); // the next entry's comments
                if (line.substr(0, 2) == "#," && line.find("fuzzy") != std::string_view::npos)
                    entry.fuzzy = true;
                continue;
            }
            if (line[0] == '"')
            {
                if (field)
                    quoted(line, field);
                continue;
            }
            const auto starts = [&](std::string_view word) { return line.substr(0, word.size()) == word; };
            if (starts("msgctxt"))
            {
                if (entry.hasId)
                    flush();
                field = &entry.context;
            }
            else if (starts("msgid_plural"))
                field = &entry.plural;
            else if (starts("msgid"))
            {
                if (entry.hasId)
                    flush();
                entry.hasId = true;
                field = &entry.id;
            }
            else if (starts("msgstr"))
            {
                size_t form = 0;
                if (line.size() > 7 && line[6] == '[')
                    form = static_cast<size_t>(std::atoi(std::string(line.substr(7, 2)).c_str()));
                form = std::min<size_t>(form, 7);
                if (entry.forms.size() <= form)
                    entry.forms.resize(form + 1);
                entry.hasForms = true;
                field = &entry.forms[form];
            }
            else
            {
                field = nullptr;
                continue;
            }
            quoted(line, field);
        }
        flush();
    }

    // ---- the languages there are --------------------------------------------

    std::mutex g_mutex; // what is below
    std::map<std::string, std::unique_ptr<Catalogue>> g_read; // by code, lowered; each read once, never freed
    std::string g_code = "en";
    std::atomic<const Catalogue *> g_inUse{nullptr}; // none: English
    std::atomic<bool> g_settled{false};              // the language has been chosen, by the setting or by a call
    std::atomic<bool> g_logs{false};                 // PS2X_UI_LANGUAGE_LOG=1

    std::string lowered(std::string text)
    {
        for (char &c : text)
            c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c == '_' ? '-' : c;
        return text;
    }

    // "ru_RU.UTF-8", "ru-RU" or "ru" as "ru-ru" or "ru".
    std::string tagOf(std::string text)
    {
        if (const size_t cut = text.find_first_of(".@"); cut != std::string::npos)
            text.resize(cut);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
            text.pop_back();
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
            text.erase(text.begin());
        return lowered(text);
    }

    std::string languageOf(const std::string &tag)
    {
        return tag.substr(0, tag.find('-'));
    }

    std::string utf8(const fs::path &path)
    {
        const auto text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    // The folder the program's own file is in; empty where that cannot be told.
    fs::path programFolder()
    {
        std::error_code failed;
#if defined(_WIN32)
        std::vector<wchar_t> buffer(32768);
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length != 0 && length < buffer.size())
            return fs::path(std::wstring(buffer.data(), length)).parent_path();
#elif defined(__APPLE__)
        uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        std::vector<char> buffer(size + 1u, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) == 0)
        {
            const fs::path resolved = fs::canonical(fs::path(buffer.data()), failed);
            return (failed ? fs::path(buffer.data()) : resolved).parent_path();
        }
#elif defined(__linux__)
        const fs::path self = fs::read_symlink("/proc/self/exe", failed);
        if (!failed)
            return self.parent_path();
#endif
        return {};
    }

    // The folders catalogues are looked for in: see runtime/ps2_lang.h.
    std::vector<fs::path> folders()
    {
        std::vector<fs::path> list;
#if defined(_WIN32)
        if (const wchar_t *named = _wgetenv(L"PS2X_LANG_DIR"); named && *named)
        {
            const std::wstring all(named);
            for (size_t at = 0; at <= all.size();)
            {
                const size_t end = std::min(all.find(L';', at), all.size());
                if (end > at)
                    list.emplace_back(all.substr(at, end - at));
                at = end + 1;
            }
            return list;
        }
#else
        if (const char *named = std::getenv("PS2X_LANG_DIR"); named && *named)
        {
            const std::string all(named);
            for (size_t at = 0; at <= all.size();)
            {
                const size_t end = std::min(all.find(':', at), all.size());
                if (end > at)
                    list.emplace_back(all.substr(at, end - at));
                at = end + 1;
            }
            return list;
        }
#endif
        static const fs::path program = programFolder();
        if (!program.empty())
            list.push_back(program / "lang");
        // The same folder twice, where the game is started from beside its
        // program, is read once.
        std::error_code failed;
        const fs::path here = fs::path("lang");
        if (program.empty() || !fs::equivalent(program / "lang", here, failed))
            list.push_back(here);
        return list;
    }

    // Every catalogue there is to read, in the order they are read: the
    // code as its file is named, and the file.
    std::vector<std::pair<std::string, fs::path>> catalogueFiles()
    {
        std::vector<std::pair<std::string, fs::path>> files;
        const auto filesIn = [&files](const fs::path &folder)
        {
            std::vector<std::pair<std::string, fs::path>> found;
            std::error_code failed;
            for (fs::directory_iterator it(folder, failed), end; !failed && it != end; it.increment(failed))
                if (lowered(utf8(it->path().extension())) == ".po" && !it->is_directory(failed))
                    found.emplace_back(utf8(it->path().stem()), it->path());
            std::sort(found.begin(), found.end());
            files.insert(files.end(), found.begin(), found.end());
        };
        for (const fs::path &folder : folders())
        {
            filesIn(folder);
            std::vector<fs::path> inside;
            std::error_code failed;
            for (fs::directory_iterator it(folder, failed), end; !failed && it != end; it.increment(failed))
                if (it->is_directory(failed))
                    inside.push_back(it->path());
            // By name, the runtime's own last: a game's wins over it.
            std::sort(inside.begin(), inside.end(), [](const fs::path &a, const fs::path &b)
                      {
                          const std::string x = lowered(utf8(a.filename())), y = lowered(utf8(b.filename()));
                          if ((x == "ps2x") != (y == "ps2x"))
                              return y == "ps2x";
                          return x < y;
                      });
            for (const fs::path &each : inside)
                filesIn(each);
        }
        return files;
    }

    bool readFile(const fs::path &path, std::string *text)
    {
#if defined(_WIN32)
        FILE *in = _wfopen(path.c_str(), L"rb");
#else
        FILE *in = std::fopen(path.c_str(), "rb");
#endif
        if (!in)
            return false;
        char buffer[65536];
        size_t got;
        while ((got = std::fread(buffer, 1, sizeof(buffer), in)) > 0 && text->size() < (8u << 20))
            text->append(buffer, got);
        std::fclose(in);
        return true;
    }

    // The codes there are catalogues for, as their files are named, each
    // once. English is the source's own: a file named for it is not read.
    std::vector<std::string> codesLocked()
    {
        std::vector<std::string> codes;
        for (const auto &[code, path] : catalogueFiles())
        {
            const std::string tag = lowered(code);
            if (languageOf(tag) == "en" || tag == "auto" || tag == "system")
                continue;
            bool known = false;
            for (const std::string &have : codes)
                known = known || lowered(have) == lowered(code);
            if (!known)
                codes.push_back(code);
        }
        std::sort(codes.begin(), codes.end());
        return codes;
    }

    // The language with exactly this code, read the first time it is asked
    // for from every file it has; nullptr if it has none.
    const Catalogue *readLocked(const std::string &code)
    {
        const std::string key = lowered(code);
        if (const auto found = g_read.find(key); found != g_read.end())
            return found->second.get();
        auto catalogue = std::make_unique<Catalogue>();
        catalogue->code = code;
        bool any = false;
        for (const auto &[named, path] : catalogueFiles())
        {
            std::string text;
            if (lowered(named) != key || !readFile(path, &text))
                continue;
            parse(text, catalogue.get());
            any = true;
        }
        if (!any)
            return nullptr;
        const Catalogue::Entry *own = catalogue->find("language", "English");
        catalogue->named = own && !own->forms[0].empty();
        catalogue->name = catalogue->named ? own->forms[0] : code;
        return (g_read[key] = std::move(catalogue)).get();
    }

    // The language for a tag: its own, else its language's ("ru-ru": "ru").
    const Catalogue *findLocked(const std::string &tag)
    {
        const std::vector<std::string> codes = codesLocked();
        for (const std::string &wanted : {tag, languageOf(tag)})
            for (const std::string &code : codes)
                if (lowered(code) == wanted)
                    return readLocked(code);
        return nullptr;
    }

    void split(const char *list, char between, std::vector<std::string> *out)
    {
        for (const char *at = list; *at;)
        {
            const char *end = std::strchr(at, between);
            if (end != at)
                out->push_back(end ? std::string(at, end) : std::string(at));
            if (!end)
                break;
            at = end + 1;
        }
    }

    // The system's languages, the one preferred first.
    std::vector<std::string> systemLanguages()
    {
        std::vector<std::string> out;
        // Tests: as if the system's were these ("ru-RU:en-US").
        if (const char *stand = std::getenv("PS2X_UI_LANGUAGE_SYSTEM"); stand && *stand)
        {
            split(stand, ':', &out);
            return out;
        }
#if defined(_WIN32)
        ULONG count = 0, length = 0;
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &length) && length)
        {
            std::vector<wchar_t> buffer(length);
            if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &length))
                for (const wchar_t *name = buffer.data(); *name; name += std::wcslen(name) + 1)
                {
                    std::string tag;
                    for (const wchar_t *c = name; *c; ++c)
                        tag += static_cast<char>(*c < 128 ? *c : '?');
                    out.push_back(tag);
                }
        }
#elif defined(__APPLE__)
        if (CFArrayRef list = CFLocaleCopyPreferredLanguages())
        {
            for (CFIndex i = 0; i < CFArrayGetCount(list); ++i)
            {
                char tag[64];
                if (CFStringGetCString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(list, i)), tag, sizeof(tag),
                                       kCFStringEncodingUTF8))
                    out.push_back(tag);
            }
            CFRelease(list);
        }
#else
        if (const char *list = std::getenv("LANGUAGE"); list && *list) // a list, colons between
            split(list, ':', &out);
        for (const char *variable : {"LC_ALL", "LC_MESSAGES", "LANG"})
            if (const char *value = std::getenv(variable); value && *value)
            {
                out.push_back(value);
                break;
            }
#endif
        return out;
    }

    // `code` put into use; the code now in use.
    std::string useLocked(const std::string &code)
    {
        const std::string tag = tagOf(code);
        const Catalogue *catalogue = nullptr;
        if (tag.empty() || tag == "auto" || tag == "system")
        {
            for (const std::string &each : systemLanguages())
            {
                const std::string wanted = tagOf(each);
                // English before any language there is a translation for: English.
                if (languageOf(wanted) == "en")
                    break;
                // Only a language that is offered by name is taken unasked.
                if (const Catalogue *found = findLocked(wanted); found && found->named)
                {
                    catalogue = found;
                    break;
                }
            }
        }
        else if (languageOf(tag) != "en")
            catalogue = findLocked(tag);
        g_inUse.store(catalogue, std::memory_order_release);
        g_code = catalogue ? catalogue->code : "en";
        return g_code;
    }

    // The first time anything is asked for: the language the environment or
    // the settings file names, else the system's.
    void settle()
    {
        if (g_settled.load(std::memory_order_acquire))
            return;
        const char *asked = ps2x::setting("PS2X_UI_LANGUAGE", "launcher.language");
        const std::string code = asked ? asked : "";
        std::lock_guard lock(g_mutex);
        if (g_settled.load(std::memory_order_relaxed))
            return;
        if (const char *logs = std::getenv("PS2X_UI_LANGUAGE_LOG"))
            g_logs.store(*logs == '1', std::memory_order_relaxed);
        useLocked(code);
        g_settled.store(true, std::memory_order_release);
    }

    // A sentence the language in use has no line for, said once on stderr
    // (PS2X_UI_LANGUAGE_LOG=1).
    void missing(const char *english)
    {
        static std::mutex mutex;
        static std::unordered_map<std::string, bool> said;
        std::lock_guard lock(mutex);
        if (said.emplace(english, true).second)
            std::fprintf(stderr, "[lang] no translation: %s\n", english);
    }
}

// ---- the text ---------------------------------------------------------------

const char *ps2x::trc(const char *context, const char *english)
{
    if (!english || !*english)
        return english;
    settle();
    const Catalogue *catalogue = g_inUse.load(std::memory_order_acquire);
    if (!catalogue)
        return english;
    const Catalogue::Entry *entry = catalogue->find(context, english);
    if (!entry && g_logs.load(std::memory_order_relaxed))
        missing(english);
    return entry ? entry->forms[0].c_str() : english;
}

const char *ps2x::tr(const char *english)
{
    return trc(nullptr, english);
}

const char *ps2x::trn(uint64_t count, const char *one, const char *other)
{
    const char *english = count == 1 ? one : other;
    if (!one || !*one)
        return english;
    settle();
    const Catalogue *catalogue = g_inUse.load(std::memory_order_acquire);
    if (!catalogue)
        return english;
    const Catalogue::Entry *entry = catalogue->find(nullptr, one);
    if (!entry)
    {
        if (g_logs.load(std::memory_order_relaxed))
            missing(english);
        return english;
    }
    const unsigned form = catalogue->formOf(count);
    return form < entry->forms.size() && !entry->forms[form].empty() ? entry->forms[form].c_str() : english;
}

std::string ps2x::fill(std::string_view text, std::initializer_list<std::string> arguments)
{
    std::string out;
    out.reserve(text.size() + 32);
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '{')
        {
            out += text[i];
            continue;
        }
        if (i + 1 < text.size() && text[i + 1] == '{')
        {
            out += '{';
            ++i;
            continue;
        }
        size_t end = i + 1, number = 0;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9' && end - i < 4)
            number = number * 10 + static_cast<size_t>(text[end++] - '0');
        if (end > i + 1 && end < text.size() && text[end] == '}' && number >= 1 && number <= arguments.size())
        {
            out += *(arguments.begin() + (number - 1));
            i = end;
        }
        else
            out += text[i];
    }
    return out;
}

// ---- the language -----------------------------------------------------------

std::vector<ps2x::UiLanguage> ps2x::uiLanguages()
{
    std::lock_guard lock(g_mutex);
    std::vector<UiLanguage> out;
    for (const std::string &code : codesLocked())
        if (const Catalogue *catalogue = readLocked(code); catalogue && catalogue->named)
            out.push_back({code, catalogue->name});
    return out;
}

std::string ps2x::setUiLanguage(const std::string &code)
{
    std::lock_guard lock(g_mutex);
    if (!g_settled.load(std::memory_order_relaxed))
        if (const char *logs = std::getenv("PS2X_UI_LANGUAGE_LOG"))
            g_logs.store(*logs == '1', std::memory_order_relaxed);
    const std::string used = useLocked(code);
    g_settled.store(true, std::memory_order_release);
    return used;
}

std::string ps2x::uiLanguage()
{
    settle();
    std::lock_guard lock(g_mutex);
    return g_code;
}

bool ps2x::uiLanguageChosen()
{
    return ps2x::setting("PS2X_UI_LANGUAGE", "launcher.language") != nullptr;
}
