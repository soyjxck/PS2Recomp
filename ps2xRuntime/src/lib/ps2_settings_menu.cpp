#include "runtime/ps2_settings_menu.h"
#include "runtime/ps2_audio_output.h"
#include "runtime/ps2_display_mode.h"
#include "runtime/ps2_input.h"
#include "runtime/ps2_settings.h"
#include "runtime/ps2_settings_store.h"
#include "runtime/ps2_video.h"
#include "ps2_host_backend.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

// The settings menu's lines and what the pad does to them. See
// runtime/ps2_settings_menu.h; the drawing is ps2_settings_menu_ui.cpp.

namespace
{
    // The pad word's bits, a bit set for a button that is down.
    constexpr uint16_t kUp = 0x0010u, kDown = 0x0040u, kLeft = 0x0080u, kRight = 0x0020u;
    constexpr uint16_t kCross = 0x4000u, kCircle = 0x2000u, kL1 = 0x0400u, kR1 = 0x0800u, kStart = 0x0008u;

    constexpr double kChordSeconds = 0.3;   // L3 and R3 held this long
    constexpr double kRepeatAfter = 0.40;   // a direction held repeats after this
    constexpr double kRepeatEvery = 0.11;
    constexpr double kStartNotice = 7.0;    // how long the line at the start shows
    constexpr int kFramesToShow = 4;        // frames the game runs for a change to show

    using ps2x::settings_detail::lowered;
    using ps2x::settings_detail::trimmed;

    struct Row
    {
        ps2x::SettingRow row;
        int running = 0;   // the choice in force; -1 for `other`
        int shown = 0;     // the choice the menu has
        std::string other; // a value that is none of the choices
    };

    struct Menu
    {
        std::vector<Row> rows;
        bool runtimeRows = false; // the runtime's own are in
        bool valued = false;      // the rows have been given their values
        bool drawn = false;       // something has asked for the state
        size_t page = 0, line = 0;
        uint16_t held = 0;
        uint16_t repeating = 0;
        double repeatAt = 0.0;
        double chordSince = -1.0;
        bool chordSpent = false;
        bool unsaved = false;
        bool asking = false; // Quit to Desktop has been pressed and waits for its answer
        bool answer = false; // the answer it shows: No until it is changed
        double begun = -1.0;
        std::string notice;
        double noticeUntil = 0.0;
        // The performance read-out: since when it has counted, the EE's
        // vblanks then, and the window's frames since.
        double overlaySince = -1.0;
        uint64_t overlayVBlanks = 0;
        unsigned overlayFrames = 0;
        ps2x::SettingsMenuState state;
    };

    Menu &menu()
    {
        static Menu instance;
        return instance;
    }

    // What the game ships in its settings file (ps2x::setSettingDefaults).
    std::map<std::string, std::string> &shipped()
    {
        static std::map<std::string, std::string> values;
        return values;
    }

    std::atomic<bool> g_open{false};
    std::atomic<int> g_frames{0}; // frames the game may run while the menu is open
    std::atomic<bool> g_quit{false}; // Quit to Desktop, confirmed

    // [system] unfocused: what the game does while its window is not the
    // one in front (ps2x::windowFocusFrame).
    constexpr int kAwayRuns = 0, kAwayMutes = 1, kAwayPauses = 2;
    std::atomic<int> g_away{-1};          // -1 until the setting has been read
    std::atomic<bool> g_awayHolds{false}; // the game stands still for it

    int awayFrom(const char *value)
    {
        const std::string word = value ? lowered(trimmed(value)) : std::string();
        return word == "pause" ? kAwayPauses : word == "mute" ? kAwayMutes : kAwayRuns;
    }

    // [display] perf_overlay: 1 on, 0 off, -1 until the setting has been read.
    std::atomic<int> g_overlay{-1};
    constexpr double kOverlayEvery = 0.5; // seconds between two readings

    bool scripted()
    {
        static const bool is = []
        {
            const char *script = std::getenv("PS2X_PAD_SCRIPT");
            return script != nullptr && script[0] != '\0';
        }();
        return is;
    }

