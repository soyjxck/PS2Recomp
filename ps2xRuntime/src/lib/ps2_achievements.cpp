#include "runtime/ps2_achievements.h"
#include "runtime/ps2_lang.h" // TR_NOOP
#include "runtime/ps2_settings.h"
#include "runtime/ps2_settings_menu.h"

// rcheevos' runtime, by its place in the tree: its other headers are beside
// this one, so no include folder is needed here (ps2_achievements_rcheevos.c
// is where its sources are compiled).
#include "../../third_party/rcheevos/include/rc_runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// Achievements (runtime/ps2_achievements.h): the list and the unlock file
// read and written, the rules checked with rcheevos, the pop-ups queued. The
// drawing is ps2_achievements_popup_ui.h, in the settings menu's UI source.

namespace
{
    using ps2x::achievements::Entry;
    using ps2x::achievements::List;

    constexpr uint32_t kMainMemory = 0x02000000u; // 32 MB, at their own addresses
    constexpr uint32_t kScratchpad = 0x00004000u; // 16 KB after them, as the rules number it
    constexpr double kVBlanksPerSecond = 59.94;   // as the test switches on the emulated clock count
    constexpr size_t kMostAtOnce = 3;             // rules that may fire in one vertical blank
    constexpr size_t kMostWaiting = 16;           // pop-ups that wait their turn
    constexpr float kIn = 0.35f, kHold = 5.6f, kOut = 0.40f; // a pop-up's seconds

    // ---- JSON, as much of it as the two files use --------------------------

    struct Json
    {
        enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
        bool truth = false;
        double number = 0.0;
        std::string text;
        std::vector<Json> items;                           // of an array
        std::vector<std::pair<std::string, Json>> members; // of an object, in the file's order

        const Json *find(const char *name) const
        {
            for (const auto &member : members)
                if (member.first == name)
                    return &member.second;
            return nullptr;
        }

        std::string string(const char *name) const
        {
            const Json *found = find(name);
            return found && found->kind == String ? found->text : std::string();
        }

        double numberOr(const char *name, double otherwise) const
        {
            const Json *found = find(name);
            return found && found->kind == Number ? found->number : otherwise;
        }
    };

    struct JsonReader
    {
        const std::string &text;
        size_t at = 0;
        std::string error;

        void skip()
        {
            while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' || text[at] == '\r'))
                ++at;
        }

        bool fail(const char *what)
        {
            if (error.empty())
                error = std::string(what) + " at byte " + std::to_string(at);
            return false;
        }

        static void utf8(std::string &out, uint32_t code)
        {
            if (code < 0x80u)
                out += static_cast<char>(code);
            else if (code < 0x800u)
            {
                out += static_cast<char>(0xC0u | (code >> 6));
                out += static_cast<char>(0x80u | (code & 0x3Fu));
            }
            else if (code < 0x10000u)
            {
                out += static_cast<char>(0xE0u | (code >> 12));
                out += static_cast<char>(0x80u | ((code >> 6) & 0x3Fu));
                out += static_cast<char>(0x80u | (code & 0x3Fu));
            }
            else
            {
                out += static_cast<char>(0xF0u | (code >> 18));
                out += static_cast<char>(0x80u | ((code >> 12) & 0x3Fu));
                out += static_cast<char>(0x80u | ((code >> 6) & 0x3Fu));
                out += static_cast<char>(0x80u | (code & 0x3Fu));
            }
        }

        bool hex4(uint32_t &code)
        {
            if (at + 4 > text.size())
                return fail("a short \\u escape");
            code = 0;
            for (int n = 0; n < 4; ++n)
            {
                const char c = text[at++];
                code <<= 4;
                if (c >= '0' && c <= '9')
                    code |= static_cast<uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f')
                    code |= static_cast<uint32_t>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    code |= static_cast<uint32_t>(c - 'A' + 10);
                else
                    return fail("a bad \\u escape");
            }
            return true;
        }

