#include "MiniTest.h"
#include "runtime/ps2_display_mode.h"
#include "runtime/ps2_input.h"
#include "runtime/ps2_input_bindings.h"
#include "runtime/ps2_settings.h"
#include "runtime/ps2_settings_menu.h"
#include "runtime/ps2_settings_store.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

// The settings file rewritten with changed values (ps2_settings_store.cpp),
// and a value set while the game runs standing in the file's place. And what
// a launcher takes from the runtime to show the same settings before the game
// starts: a file's text read, the menu's lines and what Restore Defaults
// gives them, the key bindings and their words. And what a dead zone makes
// of a stick.

namespace
{
    using Values = std::vector<std::pair<std::string, std::string>>;
}

void register_ps2_settings_store_tests()
{
    MiniTest::Case("SettingsStore", [](TestCase &tc)
                   {
        tc.Run("a key's line is rewritten where it stands", [](TestCase &t)
               {
            const std::string file = "; top of the file\n"
                                     "[display]\n"
                                     "; the picture's shape   [PS2X_ASPECT]\n"
                                     "aspect = 16:9\n"
                                     "window = 1280x720   ; its size\n"
                                     "\n"
                                     "[input]\n"
                                     "cross = space, x\n";
            const std::string want = "; top of the file\n"
                                     "[display]\n"
                                     "; the picture's shape   [PS2X_ASPECT]\n"
                                     "aspect = 4:3\n"
                                     "window = 1920x1080   ; its size\n"
                                     "\n"
                                     "[input]\n"
                                     "cross = space, x\n";
            t.Equals(ps2x::settingsFileWith(file, Values{{"display.aspect", "4:3"}, {"display.window", "1920x1080"}}),
                     want, "values change on their own lines; comments and the rest stay");
        });

        tc.Run("a key the file lacks goes to the end of its section", [](TestCase &t)
               {
            const std::string file = "[display]\n"
                                     "aspect = 16:9\n"
                                     "\n"
                                     "[input]\n"
                                     "cross = x\n";
            const std::string want = "[display]\n"
                                     "aspect = 16:9\n"
                                     "hud = fit\n"
                                     "\n"
                                     "[input]\n"
                                     "cross = x\n"
                                     "\n"
                                     "[game]\n"
                                     "soldiers = 80,30\n"
                                     "enemy_distance = 2\n";
            t.Equals(ps2x::settingsFileWith(file, Values{{"display.hud", "fit"},
                                                         {"game.soldiers", "80,30"},
                                                         {"game.enemy_distance", "2"}}),
                     want, "a new key under its section's last line, a new section at the file's end");
        });

        tc.Run("the file keeps its line ends and its spelling", [](TestCase &t)
               {
            t.Equals(ps2x::settingsFileWith("[Display]\r\n  Aspect=16:9\r\n", Values{{"display.aspect", "21:9"}}),
                     std::string("[Display]\r\n  Aspect = 21:9\r\n"), "CRLF, the section's and the key's own spelling");
            t.Equals(ps2x::settingsFileWith("[display]\n; aspect = 4:3\naspect = 16:9", Values{{"display.aspect", "16:10"}}),
                     std::string("[display]\n; aspect = 4:3\naspect = 16:10\n"), "a commented line is not the key's");
            t.Equals(ps2x::settingsFileWith("", Values{{"display.filter", "nearest"}}),
                     std::string("[display]\nfilter = nearest\n"), "an empty file gets the section");
            t.Equals(ps2x::settingsFileWith("[a]\nx = 1\n[b]\nx = 2\n", Values{{"b.x", "3"}}),
                     std::string("[a]\nx = 1\n[b]\nx = 3\n"), "the key of the right section");
        });

        tc.Run("a value set while running stands in the file's place", [](TestCase &t)
               {
            t.IsNull(ps2x::setting(nullptr, "store_test.value"), "nothing before it is set");
            ps2x::setSetting("store_test.value", "first");
            t.Equals(std::string(ps2x::setting(nullptr, "store_test.value")), std::string("first"), "the value set");
            ps2x::setSetting("store_test.value", "second");
            t.Equals(std::string(ps2x::setting("PS2X_TEST_NO_SUCH_VARIABLE", "store_test.value")), std::string("second"),
                     "the value set again");
            ps2x::setSetting("store_test.value", "");
            t.IsNull(ps2x::setting(nullptr, "store_test.value"), "set to nothing, there is none");
        });

        tc.Run("[display] fullscreen names one of three modes", [](TestCase &t)
               {
            using ps2x::DisplayMode;
            const auto from = [](const char *text)
            { return ps2x::displayModeFrom(text, DisplayMode::Window); };
            t.IsTrue(from("off") == DisplayMode::Window, "off is a window");
            t.IsTrue(from("borderless") == DisplayMode::Borderless, "borderless");
            t.IsTrue(from("exclusive") == DisplayMode::Exclusive, "exclusive");
            t.IsTrue(from(" Exclusive ") == DisplayMode::Exclusive, "whatever its case and the blanks about it");
            // A file written when there were two keeps doing what it did.
            t.IsTrue(from("on") == DisplayMode::Borderless, "on was the whole screen without a frame, and is");
            t.IsTrue(from("1") == DisplayMode::Borderless, "and so was 1");
            t.IsTrue(from("0") == DisplayMode::Window, "0 is a window");
            t.IsTrue(ps2x::displayModeFrom(nullptr, DisplayMode::Exclusive) == DisplayMode::Exclusive, "nothing set: what the caller says");
            t.IsTrue(ps2x::displayModeFrom("sideways", DisplayMode::Borderless) == DisplayMode::Borderless,
                     "a word that names none: what the caller says");
            // What the menu writes is what is read back.
            for (const DisplayMode mode : {DisplayMode::Window, DisplayMode::Borderless, DisplayMode::Exclusive})
                t.IsTrue(from(ps2x::displayModeValue(mode)) == mode, "a mode's own word names it");
        });

        tc.Run("a file's text is read as the game reads the file", [](TestCase &t)
               {
            const auto values = ps2x::settingsIn("; a comment\r\n"
                                                 "top = 1\r\n"
                                                 "[Display]\r\n"
                                                 "Aspect = 16:9   ; the picture's shape\r\n"
                                                 "; window = 640x480\r\n"
                                                 "window=1280x720\r\n"
                                                 "[input]\n"
                                                 "cross = space, x\n"
                                                 "l3 =\n");
            t.Equals(values.size(), static_cast<size_t>(5), "a value for each line that sets one");
            t.Equals(values.at("top"), std::string("1"), "a key before any section has no section");
            t.Equals(values.at("display.aspect"), std::string("16:9"), "section and key in lower case, the comment left off");
            t.Equals(values.at("display.window"), std::string("1280x720"), "a commented line sets nothing");
            t.Equals(values.at("input.cross"), std::string("space, x"), "a value of several words");
            t.Equals(values.at("input.l3"), std::string(""), "a key set to nothing");
        });

        tc.Run("a written value names one of a line's choices", [](TestCase &t)
               {
            ps2x::SettingRow row;
            row.key = "test.scale";
            row.choices = {{"1", "1x"}, {"2", "2x"}, {"native", "Native"}};
            t.Equals(ps2x::settingChoice(row, " Native "), 2, "the same word, whatever its case and the blanks about it");
            t.Equals(ps2x::settingChoice(row, "2.0"), 1, "the same number written another way");
            t.Equals(ps2x::settingChoice(row, "5"), -1, "none of them");
            ps2x::SettingRow flag;
            flag.key = "test.flag";
            flag.choices = {{"on", "On"}, {"off", "Off"}};
            t.Equals(ps2x::settingChoice(flag, "yes"), 0, "on, however it is written");
            t.Equals(ps2x::settingChoice(flag, "0"), 1, "and off");
        });

        tc.Run("Restore Defaults goes back to the shipped file's values", [](TestCase &t)
               {
            ps2x::SettingRow row;
            row.key = "defaults_test.renderer";
            row.choices = {{"gpu", "Graphics Card"}, {"software", "Software"}};
            row.otherwise = 1;
            ps2x::SettingRow other = row;
            other.key = "defaults_test.other";
            t.Equals(ps2x::settingDefault(row), static_cast<size_t>(1), "with no file given, the line's own");
            ps2x::setSettingDefaults("[defaults_test]\nrenderer = gpu\nother = sideways\n");
            t.Equals(ps2x::settingDefault(row), static_cast<size_t>(0), "the file's value");
            t.Equals(ps2x::settingShipped("defaults_test.other"), std::string("sideways"), "a key's value as the file has it");
            t.Equals(ps2x::settingShipped("defaults_test.none"), std::string(""), "nothing for a key the file lacks");
            t.Equals(ps2x::settingDefault(other), static_cast<size_t>(1), "a value that is no choice: the line's own");
            ps2x::setSettingDefaults("");
            t.Equals(ps2x::settingDefault(row), static_cast<size_t>(1), "and the line's own again without the file");
        });

        tc.Run("the menu's lines are the runtime's and the game's, in its order", [](TestCase &t)
               {
            ps2x::SettingRow row;
            row.page = "Graphics";
            row.key = "display.rows_test";
            row.after = "display.aspect";
            row.label = "A Game's Line";
            row.choices = {{"on", "On"}, {"off", "Off"}};
            ps2x::addSettingRow(row);
            ps2x::SettingRow own;
            own.page = "Game";
            own.key = "game.rows_test";
            own.label = "A Line on a Page of the Game's";
            own.choices = {{"on", "On"}, {"off", "Off"}};
            ps2x::addSettingRow(own);
            const std::vector<ps2x::SettingRow> rows = ps2x::settingRows();
            const auto at = [&rows](const char *key)
            {
                return std::find_if(rows.begin(), rows.end(), [key](const ps2x::SettingRow &each) { return each.key == key; }) -
                       rows.begin();
            };
            t.IsTrue(!rows.empty() && rows.front().key == "display.fullscreen", "the runtime's lines come first");
            t.IsTrue(at("display.rows_test") < static_cast<std::ptrdiff_t>(rows.size()), "the game's line is among them");
            t.Equals(at("display.rows_test"), at("display.aspect") + 1, "under the line it asked to be under");
            t.IsTrue(at("audio.volume") < static_cast<std::ptrdiff_t>(rows.size()), "the sound's line is there");

            // A line of the runtime's: that it is there, on its page, with
            // the variable that overrides it, and that with nothing set it
            // is what the game did before there was such a line. The line,
            // or null where there is none.
            const auto has = [&t, &rows, &at](const char *key, const char *page, const char *environment,
                                              const char *otherwise) -> const ps2x::SettingRow *
            {
                const std::ptrdiff_t found = at(key);
                t.IsTrue(found < static_cast<std::ptrdiff_t>(rows.size()), std::string(key) + " is a line of the menu");
                if (found >= static_cast<std::ptrdiff_t>(rows.size()))
                    return nullptr;
                const ps2x::SettingRow &line = rows[static_cast<size_t>(found)];
                t.Equals(line.page, std::string(page), std::string(key) + " is on its page");
                t.Equals(line.environment, std::string(environment), std::string(key) + " has its environment variable");
                t.Equals(line.choices[std::min(line.otherwise, line.choices.size() - 1u)].value, std::string(otherwise),
                         std::string(key) + " is as the game was before, unless set");
                return &line;
            };
            if (const ps2x::SettingRow *vsync = has("display.vsync", "Graphics", "PS2X_VSYNC", "off"))
                t.Equals(ps2x::settingChoice(*vsync, "1"), 1, "1 is on");
            if (const ps2x::SettingRow *deadZone = has("input.deadzone", "Controls", "PS2X_DEADZONE", "0"))
                t.Equals(ps2x::settingChoice(*deadZone, "10.0"), 2, "a percentage written another way");
            has("display.perf_overlay", "Graphics", "PS2X_PERF_OVERLAY", "off");

            // The System page is the last one: its lines are behind the game's.
            if (const ps2x::SettingRow *unfocused = has("system.unfocused", "System", "PS2X_UNFOCUSED", "run"))
            {
                t.IsTrue(at("system.unfocused") > at("game.rows_test"), "behind the lines of the game's own pages");
                t.Equals(ps2x::settingChoice(*unfocused, "mute"), 1, "mute is a choice");
                t.Equals(ps2x::settingChoice(*unfocused, " Pause "), 2, "and pause");
            }
        });

        tc.Run("a dead zone reads a stick's middle as the centre and its edge as its edge", [](TestCase &t)
               {
            const auto about = [](float a, float b) { return std::fabs(a - b) < 0.0005f; };
            float x = 0.05f, y = -0.03f;
            ps2xInputDeadZone(x, y, 0.0f);
            t.IsTrue(x == 0.05f && y == -0.03f, "none: the stick as it is");
            ps2xInputDeadZone(x, y, 10.0f);
            t.IsTrue(x == 0.0f && y == 0.0f, "inside it, the centre");
            x = 0.55f, y = 0.0f;
            ps2xInputDeadZone(x, y, 10.0f);
            t.IsTrue(about(x, 0.5f) && y == 0.0f, "half-way from its edge to the stick's is half");
            x = 0.0f, y = -1.0f;
            ps2xInputDeadZone(x, y, 10.0f);
            t.IsTrue(x == 0.0f && about(y, -1.0f), "all the way is still all the way");
            x = 0.3f, y = 0.4f;
            ps2xInputDeadZone(x, y, 20.0f);
            t.IsTrue(about(x, 0.225f) && about(y, 0.3f), "the direction the stick is pushed in is kept");
            x = 1.0f, y = 1.0f;
            ps2xInputDeadZone(x, y, 25.0f);
            t.IsTrue(about(x, 1.0f) && about(y, 1.0f), "the corner of a square gate stays the corner");
        });

        tc.Run("every key binding's own keys have a word and a name", [](TestCase &t)
               {
            size_t count = 0;
            const Ps2xInputBinding *bindings = ps2xInputBindings(&count);
            t.IsTrue(count >= 24u, "the buttons, the directions and both sticks");
            // The words some key has, as a settings page would write them.
            std::vector<std::string> words;
            for (int key = 0; key < 1008; ++key)
                if (const char *word = ps2xInputKeyWord(key); *word)
                    words.emplace_back(word);
            t.IsTrue(std::find(words.begin(), words.end(), "space") != words.end(), "space is one");
            t.IsTrue(std::find(words.begin(), words.end(), "mouse1") != words.end(), "and the mouse's left button");
            bool allKnown = true, allNamed = true;
            for (size_t n = 0; n < count; ++n)
            {
                const std::string bound = bindings[n].otherwise;
                for (size_t from = 0; from <= bound.size();)
                {
                    const size_t comma = std::min(bound.find(',', from), bound.size());
                    std::string word = bound.substr(from, comma - from);
                    word.erase(0, word.find_first_not_of(' '));
                    from = comma + 1;
                    if (word.empty() || word == "none")
                        continue;
                    allKnown = allKnown && std::find(words.begin(), words.end(), word) != words.end();
                    allNamed = allNamed && *ps2xInputWordName(word.c_str()) != '\0';
                }
            }
            t.IsTrue(allKnown, "a word in a binding's own keys is the word of a key");
            t.IsTrue(allNamed, "and names a key a settings page can show");
            t.Equals(std::string(ps2xInputWordName("kp0")), std::string("Numpad 0"), "a key's name in full");
            t.Equals(std::string(ps2xInputWordName("return")), std::string("Enter"), "a key's second word names it too");
            t.Equals(std::string(ps2xInputWordName("nothing")), std::string(""), "no key, no name");
        }); });
}