    bool isNumber(const std::string &text, double &number)
    {
        char *end = nullptr;
        number = std::strtod(text.c_str(), &end);
        return end != text.c_str() && *end == '\0';
    }

    void giveValue(Row &row, const char *written)
    {
        row.other.clear();
        if (!written || !*written)
            row.running = static_cast<int>(std::min(row.row.otherwise, row.row.choices.size() - 1u));
        else if ((row.running = ps2x::settingChoice(row.row, written)) < 0)
            row.other = written;
        row.shown = row.running;
    }

    // ---- the runtime's own lines: the picture -----------------------------

    void addRuntimeRows(Menu &all)
    {
        if (all.runtimeRows)
            return;
        all.runtimeRows = true;
        const char *page = "Graphics";
        std::vector<ps2x::SettingRow> rows;
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.fullscreen";
            row.environment = "PS2X_FULLSCREEN";
            row.label = "Display Mode";
            row.description = "A window, the whole screen without a frame (borderless), or the screen taken over (full screen). "
                              "F11 switches as well.";
            row.choices = {{"off", "Window"}, {"borderless", "Borderless"}, {"exclusive", "Full Screen"}};
            row.apply = [](const std::string &value)
            { ps2x::setDisplayMode(ps2x::displayModeFrom(value.c_str(), ps2x::DisplayMode::Window)); };
            row.current = []
            { return std::string(ps2x::displayModeValue(ps2x::displayMode())); };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.window";
            row.environment = "PS2X_WINDOW";
            row.label = "Window Size";
            row.description = "The size of the window when the game is not on the whole screen.";
            row.choices = {{"960x540", "960 x 540"},     {"1280x720", "1280 x 720"},   {"1600x900", "1600 x 900"},
                           {"1920x1080", "1920 x 1080"}, {"2560x1440", "2560 x 1440"}, {"3840x2160", "3840 x 2160"}};
            row.otherwise = 1;
            row.apply = [](const std::string &value)
            {
                int width = 0, height = 0;
                if (std::sscanf(value.c_str(), "%dx%d", &width, &height) == 2 && width >= 64 && height >= 64 &&
                    ps2x::displayMode() == ps2x::DisplayMode::Window)
                    SetWindowSize(width, height);
            };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.vsync";
            row.environment = "PS2X_VSYNC";
            row.label = "V-Sync";
            row.description = "Shows each picture on the screen's refresh, so that it is never torn. Off shows it as "
                              "soon as it is drawn.";
            row.choices = {{"off", "Off"}, {"on", "On"}};
            row.apply = [](const std::string &value) { ps2x::video::setVSync(value == "on"); };
            row.current = [] { return std::string(ps2x::video::vsync() ? "on" : "off"); };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.aspect";
            row.environment = "PS2X_ASPECT";
            row.label = "Aspect Ratio";
            row.description = "The shape of the picture.";
            row.choices = {{"4:3", "4:3"}, {"16:9", "16:9"}, {"16:10", "16:10"}, {"21:9", "21:9"}};
            row.apply = [](const std::string &)
            {
                float across = 0.0f, up = 0.0f;
                if (ps2x::settingPair("PS2X_ASPECT", "display.aspect", across, up))
                    ps2x::setPresentationAspect(across / up);
            };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.resolution";
            row.environment = "PS2X_GS_SCALE";
            row.label = "Resolution";
            row.description = "How many times the game's own resolution the picture is drawn at. 3x suits a "
                              "1080p screen, 4x 1440p and 6x 4K. The higher ones need a strong graphics card: "
                              "lower it if the game slows down.";
            row.choices = {{"1", "1x (PlayStation 2)"}, {"2", "2x"}, {"3", "3x"}, {"4", "4x"},
                           {"5", "5x"}, {"6", "6x"}, {"7", "7x"}, {"8", "8x"}};
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.fields";
            row.environment = "PS2X_GS_FIELDS";
            row.label = "Interlacing";
            row.description = "Whole frames are steady and twice as detailed. Fields are the half pictures a "
                              "television was sent, their lines doubled.";
            row.choices = {{"whole", "Whole Frames"}, {"double", "Fields"}};
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.filter";
            row.environment = "PS2X_FILTER";
            row.label = "Scaling";
            row.description = "How the picture is scaled up to the window: smooth, or with its pixels sharp.";
            row.choices = {{"linear", "Smooth"}, {"nearest", "Sharp"}};
            row.apply = [](const std::string &value) { ps2x::setDisplayFilter(value != "nearest"); };
            rows.push_back(std::move(row));
        }
        if (ps2x::video::available(ps2x::video::Api::Direct3D12) || ps2x::video::available(ps2x::video::Api::Vulkan))
        {
            // Read when the window is made: a change waits for the next start.
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.api";
            row.environment = "PS2X_GRAPHICS_API";
            row.label = "Graphics API";
            row.description = "What the picture is drawn through. Each draws the same picture: "
                              "try another if one has trouble with your graphics card.";
            row.choices = {{"opengl", "OpenGL"}};
            if (ps2x::video::available(ps2x::video::Api::Direct3D12))
                row.choices.push_back({"d3d12", "Direct3D 12"});
            if (ps2x::video::available(ps2x::video::Api::Vulkan))
                row.choices.push_back({"vulkan", "Vulkan"});
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = page;
            row.key = "display.perf_overlay";
            row.environment = "PS2X_PERF_OVERLAY";
            row.label = "Performance Overlay";
            row.description = "A small read-out in the top left corner: the frames shown each second, and the game's "
                              "speed in percent of full speed.";
            row.choices = {{"off", "Off"}, {"on", "On"}};
            row.apply = [](const std::string &value) { ps2x::setPerformanceOverlay(value == "on"); };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = "Sound";
            row.key = "audio.volume";
            row.environment = "PS2X_VOLUME";
            row.label = "Volume";
            row.description = "How loud the game is.";
            row.choices = {{"0", "Off"},  {"10", "10%"}, {"20", "20%"}, {"30", "30%"}, {"40", "40%"},  {"50", "50%"},
                           {"60", "60%"}, {"70", "70%"}, {"80", "80%"}, {"90", "90%"}, {"100", "100%"}};
            row.otherwise = 10;
            row.apply = [](const std::string &value)
            { ps2x::audio::setVolume(std::clamp(static_cast<float>(std::atof(value.c_str())), 0.0f, 100.0f) / 100.0f); };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = "Controls";
            row.key = "input.mouse_look";
            row.label = "Mouse Camera";
            row.description = "The mouse moves the camera (the right stick) while the keyboard is in use.";
            row.choices = {{"on", "On"}, {"off", "Off"}};
            row.apply = [](const std::string &value) { ps2xInputSetMouseLook(value == "on"); };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = "Controls";
            row.key = "input.mouse_sensitivity";
            row.label = "Mouse Sensitivity";
            row.description = "How far a movement of the mouse turns the camera.";
            row.choices = {{"0.5", "50%"},   {"0.75", "75%"}, {"1.0", "100%"}, {"1.25", "125%"},
                           {"1.5", "150%"}, {"2.0", "200%"}, {"3.0", "300%"}};
            row.otherwise = 2;
            row.apply = [](const std::string &value)
            { ps2xInputSetMouseSensitivity(static_cast<float>(std::atof(value.c_str()))); };
            rows.push_back(std::move(row));
        }
        {
            ps2x::SettingRow row;
            row.page = "Controls";
            row.key = "input.deadzone";
            row.environment = "PS2X_DEADZONE";
            row.label = "Stick Dead Zone";
            row.description = "How far a controller's sticks are pushed before they count, for a stick that drifts: "
                              "that much from the centre reads as the centre. Off reads them as they are.";
            row.choices = {{"0", "Off"},   {"5", "5%"},   {"10", "10%"}, {"15", "15%"},
                           {"20", "20%"}, {"25", "25%"}, {"30", "30%"}};
            row.apply = [](const std::string &value) { ps2xInputSetDeadZone(static_cast<float>(std::atof(value.c_str()))); };
            rows.push_back(std::move(row));
        }
        // The System page's: behind the lines a game has added, so that the
        // page is the menu's last, where a launcher that adds lines of its
        // own to it has it.
        std::vector<ps2x::SettingRow> behind;
        {
            ps2x::SettingRow row;
            row.page = "System";
            row.key = "system.unfocused";
            row.environment = "PS2X_UNFOCUSED";
            row.label = "When Unfocused";
            row.description = "What the game does while its window is in the background: keeps running, plays on "
                              "without sound, or waits, silent, until its window is in front again.";
            row.choices = {{"run", "Keep Running"}, {"mute", "Mute"}, {"pause", "Pause"}};
            row.apply = [](const std::string &value)
            { g_away.store(awayFrom(value.c_str()), std::memory_order_relaxed); };
            behind.push_back(std::move(row));
        }
        // In front of what a game has added already (or behind it), and not
        // in the place of a line of the game's with the same key.
        const auto own = [&all](std::vector<ps2x::SettingRow> &theirs)
        {
            std::vector<Row> made;
            for (ps2x::SettingRow &row : theirs)
            {
                const auto same = std::find_if(all.rows.begin(), all.rows.end(),
                                               [&row](const Row &other) { return other.row.key == row.key; });
                if (same == all.rows.end())
                    made.push_back(Row{std::move(row)});
                else
                {
                    made.push_back(std::move(*same));
                    all.rows.erase(same);
                }
            }
            return made;
        };
        std::vector<Row> merged = own(rows);
        std::vector<Row> last = own(behind);
        for (Row &row : all.rows)
            merged.push_back(std::move(row));
        for (Row &row : last)
            merged.push_back(std::move(row));
        all.rows = std::move(merged);