        bool string(std::string &out)
        {
            ++at; // the opening quote
            while (at < text.size())
            {
                const char c = text[at++];
                if (c == '"')
                    return true;
                if (c != '\\')
                {
                    out += c;
                    continue;
                }
                if (at >= text.size())
                    break;
                const char escaped = text[at++];
                switch (escaped)
                {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u':
                {
                    uint32_t code = 0;
                    if (!hex4(code))
                        return false;
                    // Two of them for a character past the first 65,536.
                    if (code >= 0xD800u && code < 0xDC00u && at + 1 < text.size() && text[at] == '\\' && text[at + 1] == 'u')
                    {
                        at += 2;
                        uint32_t low = 0;
                        if (!hex4(low))
                            return false;
                        code = 0x10000u + ((code - 0xD800u) << 10) + ((low - 0xDC00u) & 0x3FFu);
                    }
                    utf8(out, code);
                    break;
                }
                default: out += escaped; break; // the quote, the two slashes
                }
            }
            return fail("a string without its end");
        }

        bool value(Json &out, int depth)
        {
            if (depth > 32)
                return fail("too deep");
            skip();
            if (at >= text.size())
                return fail("the text ends early");
            const char c = text[at];
            if (c == '{')
            {
                out.kind = Json::Object;
                ++at;
                skip();
                if (at < text.size() && text[at] == '}')
                    return ++at, true;
                for (;;)
                {
                    skip();
                    if (at >= text.size() || text[at] != '"')
                        return fail("a name was expected");
                    std::string name;
                    if (!string(name))
                        return false;
                    skip();
                    if (at >= text.size() || text[at] != ':')
                        return fail("a colon was expected");
                    ++at;
                    out.members.emplace_back(std::move(name), Json());
                    if (!value(out.members.back().second, depth + 1))
                        return false;
                    skip();
                    if (at < text.size() && text[at] == ',')
                    {
                        ++at;
                        continue;
                    }
                    if (at < text.size() && text[at] == '}')
                        return ++at, true;
                    return fail("a comma or a closing brace was expected");
                }
            }
            if (c == '[')
            {
                out.kind = Json::Array;
                ++at;
                skip();
                if (at < text.size() && text[at] == ']')
                    return ++at, true;
                for (;;)
                {
                    out.items.emplace_back();
                    if (!value(out.items.back(), depth + 1))
                        return false;
                    skip();
                    if (at < text.size() && text[at] == ',')
                    {
                        ++at;
                        continue;
                    }
                    if (at < text.size() && text[at] == ']')
                        return ++at, true;
                    return fail("a comma or a closing bracket was expected");
                }
            }
            if (c == '"')
            {
                out.kind = Json::String;
                return string(out.text);
            }
            if (text.compare(at, 4, "true") == 0)
                return out.kind = Json::Bool, out.truth = true, at += 4, true;
            if (text.compare(at, 5, "false") == 0)
                return out.kind = Json::Bool, at += 5, true;
            if (text.compare(at, 4, "null") == 0)
                return at += 4, true;
            char *end = nullptr;
            out.number = std::strtod(text.c_str() + at, &end);
            if (end == text.c_str() + at)
                return fail("a value was expected");
            out.kind = Json::Number;
            at = static_cast<size_t>(end - text.c_str());
            return true;
        }
    };

    bool parseJson(const std::string &text, Json &out, std::string *error)
    {
        JsonReader reader{text};
        // A file saved by an editor that marks it as UTF-8.
        if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
            reader.at = 3;
        if (reader.value(out, 0))
            return true;
        if (error)
            *error = reader.error;
        return false;
    }

    std::string quoted(const std::string &text)
    {
        std::string out = "\"";
        for (const char c : text)
        {
            if (c == '"' || c == '\\')
                out += '\\', out += c;
            else if (c == '\n')
                out += "\\n";
            else if (static_cast<unsigned char>(c) < 0x20u)
            {
                char escape[8];
                std::snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += escape;
            }
            else
                out += c;
        }
        return out + "\"";
    }

    bool readFile(const std::string &path, std::string &text)
    {
        FILE *in = std::fopen(path.c_str(), "rb");
        if (!in)
            return false;
        char buffer[8192];
        size_t got;
        while ((got = std::fread(buffer, 1, sizeof(buffer), in)) > 0)
            text.append(buffer, got);
        std::fclose(in);
        return true;
    }