        // A line that asks for a place under another gets it.
        for (size_t n = 0; n < all.rows.size(); ++n)
        {
            const std::string after = all.rows[n].row.after;
            if (after.empty())
                continue;
            const auto under = std::find_if(all.rows.begin(), all.rows.end(),
                                            [&after](const Row &other) { return other.row.key == after; });
            if (under == all.rows.end())
                continue;
            const size_t to = static_cast<size_t>(under - all.rows.begin());
            if (to + 1u == n)
                continue;
            Row moved = std::move(all.rows[n]);
            moved.row.after.clear();
            all.rows.erase(all.rows.begin() + static_cast<std::ptrdiff_t>(n));
            all.rows.insert(all.rows.begin() + static_cast<std::ptrdiff_t>(to < n ? to + 1u : to), std::move(moved));
            n = static_cast<size_t>(-1); // from the top again: the lines have moved
        }
    }

    // ---- moving about ------------------------------------------------------

    std::vector<std::string> pagesOf(const Menu &all)
    {
        std::vector<std::string> pages;
        for (const Row &row : all.rows)
            if (std::find(pages.begin(), pages.end(), row.row.page) == pages.end())
                pages.push_back(row.row.page);
        return pages;
    }

    std::vector<Row *> rowsOf(Menu &all, const std::string &page)
    {
        std::vector<Row *> rows;
        for (Row &row : all.rows)
            if (row.row.page == page)
                rows.push_back(&row);
        return rows;
    }

    void choose(Menu &all, Row &row, int choice)
    {
        if (choice == row.shown || choice < 0 || choice >= static_cast<int>(row.row.choices.size()))
            return;
        row.shown = choice;
        const std::string &value = row.row.choices[static_cast<size_t>(choice)].value;
        ps2x::setSetting(row.row.key.c_str(), value.c_str());
        all.unsaved = !ps2x::saveSettings(); // at once: the window may be closed with the menu open
        if (row.row.apply)
        {
            row.row.apply(value);
            row.running = choice;
            row.other.clear();
            g_frames.store(kFramesToShow, std::memory_order_relaxed);
        }
    }

    void open(Menu &all)
    {
        addRuntimeRows(all);
        if (!all.valued)
        {
            all.valued = true;
            for (Row &row : all.rows)
                giveValue(row, ps2x::setting(row.row.environment.empty() ? nullptr : row.row.environment.c_str(),
                                             row.row.key.c_str()));
        }
        for (Row &row : all.rows)
            if (row.row.current && row.shown == row.running)
                giveValue(row, row.row.current().c_str());
        all.held = 0xFFFFu; // what is down now does not count until it has been let go
        all.repeating = 0u;
        all.asking = false;
        all.noticeUntil = 0.0;
        ps2xInputBlock(true);
        g_frames.store(0, std::memory_order_relaxed);
        g_open.store(true, std::memory_order_release);
    }

    void close(Menu &all, double now)
    {
        g_open.store(false, std::memory_order_release);
        ps2xInputBlock(false);
        if (all.unsaved)
        {
            if (ps2x::saveSettings())
                all.unsaved = false;
            else
            {
                all.notice = std::string(ps2x::settingsPath()) + " could not be written: the changes last until the game is closed";
                all.noticeUntil = now + 8.0;
            }
        }
    }

    std::string keyName(uint16_t button)
    {
        const std::string label = ps2xInputKeyLabel(button);
        static const struct
        {
            const char *label, *name;
        } names[] = {{"UP", "Up"},       {"DN", "Down"},   {"LT", "Left"},      {"RT", "Right"},      {"SPC", "Space"},
                     {"ENT", "Enter"},   {"ESC", "Esc"},   {"TAB", "Tab"},      {"BKS", "Backspace"}, {"SHF", "Shift"},
                     {"CTL", "Ctrl"},    {"ALT", "Alt"},   {"LMB", "Left Click"}, {"RMB", "Right Click"},
                     {"MMB", "Middle Click"}};
        for (const auto &name : names)
            if (label == name.label)
                return name.name;
        return label.empty() ? "-" : label;
    }

    // Is the controller in use one with A and B on it?
    bool xboxPad()
    {
        const std::string name = lowered(ps2xInputDeviceName());
        return name.find("xbox") != std::string::npos || name.find("xinput") != std::string::npos;
    }

    std::string keysFor()
    {
        const int device = ps2xInputDevice();
        if (device < 0)
            return keyName(kUp) + " / " + keyName(kDown) + "  Select      " + keyName(kLeft) + " / " + keyName(kRight) +
                   "  Change      " + keyName(kL1) + " / " + keyName(kR1) + "  Page      " + keyName(kCircle) +
                   " or F2  Close";
        const bool xbox = xboxPad();
        return std::string("D-Pad  Select and Change      ") + (xbox ? "LB / RB" : "L1 / R1") + "  Page      " +
               (xbox ? "B" : "Circle") + "  Close";
    }

    // Cross or circle as the device in use has it, for a sentence: the key
    // bound to it, A or B, or its own name.
    std::string buttonName(uint16_t button)
    {
        if (ps2xInputDevice() < 0)
            return keyName(button);
        if (xboxPad())
            return button == kCross ? "A" : "B";
        return button == kCross ? "Cross" : "Circle";
    }

    void describe(Menu &all, double now)
    {
        ps2x::SettingsMenuState &state = all.state;
        state.open = g_open.load(std::memory_order_relaxed);
        state.lines.clear();
        state.description.clear();
        state.notice.clear();
        state.noticeStrength = 0.0f;
        if (!state.open)
        {
            // A line in the corner: how to get here, for the game's first
            // seconds; or what went wrong at closing.
            if (now < all.noticeUntil)
            {
                state.notice = all.notice;
                state.noticeStrength = static_cast<float>(std::min(1.0, all.noticeUntil - now));
            }
            else if (all.begun >= 0.0 && now - all.begun < kStartNotice && !scripted())
            {
                state.notice = "F2 or L3 + R3: Settings";
                state.noticeStrength = static_cast<float>(std::min({1.0, (now - all.begun) * 2.0, kStartNotice - (now - all.begun)}));
            }
            return;
        }
        state.pages = pagesOf(all);
        all.page = std::min(all.page, state.pages.empty() ? 0u : state.pages.size() - 1u);
        state.page = all.page;
        const std::vector<Row *> rows = state.pages.empty() ? std::vector<Row *>() : rowsOf(all, state.pages[all.page]);
        all.line = std::min(all.line, rows.size() + 1u); // two more: the lines that restore and that quit
        state.line = all.line;
        for (const Row *row : rows)
        {
            ps2x::SettingsMenuLine line;
            line.label = row->row.label;
            line.value = row->shown >= 0 ? row->row.choices[static_cast<size_t>(row->shown)].text
                                         : "Custom (" + row->other + ")";
            line.before = row->shown != 0;
            line.after = row->shown < 0 || row->shown + 1 < static_cast<int>(row->row.choices.size());
            line.waits = !row->row.apply && row->shown != row->running;
            state.lines.push_back(std::move(line));
        }
        ps2x::SettingsMenuLine restore;
        restore.label = "Restore Defaults";
        state.lines.push_back(std::move(restore));
        // Quit to Desktop: once pressed it is a question, with No and Yes
        // for its values.
        ps2x::SettingsMenuLine quit;
        quit.label = all.asking ? "Quit to Desktop?" : "Quit to Desktop";
        if (all.asking)
        {
            quit.value = all.answer ? "Yes" : "No";
            quit.before = all.answer;
            quit.after = !all.answer;
        }
        state.lines.push_back(std::move(quit));
        if (all.line < rows.size())
        {
            const Row &row = *rows[all.line];
            state.description = row.row.description;
            if (!row.row.apply)
                state.description += state.description.empty() ? "Takes effect the next time the game starts."
                                                               : " Takes effect the next time the game starts.";
        }
        else if (all.line == rows.size())
            state.description = "Puts every setting on this page back to what it was at first.";
        else if (!all.asking)
            state.description = "Closes the game: press " + buttonName(kCross) + ", and it asks first. What you did since "
                                "your last save is lost, as when the window is closed.";
        else
            state.description = "Left and right pick No or Yes, " + buttonName(kCross) + " confirms and " +
                                buttonName(kCircle) + " goes back. What you did since your last save is lost.";
        state.keys = keysFor();
    }
}

int ps2x::settingChoice(const SettingRow &row, const std::string &written)
{
    const std::string value = lowered(trimmed(written));
    for (size_t n = 0; n < row.choices.size(); ++n)
        if (lowered(row.choices[n].value) == value)
            return static_cast<int>(n);
    double number = 0.0, other = 0.0;
    if (isNumber(value, number))
        for (size_t n = 0; n < row.choices.size(); ++n)
            if (isNumber(row.choices[n].value, other) && other == number)
                return static_cast<int>(n);
    int on = -1, off = -1;
    for (size_t n = 0; n < row.choices.size(); ++n)
    {
        const std::string choice = lowered(row.choices[n].value);
        if (choice == "on")
            on = static_cast<int>(n);
        else if (choice == "off")
            off = static_cast<int>(n);
    }
    if (on >= 0 && off >= 0 && row.choices.size() == 2u)
        return value == "on" || value == "yes" || value == "true" || std::atof(value.c_str()) != 0.0 ? on : off;
    return -1;
}

void ps2x::setSettingDefaults(const std::string &settingsFile)
{
    shipped() = settingsIn(settingsFile);
}

std::string ps2x::settingShipped(const std::string &key)
{
    const auto found = shipped().find(key);
    return found == shipped().end() ? std::string() : found->second;
}