    bool switchedOn(const char *variable)
    {
        const char *value = std::getenv(variable);
        return value && *value && std::atof(value) != 0.0;
    }

    // ---- the unlock file ---------------------------------------------------

    // A line of it. Those of entries the list no longer has are kept as they
    // were read and written back: a later list may have them again.
    struct Unlock
    {
        uint32_t id = 0;
        std::string title;
        int points = 0;
        int64_t when = 0;
        std::string casual;
    };

    bool readUnlockFile(const std::string &file, std::vector<Unlock> &unlocks, bool *unreadable = nullptr)
    {
        std::string text;
        if (file.empty() || !readFile(file, text))
            return false;
        Json root;
        const Json *lines = nullptr;
        if (!parseJson(text, root, nullptr) || root.kind != Json::Object || !(lines = root.find("unlocked")) ||
            lines->kind != Json::Array)
        {
            if (unreadable)
                *unreadable = true;
            return false;
        }
        for (const Json &line : lines->items)
        {
            if (line.kind != Json::Object || line.numberOr("id", -1.0) < 0.0)
                continue;
            Unlock unlock;
            unlock.id = static_cast<uint32_t>(line.numberOr("id", 0.0));
            unlock.title = line.string("title");
            unlock.points = static_cast<int>(line.numberOr("points", 0.0));
            unlock.when = static_cast<int64_t>(line.numberOr("when", 0.0));
            // A reason, or plain true.
            if (const Json *casual = line.find("casual"))
                unlock.casual = casual->kind == Json::String ? casual->text
                                : casual->kind == Json::Bool && casual->truth ? std::string("yes") : std::string();
            const auto same = std::find_if(unlocks.begin(), unlocks.end(),
                                           [&unlock](const Unlock &other) { return other.id == unlock.id; });
            if (same == unlocks.end())
                unlocks.push_back(std::move(unlock));
        }
        return true;
    }

    std::string dateText(int64_t when)
    {
        const std::time_t time = static_cast<std::time_t>(when);
        std::tm parts{};
#if defined(_WIN32)
        localtime_s(&parts, &time);
#else
        localtime_r(&time, &parts);
#endif
        char text[32];
        std::snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                      parts.tm_hour, parts.tm_min);
        return text;
    }

    // Written beside the file and put in its place, so that a failure
    // half-way leaves the old one.
    bool writeUnlockFile(const std::string &file, const std::string &game, const std::vector<Unlock> &unlocks)
    {
        std::string text = "{\n \"what\": " + quoted("Achievements unlocked in " + game +
                                                     ". Keep this file to keep them; \"date\" is only for reading.") +
                           ",\n \"unlocked\": [";
        for (size_t n = 0; n < unlocks.size(); ++n)
        {
            const Unlock &unlock = unlocks[n];
            text += n ? ",\n  {" : "\n  {";
            text += "\"id\": " + std::to_string(unlock.id) + ", \"title\": " + quoted(unlock.title) +
                    ", \"points\": " + std::to_string(unlock.points) + ", \"when\": " + std::to_string(unlock.when) +
                    ", \"date\": " + quoted(unlock.when ? dateText(unlock.when) : std::string());
            if (!unlock.casual.empty())
                text += ", \"casual\": " + quoted(unlock.casual);
            text += "}";
        }
        text += "\n ]\n}\n";
        const std::string fresh = file + ".new";
        FILE *out = std::fopen(fresh.c_str(), "wb");
        if (!out)
            return false;
        bool good = std::fwrite(text.data(), 1, text.size(), out) == text.size();
        good = std::fclose(out) == 0 && good;
        std::error_code failed;
        if (good)
            std::filesystem::rename(fresh, file, failed);
        if (!good || failed)
        {
            std::filesystem::remove(fresh, failed);
            return false;
        }
        return true;
    }

    void applyUnlocks(const std::vector<Unlock> &unlocks, List &list)
    {
        for (Entry &entry : list.entries)
        {
            const auto found = std::find_if(unlocks.begin(), unlocks.end(),
                                            [&entry](const Unlock &unlock) { return unlock.id == entry.id; });
            entry.unlocked = found != unlocks.end();
            entry.when = entry.unlocked ? found->when : 0;
            entry.casual = entry.unlocked ? found->casual : std::string();
        }
    }

    // ---- the engine --------------------------------------------------------

    struct Preview
    {
        uint32_t id = 0;
        uint64_t tick = 0;
        bool casual = false; // shown as one unlocked with a cheat on
        bool shown = false;
    };

    struct Engine
    {
        // Set by start() before anything else is called, and then left alone.
        bool started = false;
        std::string file;        // the unlock file; "" for none
        bool fileUnreadable = false;
        std::vector<Preview> previews;
        ps2x::achievements::Reporter reporter;

        // The thread that runs the game.
        rc_runtime_t runtime{};
        const uint8_t *rdram = nullptr, *scratchpad = nullptr;
        uint64_t tick = 0;
        std::vector<uint32_t> fired;  // in the vertical blank being checked
        std::vector<uint32_t> broken; // rules that read memory the console does not have

        // Any thread.
        std::atomic<bool> held{false};       // a save is going into memory
        std::atomic<bool> startOver{false};  // the rules are to start over before the next check
        std::atomic<bool> toldLoad{false};   // the reporter is to hear of a load
        std::atomic<bool> casualSet{false};
        std::atomic<int> popups{-1};         // 1 on, 0 off, -1 until the setting has been read
        std::atomic<bool> due{false};        // a pop-up is showing or waiting

        std::mutex mutex; // what follows
        List list;
        std::vector<Unlock> unlocks;
        std::string casual;
        bool casualTold = false;
        std::deque<ps2x::achievements::Popup> waiting;

        // The thread with the window.
        bool showing = false;
        ps2x::achievements::Popup shown;
        double clock = 0.0, shownAt = 0.0;
        std::chrono::steady_clock::time_point last{};
    };

    Engine &engine()
    {
        static Engine instance;
        return instance;
    }

    double seconds(const Engine &all)
    {
        return static_cast<double>(all.tick) / kVBlanksPerSecond;
    }

    // What rcheevos reads memory through: the bytes, or 0 for an address the
    // console does not have, which breaks the rule that asked.
    uint32_t RC_CCONV peek(uint32_t address, uint8_t *buffer, uint32_t count, void *)
    {
        const Engine &all = engine();
        if (address < kMainMemory && count <= kMainMemory - address && all.rdram)
        {
            std::memcpy(buffer, all.rdram + address, count);
            return count;
        }
        if (address >= kMainMemory && address - kMainMemory < kScratchpad && count <= kScratchpad - (address - kMainMemory) &&
            all.scratchpad)
        {
            std::memcpy(buffer, all.scratchpad + (address - kMainMemory), count);
            return count;
        }
        return 0;
    }

    void RC_CCONV onEvent(const rc_runtime_event_t *event)
    {
        Engine &all = engine();
        if (event->type == RC_RUNTIME_EVENT_ACHIEVEMENT_TRIGGERED)
            all.fired.push_back(event->id);
        else if (event->type == RC_RUNTIME_EVENT_ACHIEVEMENT_DISABLED)
            all.broken.push_back(event->id);
    }

    bool popupsOn(Engine &all)
    {
        int on = all.popups.load(std::memory_order_relaxed);
        if (on < 0)
        {
            on = ps2x::settingOn("PS2X_ACHIEVEMENT_POPUPS", "achievements.popups", true) ? 1 : 0;
            all.popups.store(on, std::memory_order_relaxed);
        }
        return on != 0;
    }

    // With the mutex held.
    void queuePopup(Engine &all, const Entry &entry, bool casual)
    {
        ps2x::achievements::Popup popup;
        popup.title = entry.title;
        popup.description = entry.description;
        popup.points = entry.points;
        popup.casual = casual;
        all.waiting.push_back(std::move(popup));
        while (all.waiting.size() > kMostWaiting)
            all.waiting.pop_front();
        all.due.store(true, std::memory_order_release);
    }

    // A rule has fired: the entry is unlocked, or earned again as a plain
    // one where it was a casual one and this run is not.
    void unlock(Engine &all, uint32_t id)
    {
        bool tell = false, keep = false;
        {
            std::lock_guard lock(all.mutex);
            const auto entry = std::find_if(all.list.entries.begin(), all.list.entries.end(),
                                            [id](const Entry &other) { return other.id == id; });
            if (entry == all.list.entries.end())
                return;
            const bool casual = !all.casual.empty();
            if (entry->unlocked && (entry->casual.empty() || casual))
                return; // had already, and no better now
            const bool again = entry->unlocked;
            entry->unlocked = true;
            entry->when = static_cast<int64_t>(std::time(nullptr));
            entry->casual = all.casual;
            auto line = std::find_if(all.unlocks.begin(), all.unlocks.end(),
                                     [id](const Unlock &other) { return other.id == id; });
            if (line == all.unlocks.end())
                line = all.unlocks.insert(all.unlocks.end(), Unlock{});
            line->id = id;
            line->title = entry->title;
            line->points = entry->points;
            line->when = entry->when;
            line->casual = entry->casual;
            std::fprintf(stderr, "[achievements] t=%.2fs unlocked %u \"%s\" (%d points)%s%s%s\n", seconds(all), id,
                         entry->title.c_str(), entry->points, casual ? ", casual: " : "", casual ? all.casual.c_str() : "",
                         again ? ", had as a casual one before" : "");
            const bool quiet = all.reporter.quiet && all.reporter.quiet();
            if (popupsOn(all) && !quiet)
                queuePopup(all, *entry, casual);
            keep = !all.file.empty();
            tell = true;
            if (keep && !writeUnlockFile(all.file, all.list.game, all.unlocks))
                std::fprintf(stderr, "[achievements] %s could not be written: the unlock lasts until the game is closed\n",
                             all.file.c_str());
        }
        if (tell && all.reporter.unlocked)
            all.reporter.unlocked(id);
    }

    // The rules of the entries that are on and not unlocked for good.
    size_t activateRules(Engine &all)
    {
        size_t rules = 0;
        for (const Entry &entry : all.list.entries)
        {
            if (!entry.enabled || (entry.unlocked && entry.casual.empty()))
                continue;
            const int result = rc_runtime_activate_achievement(&all.runtime, entry.id, entry.trigger.c_str(), nullptr, 0);
            if (result == RC_OK)
                ++rules;
            else
                std::fprintf(stderr, "[achievements] the rule of %u \"%s\" does not parse (%s): it is left out\n", entry.id,
                             entry.title.c_str(), rc_error_str(result));
        }
        return rules;
    }

    // PS2X_ACHIEVEMENT_PREVIEW=<id>[c][@<seconds>][,...]
    std::vector<Preview> previewsAsked()
    {
        std::vector<Preview> previews;
        const char *asked = std::getenv("PS2X_ACHIEVEMENT_PREVIEW");
        for (const char *at = asked; at && *at;)
        {
            char *end = nullptr;
            Preview preview;
            preview.id = static_cast<uint32_t>(std::strtoul(at, &end, 10));
            if (end == at)
                break;
            if (*end == 'c')
            {
                preview.casual = true;
                ++end;
            }
            if (*end == '@')
                preview.tick = static_cast<uint64_t>(std::strtod(end + 1, &end) * kVBlanksPerSecond);
            previews.push_back(preview);
            at = *end == ',' ? end + 1 : end;
            if (*end != ',')
                break;
        }
        return previews;
    }
}