size_t ps2x::settingDefault(const SettingRow &row)
{
    const auto found = shipped().find(row.key);
    if (found != shipped().end() && !found->second.empty())
        if (const int choice = settingChoice(row, found->second); choice >= 0)
            return static_cast<size_t>(choice);
    return std::min(row.otherwise, row.choices.size() - 1u);
}

std::vector<ps2x::SettingRow> ps2x::settingRows()
{
    Menu &all = menu();
    addRuntimeRows(all);
    std::vector<SettingRow> rows;
    for (const Row &row : all.rows)
        rows.push_back(row.row);
    return rows;
}

void ps2x::addSettingRow(SettingRow row)
{
    if (row.choices.empty() || row.key.empty())
        return;
    Menu &all = menu();
    const auto same = std::find_if(all.rows.begin(), all.rows.end(),
                                   [&row](const Row &other) { return other.row.key == row.key; });
    if (same != all.rows.end())
        same->row = std::move(row);
    else
        all.rows.push_back(Row{std::move(row)});
}

bool ps2x::settingsMenuOpen()
{
    return g_open.load(std::memory_order_acquire);
}

bool ps2x::settingsMenuQuits()
{
    return g_quit.load(std::memory_order_acquire);
}

const ps2x::SettingsMenuState &ps2x::settingsMenuState()
{
    menu().drawn = true;
    return menu().state;
}