// ---- for a launcher --------------------------------------------------------

std::string ps2x::achievements::listText(const char *shipped)
{
    if (const char *named = std::getenv("PS2X_ACHIEVEMENT_LIST"); named && *named)
    {
        std::string text;
        if (readFile(named, text))
            return text;
        std::fprintf(stderr, "[achievements] PS2X_ACHIEVEMENT_LIST: %s cannot be read\n", named);
        return {};
    }
    return shipped ? shipped : "";
}

bool ps2x::achievements::readList(const std::string &json, List &list, std::string *error)
{
    list = List();
    Json root;
    if (!parseJson(json, root, error))
        return false;
    const Json *entries = root.kind == Json::Object ? root.find("achievements") : nullptr;
    if (!entries || entries->kind != Json::Array)
    {
        if (error)
            *error = "no \"achievements\" in it";
        return false;
    }
    list.game = root.string("game");
    if (const Json *groups = root.find("groups"); groups && groups->kind == Json::Array)
        for (const Json &group : groups->items)
            if (group.kind == Json::Object)
                list.groups.push_back(Group{group.string("id"), group.string("title")});
    const bool all = switchedOn("PS2X_ACHIEVEMENTS_ALL");
    for (const Json &line : entries->items)
    {
        if (line.kind != Json::Object || line.numberOr("id", -1.0) < 0.0)
            continue;
        Entry entry;
        entry.id = static_cast<uint32_t>(line.numberOr("id", 0.0));
        entry.title = line.string("title");
        entry.description = line.string("description");
        entry.group = line.string("group");
        entry.type = line.string("type");
        entry.trigger = line.string("trigger");
        entry.points = static_cast<int>(line.numberOr("points", 0.0));
        entry.reason = line.string("reason");
        const Json *enabled = line.find("enabled");
        entry.enabled = all || !enabled || enabled->kind != Json::Bool || enabled->truth;
        const bool twice = std::any_of(list.entries.begin(), list.entries.end(),
                                       [&entry](const Entry &other) { return other.id == entry.id; });
        if (entry.trigger.empty() || twice)
            continue;
        // A heading nobody declared is one all the same, under its own name.
        if (!entry.group.empty() && std::none_of(list.groups.begin(), list.groups.end(), [&entry](const Group &group)
                                                 { return group.id == entry.group; }))
            list.groups.push_back(Group{entry.group, entry.group});
        list.entries.push_back(std::move(entry));
    }
    return true;
}

std::string ps2x::achievements::unlockFile()
{
    if (const char *named = std::getenv("PS2X_ACHIEVEMENTS_FILE"); named && *named)
        return named;
    const char *settings = std::getenv("PS2X_SETTINGS");
    if (!settings || !*settings)
        return "achievements.json";
    // A run on another settings file than the player's keeps its unlocks
    // beside that one; and nowhere when it is no file (the null device of a
    // test run: such a run must leave nothing of its own in a player's file).
    const std::filesystem::path path(settings);
    const std::string name = ps2x::settings_detail::lowered(path.stem().string());
    if (name == "nul" || name == "null")
        return {};
    return (path.parent_path() / "achievements.json").string();
}

bool ps2x::achievements::readUnlocks(const std::string &file, List &list)
{
    std::vector<Unlock> unlocks;
    const bool read = readUnlockFile(file, unlocks);
    applyUnlocks(unlocks, list);
    return read;
}

ps2x::achievements::Totals ps2x::achievements::totals(const List &list)
{
    Totals totals;
    for (const Entry &entry : list.entries)
    {
        if (!entry.enabled)
            continue;
        ++totals.entries;
        totals.points += entry.points;
        if (!entry.unlocked)
            continue;
        ++totals.unlocked;
        totals.unlockedPoints += entry.points;
        if (!entry.casual.empty())
            ++totals.casual;
    }
    return totals;
}

// ---- for a game --------------------------------------------------------------

bool ps2x::achievements::start(const char *listJson, const Identity &identity)
{
    Engine &all = engine();
    if (all.started)
        return true;
    const std::string text = listText(listJson);
    if (text.empty())
        return false;
    std::string error;
    if (!readList(text, all.list, &error))
    {
        std::fprintf(stderr, "[achievements] the list cannot be read (%s): no achievements in this run\n", error.c_str());
        return false;
    }
    all.file = unlockFile();
    readUnlockFile(all.file, all.unlocks, &all.fileUnreadable);
    if (all.fileUnreadable)
    {
        // Somebody's file all the same: it is kept under another name, and
        // a new one is begun.
        std::error_code failed;
        std::filesystem::rename(all.file, all.file + ".unreadable", failed);
        std::fprintf(stderr, "[achievements] %s is not an unlock file as this writes one: kept as %s.unreadable\n",
                     all.file.c_str(), all.file.c_str());
    }
    applyUnlocks(all.unlocks, all.list);
    rc_runtime_init(&all.runtime);
    const size_t rules = activateRules(all);
    const Totals have = totals(all.list);
    std::fprintf(stderr, "[achievements] %s: %zu rules checked, %d of %d entries unlocked before (%d of %d points), %zu listed%s%s\n",
                 all.list.game.c_str(), rules, have.unlocked, have.entries, have.unlockedPoints, have.points,
                 all.list.entries.size(), all.file.empty() ? "; unlocks are not kept in this run" : "; unlocks in ",
                 all.file.c_str());
    all.previews = previewsAsked();
    if (rules == 0 && all.previews.empty())
    {
        rc_runtime_destroy(&all.runtime);
        return false;
    }
    all.started = true;
    if (ps2xAchievementsConnectLauncher(identity) && all.reporter.unlockedEarlier)
        for (const Entry &entry : all.list.entries)
            if (entry.enabled && entry.unlocked)
                all.reporter.unlockedEarlier(entry.id);
    return true;
}