void ps2x::settingsMenuFrame()
{
    Menu &all = menu();
    if (!all.drawn || scripted())
        return;
    const double now = GetTime();
    if (all.begun < 0.0)
        all.begun = now;

    // F2, or both sticks pressed in on any controller for a moment.
    bool toggle = IsKeyPressed(KEY_F2);
    bool chord = false;
    for (int gamepad = 0; gamepad < 4; ++gamepad)
        chord = chord || (IsGamepadAvailable(gamepad) && IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_THUMB) &&
                          IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_THUMB));
    if (!chord)
    {
        all.chordSince = -1.0;
        all.chordSpent = false;
    }
    else if (all.chordSince < 0.0)
        all.chordSince = now;
    else if (!all.chordSpent && now - all.chordSince >= kChordSeconds)
    {
        all.chordSpent = true;
        toggle = true;
    }

    if (!g_open.load(std::memory_order_relaxed))
    {
        if (toggle)
            open(all);
        describe(all, now);
        return;
    }

    // The pad is read here only while the menu is open: the game is not
    // reading it then.
    const uint16_t down = ps2xInputButtons();
    uint16_t pressed = static_cast<uint16_t>(down & ~all.held);
    all.held = down;
    // A direction that stays down repeats.
    const uint16_t directions = static_cast<uint16_t>(down & (kUp | kDown | kLeft | kRight));
    if ((pressed & (kUp | kDown | kLeft | kRight)) != 0u)
    {
        all.repeating = static_cast<uint16_t>(pressed & (kUp | kDown | kLeft | kRight));
        all.repeatAt = now + kRepeatAfter;
    }
    else if (all.repeating != 0u && (directions & all.repeating) == all.repeating)
    {
        if (now >= all.repeatAt)
        {
            pressed |= all.repeating;
            all.repeatAt = now + kRepeatEvery;
        }
    }
    else
        all.repeating = 0u;

    // While Quit to Desktop asks, circle and START take the question back
    // and leave the menu open.
    if (all.asking && !toggle && (pressed & (kCircle | kStart)) != 0u)
    {
        all.asking = false;
        describe(all, now);
        return;
    }
    if (toggle || (pressed & (kCircle | kStart)) != 0u)
    {
        all.asking = false;
        close(all, now);
        describe(all, now);
        return;
    }

    const std::vector<std::string> pages = pagesOf(all);
    if (!pages.empty())
    {
        // A question that is walked away from is answered No.
        if ((pressed & (kR1 | kL1 | kDown | kUp)) != 0u)
            all.asking = false;
        if ((pressed & kR1) != 0u)
            all.page = (all.page + 1u) % pages.size(), all.line = 0;
        if ((pressed & kL1) != 0u)
            all.page = (all.page + pages.size() - 1u) % pages.size(), all.line = 0;
        const std::vector<Row *> rows = rowsOf(all, pages[std::min(all.page, pages.size() - 1u)]);
        const size_t lines = rows.size() + 2u;
        if ((pressed & kDown) != 0u)
            all.line = (all.line + 1u) % lines;
        if ((pressed & kUp) != 0u)
            all.line = (all.line + lines - 1u) % lines;
        if (all.line < rows.size())
        {
            Row &row = *rows[all.line];
            const int count = static_cast<int>(row.row.choices.size());
            if ((pressed & kRight) != 0u)
                choose(all, row, row.shown < 0 ? 0 : row.shown + 1);
            if ((pressed & kLeft) != 0u)
                choose(all, row, row.shown < 0 ? count - 1 : row.shown - 1);
            if ((pressed & kCross) != 0u)
                choose(all, row, row.shown < 0 ? 0 : (row.shown + 1) % count);
        }
        else if (all.line == rows.size())
        {
            if ((pressed & kCross) != 0u)
                for (Row *row : rows)
                    choose(all, *row, static_cast<int>(ps2x::settingDefault(row->row)));
        }
        else if (!all.asking)
        {
            // Quit to Desktop: it asks, and No is the answer it starts on.
            if ((pressed & kCross) != 0u)
            {
                all.asking = true;
                all.answer = false;
            }
        }
        else
        {
            if ((pressed & kRight) != 0u)
                all.answer = true;
            if ((pressed & kLeft) != 0u)
                all.answer = false;
            if ((pressed & kCross) != 0u)
            {
                if (!all.answer)
                    all.asking = false;
                else
                {
                    // What was changed here is in the file since it was
                    // changed, unless the file could not be written then:
                    // once more. The menu stays open, and the game still,
                    // for the moment the host's loop takes to hear of it.
                    if (all.unsaved && ps2x::saveSettings())
                        all.unsaved = false;
                    g_quit.store(true, std::memory_order_release);
                }
            }
        }
    }
    describe(all, now);
}