void ps2x::achievements::frame(const uint8_t *rdram, uint64_t tick, const uint8_t *scratchpad)
{
    Engine &all = engine();
    if (!all.started)
        return;
    all.tick = tick;
    for (Preview &preview : all.previews)
    {
        if (preview.shown || tick < preview.tick)
            continue;
        preview.shown = true;
        std::lock_guard lock(all.mutex);
        const auto entry = std::find_if(all.list.entries.begin(), all.list.entries.end(),
                                        [&preview](const Entry &other) { return other.id == preview.id; });
        if (entry == all.list.entries.end())
            std::fprintf(stderr, "[achievements] PS2X_ACHIEVEMENT_PREVIEW: the list has no %u\n", preview.id);
        else
        {
            std::fprintf(stderr, "[achievements] t=%.2fs (preview) %u \"%s\" (%d points)\n", seconds(all), entry->id,
                         entry->title.c_str(), entry->points);
            queuePopup(all, *entry, preview.casual);
        }
    }
    // What another launcher is told, on this thread whoever said it.
    if (all.toldLoad.exchange(false, std::memory_order_acq_rel) && all.reporter.saveLoaded)
        all.reporter.saveLoaded();
    if (all.casualSet.load(std::memory_order_acquire))
    {
        std::string reason;
        {
            std::lock_guard lock(all.mutex);
            if (!all.casualTold)
            {
                all.casualTold = true;
                reason = all.casual;
            }
        }
        if (!reason.empty() && all.reporter.casual)
            all.reporter.casual(reason.c_str());
    }
    if (all.reporter.frame)
        all.reporter.frame();

    if (all.held.load(std::memory_order_acquire))
        return;
    if (all.startOver.exchange(false, std::memory_order_acq_rel))
        rc_runtime_reset(&all.runtime);
    all.rdram = rdram;
    all.scratchpad = scratchpad;
    all.fired.clear();
    all.broken.clear();
    rc_runtime_do_frame(&all.runtime, &onEvent, &peek, nullptr, nullptr);
    for (const uint32_t id : all.broken)
        std::fprintf(stderr, "[achievements] the rule of %u reads memory the console does not have: it is left out\n", id);
    if (all.fired.empty())
        return;
    if (all.fired.size() > kMostAtOnce)
    {
        // No play does that: a save went into memory and nobody said so.
        std::fprintf(stderr, "[achievements] t=%.2fs %zu rules fired in one vertical blank: taken for a save loaded, "
                             "nothing is unlocked and the rules start over\n",
                     seconds(all), all.fired.size());
        rc_runtime_reset(&all.runtime);
        return;
    }
    for (const uint32_t id : all.fired)
    {
        unlock(all, id);
        // Checked no more, unless it may yet be earned as a plain one.
        bool done = true;
        {
            std::lock_guard lock(all.mutex);
            const auto entry = std::find_if(all.list.entries.begin(), all.list.entries.end(),
                                            [id](const Entry &other) { return other.id == id; });
            done = entry == all.list.entries.end() || entry->casual.empty();
        }
        if (done)
            rc_runtime_deactivate_achievement(&all.runtime, id);
    }
}

void ps2x::achievements::saveLoading()
{
    engine().held.store(true, std::memory_order_release);
}

void ps2x::achievements::saveLoaded(bool loaded)
{
    Engine &all = engine();
    if (loaded && all.started)
    {
        all.startOver.store(true, std::memory_order_release);
        all.toldLoad.store(true, std::memory_order_release);
        std::fprintf(stderr, "[achievements] t=%.2fs a save was loaded: the rules start over\n", seconds(all));
    }
    all.held.store(false, std::memory_order_release);
}

void ps2x::achievements::casual(const char *reason)
{
    Engine &all = engine();
    if (all.casualSet.load(std::memory_order_acquire))
        return;
    std::lock_guard lock(all.mutex);
    if (!all.casual.empty())
        return;
    all.casual = reason && *reason ? reason : "yes";
    all.casualSet.store(true, std::memory_order_release);
    if (all.started)
        std::fprintf(stderr, "[achievements] unlocks are casual ones from here on: %s\n", all.casual.c_str());
}

ps2x::achievements::List ps2x::achievements::listed()
{
    Engine &all = engine();
    std::lock_guard lock(all.mutex);
    return all.list;
}

void ps2x::achievements::setReporter(const Reporter &reporter)
{
    engine().reporter = reporter;
}

void ps2x::achievements::addSettingRow()
{
    ps2x::SettingRow row;
    // In English, as every line of the menu is added: marked for the
    // translators' list, and looked up where it is shown (runtime/ps2_lang.h).
    row.page = TR_NOOP("System");
    row.key = "achievements.popups";
    row.environment = "PS2X_ACHIEVEMENT_POPUPS";
    row.label = TR_NOOP("Achievement Pop-ups");
    row.description = TR_NOOP("A note in the top right corner when an achievement is unlocked. Off, achievements are "
                              "unlocked all the same, and the launcher lists them.");
    row.choices = {{"on", TR_NOOP("On")}, {"off", TR_NOOP("Off")}};
    row.apply = [](const std::string &value) { ps2x::achievements::setPopups(value != "off"); };
    ps2x::addSettingRow(std::move(row));
}

void ps2x::achievements::setPopups(bool on)
{
    engine().popups.store(on ? 1 : 0, std::memory_order_relaxed);
}

// ---- the pop-up ----------------------------------------------------------------

bool ps2x::achievements::popupDue()
{
    return engine().due.load(std::memory_order_acquire);
}

bool ps2x::achievements::popupFrame(Popup &popup)
{
    Engine &all = engine();
    if (!all.due.load(std::memory_order_acquire))
        return false;
    // Its own clock, in steps no longer than a quarter of a second: a frame
    // that took long (a load) does not skip the slide.
    const auto now = std::chrono::steady_clock::now();
    const double step = all.last == std::chrono::steady_clock::time_point{}
                            ? 0.0
                            : std::chrono::duration<double>(now - all.last).count();
    all.last = now;
    all.clock += std::clamp(step, 0.0, 0.25);
    if (!all.showing)
    {
        std::lock_guard lock(all.mutex);
        if (all.waiting.empty())
        {
            all.due.store(false, std::memory_order_release);
            return false;
        }
        all.shown = std::move(all.waiting.front());
        all.waiting.pop_front();
        all.showing = true;
        all.shownAt = all.clock;
    }
    const float t = static_cast<float>(all.clock - all.shownAt);
    const auto eased = [](float x)
    {
        x = std::clamp(x, 0.0f, 1.0f);
        return 1.0f - (1.0f - x) * (1.0f - x) * (1.0f - x);
    };
    float in = 1.0f;
    if (t < kIn)
        in = eased(t / kIn);
    else if (t > kIn + kHold)
        in = 1.0f - eased((t - kIn - kHold) / kOut);
    popup = all.shown;
    popup.in = in;
    if (t >= kIn + kHold + kOut)
    {
        // The next one, if any, from the next frame.
        all.showing = false;
        std::lock_guard lock(all.mutex);
        if (all.waiting.empty())
            all.due.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

#if !defined(PS2X_RL_ACHIEVEMENTS)
// A build without the other launcher's library: nobody to tell.
bool ps2xAchievementsConnectLauncher(const ps2x::achievements::Identity &)
{
    return false;
}
#endif