bool ps2x::performanceOverlayOn()
{
    int on = g_overlay.load(std::memory_order_relaxed);
    if (on < 0)
    {
        on = ps2x::settingOn("PS2X_PERF_OVERLAY", "display.perf_overlay", false) ? 1 : 0;
        g_overlay.store(on, std::memory_order_relaxed);
    }
    return on != 0;
}

void ps2x::setPerformanceOverlay(bool on)
{
    g_overlay.store(on ? 1 : 0, std::memory_order_relaxed);
    Menu &all = menu();
    all.overlaySince = -1.0; // it counts from now
    if (!on)
        all.state.overlay.clear();
}

void ps2x::performanceOverlayFrame(uint64_t vblanks, double vblanksPerSecond)
{
    Menu &all = menu();
    const double now = GetTime();
    if (all.overlaySince >= 0.0)
    {
        ++all.overlayFrames;
        const double took = now - all.overlaySince;
        if (took < kOverlayEvery)
            return;
        // A count that went back is a game started again: no speed to say.
        const double played = vblanks >= all.overlayVBlanks && vblanksPerSecond > 0.0
                                  ? static_cast<double>(vblanks - all.overlayVBlanks) / vblanksPerSecond
                                  : 0.0;
        char text[64];
        std::snprintf(text, sizeof(text), "%.0f fps   %.0f%% speed", static_cast<double>(all.overlayFrames) / took,
                      played / took * 100.0);
        all.state.overlay = text;
    }
    all.overlaySince = now;
    all.overlayVBlanks = vblanks;
    all.overlayFrames = 0u;
}

void ps2x::windowFocusFrame(bool focused)
{
    if (scripted())
        return;
    int away = g_away.load(std::memory_order_relaxed);
    if (away < 0)
    {
        away = awayFrom(ps2x::setting("PS2X_UNFOCUSED", "system.unfocused"));
        g_away.store(away, std::memory_order_relaxed);
    }
    ps2x::audio::setMuted(!focused && away != kAwayRuns);
    const bool holds = !focused && away == kAwayPauses;
    if (holds == g_awayHolds.load(std::memory_order_relaxed))
        return;
    g_awayHolds.store(holds, std::memory_order_release);
    // In front again: what is down now brought the window there. The pad
    // is at rest until it has been let go, as after the menu (which keeps
    // the pad itself if it is open).
    if (!holds && !g_open.load(std::memory_order_relaxed))
    {
        ps2xInputBlock(true);
        ps2xInputBlock(false);
    }
}

// Asked by the EE at a vblank, again and again while it answers yes: the
// game stands still while the menu is open, but for the few frames a change
// is given to show in, and while its window is in the background if that is
// set to pause it.
bool ps2xSettingsMenuHolds()
{
    if (g_awayHolds.load(std::memory_order_acquire))
        return true;
    if (!g_open.load(std::memory_order_acquire))
        return false;
    int frames = g_frames.load(std::memory_order_relaxed);
    while (frames > 0)
        if (g_frames.compare_exchange_weak(frames, frames - 1, std::memory_order_relaxed))
            return false;
    return true;
}
