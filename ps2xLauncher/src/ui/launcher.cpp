// The launcher: what the player sees at each start once the game is
// installed. The title and a menu on the left - Play, Settings, Quit - over a
// picture of the game's own, and each section opens as a panel over it:
//
//   Settings  the settings file: the lines of the game's own settings menu
//             (runtime/ps2_settings_menu.h; one list for both), a page of the
//             launcher's own, and the keyboard's keys. A change is saved at
//             once, the file's comments and other lines kept.
//   Update    where the port has releases: a newer one the launcher found on
//             GitHub as it opened (update/update.h), offered by a line in the
//             footer: its notes, and Install Update, which replaces the
//             program's files and starts the new one
//   Credits   where the game names any (Game::credits): whose work the port
//             is built on, each with its owner's line, opened by a word in
//             the footer
//   Achievements  where the game gives a list (Game::achievements): an entry
//             of the menu, between Settings and Quit, with how many the
//             player has under it; the panel is ui/achievements_panel.cpp
//
// Game Files, in the footer, is the setup (ui/setup.cpp); at the footer's
// right are the links the game gives (Game::githubUrl, Game::kofiUrl), each
// with its icon, opened in the player's browser. The look - Inter, the
// colours, the picture, the widgets - is the setup's too (ui/look.h).
// Keyboard, mouse and controller all work.
//
// Every sentence is in the player's language where there is a catalogue for
// it (runtime/ps2_lang.h): tr() where it is drawn, so that the Settings'
// Interface Language changes the window at once. The settings' lines, the
// key bindings and the game's credits are kept in English and looked up as
// they are drawn. The first start asks which language (ui/pages.h,
// LanguagePage), in the place of everything but the title.
//
// Tests: <ENVIRONMENT>_LAUNCHER_OPEN=settings[:<n>]|update|credits|achievements[:<n>]
// opens a panel at start (n: the settings page, from 0; of the achievements,
// all, the unlocked or the locked); <ENVIRONMENT>_LAUNCHER_GRAB=<prefix>
// saves the window as <prefix>_0.png once it has settled;
// <ENVIRONMENT>_LAUNCHER_AUTO=quit then closes it, =play presses Play, =update
// installs the release the check finds and starts it (the program started
// closes by itself, its window saved as <prefix>_after_0.png), or closes on a
// failure;
// <ENVIRONMENT>_LAUNCHER_KEYS='Down,Down,Space,...' presses those keys, one
// every 12 frames.
#include "ui/pages.h"
#include "ui/achievements_panel.h"
#include "ui/window.h"
#include "game.h"
#include "install/install.h"
#include "ui/link_icons.h" // generated: the footer links' icons, as outlines
#include "runtime/ps2_input_bindings.h"
#include "runtime/ps2_lang.h"
#include "runtime/ps2_settings.h"
#include "runtime/ps2_settings_menu.h"
#include "runtime/ps2_settings_store.h"

#include "imgui_internal.h" // SetKeyOwner

#if defined(PS2X_LAUNCHER_UPDATES)
#include "update/update.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>

namespace ps2x::launcher
{
    namespace
    {
        using namespace look;

        const char kSeparator[] = " \xC2\xB7 ";       // " · ", between the parts of a line
        const char kSystemPage[] = TR_NOOP("System"); // the launcher's own page of settings, by its English name
        const char kLanguageKey[] = "launcher.language"; // the settings' line for this window's own language
        const float kPanelSlide = 0.25f;        // seconds a panel takes to come in

        std::string joined(const std::vector<std::string> &parts)
        {
            std::string text;
            for (const std::string &part : parts)
                text += (text.empty() ? "" : kSeparator) + part;
            return text;
        }

        std::string trimmed(const std::string &text)
        {
            return ps2x::settings_detail::trimmed(text);
        }

        // "space, x" as its words.
        std::vector<std::string> keyWords(const std::string &bound)
        {
            std::vector<std::string> words;
            for (size_t at = 0; at <= bound.size();)
            {
                const size_t comma = std::min(bound.find(',', at), bound.size());
                const std::string word = trimmed(bound.substr(at, comma - at));
                if (!word.empty() && word != "none")
                    words.push_back(word);
                at = comma + 1;
            }
            return words;
        }

        // A key as a cap or a sentence names it, in the player's language:
        // "Space", "Numpad 3"; its word in the file where it has no name.
        std::string keyShown(const std::string &word)
        {
            if (word.size() == 3 && word.compare(0, 2, "kp") == 0 && word[2] >= '0' && word[2] <= '9')
                return trf("Numpad {1}", word.substr(2));
            const char *name = ps2xInputWordName(word.c_str());
            return *name ? tr(name) : word;
        }

#if defined(PS2X_LAUNCHER_UPDATES)
        // A release's notes (GitHub Markdown) as the Update panel shows them:
        // one entry per paragraph, heading or list item; the emphasis and the
        // links' addresses left out.
        struct NoteLine
        {
            std::string text;
            bool heading = false, item = false;
        };

        std::vector<NoteLine> noteLines(const std::string &markdown)
        {
            std::vector<NoteLine> lines;
            for (size_t at = 0; at < markdown.size();)
            {
                const size_t end = std::min(markdown.find('\n', at), markdown.size());
                std::string line = trimmed(markdown.substr(at, end - at));
                at = end + 1;
                if (line.empty())
                    continue;
                NoteLine note;
                if (line.compare(0, 2, "- ") == 0 || line.compare(0, 2, "* ") == 0)
                {
                    note.item = true;
                    line.erase(0, 2);
                }
                else if (line[0] == '#')
                {
                    note.heading = true;
                    line.erase(0, std::min(line.size(), line.find_first_not_of("# ")));
                }
                else if (line.size() > 4 && line.compare(0, 2, "**") == 0 && line.find("**", 2) == line.size() - 2)
                    note.heading = true; // a paragraph that is all bold: the notes' section headings
                for (size_t i = 0; i < line.size(); ++i)
                {
                    if (line[i] == '[') // [text](address): the text
                    {
                        const size_t middle = line.find("](", i);
                        const size_t close = middle == std::string::npos ? middle : line.find(')', middle);
                        if (close != std::string::npos)
                        {
                            note.text += line.substr(i + 1, middle - i - 1);
                            i = close;
                            continue;
                        }
                    }
                    if (line[i] == '*' && i + 1 < line.size() && line[i + 1] == '*') // **bold**
                    {
                        ++i;
                        continue;
                    }
                    if (line[i] != '`')
                        note.text += line[i];
                }
                lines.push_back(note);
            }
            return lines;
        }
#endif

        enum class Panel { None, Settings, Update, Credits, Achievements };

        struct Launcher : Page
        {
            Shared &shared;
            const fs::path base;

            // the panel open, and the keyboard's or a pad's way in and out of it
            Panel panel = Panel::None;
            double panelAt = kLongAgo;
            bool focusPanel = false;     // opened by them: its first item takes the focus
            Panel refocus = Panel::None; // closed by them: its menu entry takes the focus

            // the settings
            std::vector<ps2x::SettingRow> rows;        // the game's menu's, then the launcher's own
            std::vector<std::string> pages;            // in the order their first lines are
            std::map<std::string, std::string> values; // what the file has, by "section.key"
            int page = 0, shownPage = -1;
            const Ps2xInputBinding *bindings = nullptr;
            size_t bindingCount = 0;
            float keysColumn = 0;                // where a binding's keys begin in its row, in pixels from the row's left
            int capture = -1, captureFrames = 0; // a key binding being set
            bool captureAdds = false;            // the key is added to the binding's, not put in their place
            bool captureByMouse = false;         // it was begun with a click: the click's double is not the binding
            double captureAt = kLongAgo;
            bool releaseAwaited = false; // a mouse button ended a capture and is still down

            // the game's achievements, where it has a list
            AchievementsPanel achievements;

            // the footer links' icons, made at the size they are first drawn
            Art iconGithub, iconKofi;
            bool iconsMade = false;

#if defined(PS2X_LAUNCHER_UPDATES)
            UpdateTarget target;
            fs::path programDir;           // the program's own folder: what an update replaces
            UpdateCheck check;
            std::unique_ptr<UpdateJob> job; // made again for each try
            bool updateFound = false;
            std::vector<NoteLine> updateNotes;
#endif

            // tests (the top of this file)
            struct
            {
                std::string grab;
                bool quit = false, play = false, update = false;
                std::vector<ImGuiKey> keys;
                size_t nextKey = 0;
            } tests;

            explicit Launcher(Shared &window) : shared(window), base(window.base)
            {
                F = shared.fonts;
                rows = ps2x::settingRows();
                addOwnRows();
                for (const ps2x::SettingRow &row : rows)
                {
                    if (std::find(pages.begin(), pages.end(), row.page) == pages.end())
                        pages.push_back(row.page);
                    if (const char *value = ps2x::setting(nullptr, row.key.c_str()))
                        values[row.key] = value;
                }
                bindings = ps2xInputBindings(&bindingCount);
                for (size_t i = 0; i < bindingCount; ++i)
                    if (const char *value = ps2x::setting(nullptr, bindingKey(i).c_str()))
                        values[bindingKey(i)] = value;
                achievements.read();
                startUpdates();
                readTestEnvironment();
            }

            ~Launcher() override
            {
                dropArt(iconGithub);
                dropArt(iconKofi);
            }

            // ---- the settings file ---------------------------------------

            // The lines only the launcher has.
            void addOwnRows()
            {
                ps2x::SettingRow show;
                show.page = kSystemPage;
                show.key = "launcher.show";
                show.label = TR_NOOP("Launcher at Start");
#if defined(_WIN32)
                show.description = TR_NOOP("Open this each time the game is started. Off, hold Shift while starting it to open "
                                           "this anyway.");
#else
                show.description = TR_NOOP("Open this each time the game is started. Off, start the game with --launcher to "
                                           "open this anyway.");
#endif
                show.choices = {{"on", TR_NOOP("On")}, {"off", TR_NOOP("Off")}};
                rows.push_back(std::move(show));
#if defined(PS2X_LAUNCHER_UPDATES)
                // Not while another launcher updates the game (update/update.h).
                if (updatesSupported() && *game().repository && !updatesByOtherLauncher())
                {
                    ps2x::SettingRow updates;
                    updates.page = kSystemPage;
                    updates.key = "launcher.updates";
                    updates.label = TR_NOOP("Check for Updates");
                    updates.description = TR_NOOP("Ask GitHub for a newer release when this opens; Update, at the bottom, "
                                                  "installs it.");
                    updates.choices = {{"on", TR_NOOP("On")}, {"off", TR_NOOP("Off")}};
                    rows.push_back(std::move(updates));
                }
#endif
            }

            // The keys written to the file; the toast says `said` (that it is
            // saved, if nothing else), or that it failed. This window's own
            // language is changed at once, before the toast is worded.
            void save(const std::vector<std::pair<std::string, std::string>> &changes, const std::string &said = {})
            {
                for (const auto &[key, value] : changes)
                {
                    values[key] = value;
                    ps2x::setSetting(key.c_str(), value.c_str());
                    if (key == kLanguageKey)
                        ps2x::setUiLanguage(value);
                }
                if (!ps2x::saveSettings())
                    say(trf("Could not save {1}", ps2x::settingsPath()));
                else
                    say(said.empty() ? tr("Saved") : said);
            }

            // The choice a row is on; -1 for a value that is none of them (*other).
            int current(const ps2x::SettingRow &row, std::string *other = nullptr) const
            {
                const auto found = values.find(row.key);
                if (found == values.end() || found->second.empty())
                    return static_cast<int>(std::min(row.otherwise, row.choices.size() - 1u));
                const int choice = ps2x::settingChoice(row, found->second);
                if (choice < 0 && other)
                    *other = found->second;
                return choice;
            }

            std::string valueText(const char *key) const
            {
                for (const ps2x::SettingRow &row : rows)
                    if (row.key == key)
                    {
                        std::string other;
                        const int choice = current(row, &other);
                        std::string text = choice >= 0 ? tr(row.choices[static_cast<size_t>(choice)].text.c_str()) : other;
                        const size_t bracket = text.find(" (");
                        if (bracket != std::string::npos)
                            text.resize(bracket);
                        return text;
                    }
                return {};
            }

            std::string bindingKey(size_t i) const { return std::string("input.") + bindings[i].key; }

            std::string bindingValue(size_t i) const
            {
                const auto found = values.find(bindingKey(i));
                return found == values.end() ? bindings[i].otherwise : found->second;
            }

            // The keys a binding goes back to: the shipped settings file's,
            // else the runtime's own.
            std::string bindingDefault(size_t i) const
            {
                const std::string shipped = ps2x::settingShipped(bindingKey(i));
                return shipped.empty() ? bindings[i].otherwise : shipped;
            }

            // ---- the title's side: the menu, the footer ------------------

            bool working() const
            {
#if defined(PS2X_LAUNCHER_UPDATES)
                return job && job->running();
#else
                return false;
#endif
            }

            float panelIn() const
            {
                return panel == Panel::None ? 0.0f : easeOut(static_cast<float>(now - panelAt) / kPanelSlide);
            }

            void openPanel(Panel which)
            {
                panel = which;
                panelAt = now;
                focusPanel = ImGui::GetIO().NavVisible;
            }

            void takeFocus()
            {
                if (!focusPanel)
                    return;
                ImGui::SetKeyboardFocusHere();
                focusPanel = false;
            }

            std::string settingsSummary() const
            {
                std::vector<std::string> parts;
                for (const char *key : {"display.resolution", "display.aspect", "display.fullscreen"})
                    if (const std::string text = valueText(key); !text.empty())
                        parts.push_back(text);
                return joined(parts);
            }

            // the accent bar of a menu entry, grown in from the middle by `a`
            void entryBar(ImDrawList *draw, float x, float middle, float height, float a)
            {
                const float bar = height * 0.8f * a;
                if (a > 0.01f)
                    draw->AddRectFilled(ImVec2(x - px(14), middle - bar / 2), ImVec2(x - px(11), middle + bar / 2), accent);
            }

            // Play, the menu's big first entry, with its mark
            bool playItem(float y, bool enabled)
            {
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const float x = px(72), height = px(64);
                ImGui::SetCursorScreenPos(ImVec2(x - px(20), y));
                ImGui::BeginDisabled(!enabled);
                const bool pressed = hit("##play", ImVec2(px(420), height)) && cooldown == 0;
                const bool hot = enabled && hotItem();
                ImGui::EndDisabled();
                float &a = animOf(ImGui::GetItemID());
                approach(a, hot ? 1.0f : 0.0f, 16.0f);
                const char *play = tr("Play");
                const ImVec2 size = textSize(F.display, 34, play);
                const float textX = x + px(12) * a, textY = y + (height - size.y) / 2, middle = textY + size.y / 2;
                entryBar(draw, x, middle, size.y, a);
                const float r = px(9);
                const ImVec2 centre(textX + r * 0.6f, middle);
                draw->AddTriangleFilled(ImVec2(centre.x - r * 0.55f, centre.y - r), ImVec2(centre.x - r * 0.55f, centre.y + r),
                                        ImVec2(centre.x + r, centre.y), mix(accent, accentBright, a));
                draw->AddText(F.display, px(34), ImVec2(textX + px(28), textY),
                              enabled ? mix(kText, IM_COL32(255, 255, 255, 255), a) : alpha(kText, 0.3f), play);
                return pressed && enabled;
            }

            // one of the other entries, with a line under it (`sub`); true when chosen
            bool menuItem(const char *id, const char *name, const char *sub, float y, bool active, bool enabled)
            {
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const float x = px(72), height = px(52);
                ImGui::SetCursorScreenPos(ImVec2(x - px(20), y));
                ImGui::BeginDisabled(!enabled);
                const bool pressed = hit(id, ImVec2(px(420), height)) && cooldown == 0;
                const bool hot = enabled && hotItem();
                ImGui::EndDisabled();
                float &a = animOf(ImGui::GetItemID());
                approach(a, hot || active ? 1.0f : 0.0f, 16.0f);
                const ImVec2 size = textSize(F.medium, 22, name);
                const float textX = x + px(12) * a, textY = y + (sub ? px(4) : (height - size.y) / 2);
                entryBar(draw, x, textY + size.y / 2, size.y, a);
                draw->AddText(F.medium, px(22), ImVec2(textX, textY),
                              enabled ? mix(alpha(kText, 0.72f), kText, a) : alpha(kText, 0.3f), name);
                if (sub && *sub)
                    draw->AddText(F.regular, px(13), ImVec2(textX, textY + size.y + px(1)), alpha(kDim, 0.65f + 0.35f * a),
                                  sub);
                return pressed && enabled;
            }

            int menu()
            {
                float y = H * 0.36f;
                int result = kGoOn;
                if (playItem(y, !working()))
                    result = kPlay;
                // Enter, or a pad's confirm button, plays straight away when
                // nothing shows the focus yet (ImGui's first press only shows it)
                if (!ImGui::GetIO().NavVisible && panel == Panel::None && !working() && capture < 0 && cooldown == 0 &&
                    confirmPressed())
                    result = kPlay;
                y += px(84);
                if (refocus == Panel::Settings)
                {
                    ImGui::SetKeyboardFocusHere();
                    refocus = Panel::None;
                }
                if (menuItem("##settings", tr("Settings"), settingsSummary().c_str(), y, panel == Panel::Settings, true))
                {
                    if (panel != Panel::Settings)
                        openPanel(Panel::Settings);
                    else if (!working()) // its own entry again: closed
                        panel = Panel::None;
                }
                // Achievements, where the game has a list: how many are unlocked under it
                if (achievements.listed)
                {
                    y += px(62);
                    if (refocus == Panel::Achievements)
                    {
                        ImGui::SetKeyboardFocusHere();
                        refocus = Panel::None;
                    }
                    if (menuItem("##achievements", tr("Achievements"), achievements.summary().c_str(), y,
                                 panel == Panel::Achievements, true))
                    {
                        if (panel != Panel::Achievements)
                        {
                            achievements.read(); // what a game played meanwhile unlocked
                            openPanel(Panel::Achievements);
                        }
                        else if (!working()) // its own entry again: closed
                            panel = Panel::None;
                    }
                }
                y += px(62);
                if (menuItem("##quit", tr("Quit"), nullptr, y, false, !working()))
                    result = kQuit;
                return result;
            }

            // a word of the footer that is pressed like a link; true when it is
            bool footerLink(const char *id, const char *text, float x, float y, ImU32 colour, bool enabled, float *width)
            {
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const ImVec2 size = textSize(F.semibold, 13, text);
                ImGui::SetCursorScreenPos(ImVec2(x - px(6), y - px(4)));
                ImGui::BeginDisabled(!enabled);
                const bool pressed = hit(id, ImVec2(size.x + px(12), size.y + px(8)));
                const bool hot = enabled && hotItem();
                ImGui::EndDisabled();
                draw->AddText(F.semibold, px(13), ImVec2(x, y), !enabled ? alpha(kDim, 0.4f) : hot ? kText : colour, text);
                if (hot)
                    draw->AddLine(ImVec2(x, y + size.y + px(1)), ImVec2(x + size.x, y + size.y + px(1)), accent, px(1.5f));
                *width = size.x;
                return pressed && cooldown == 0 && enabled;
            }

            int footer()
            {
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const float y = H - px(52);
                const std::string version = trf("Version {1}", game().version);
                draw->AddText(F.regular, px(13), ImVec2(px(72), y), alpha(kDim, 0.8f), version.c_str());
                float x = px(72) + textSize(F.regular, 13, version.c_str()).x + px(26), width = 0;
#if defined(PS2X_LAUNCHER_UPDATES)
                if (updateFound) // a newer release: its Update panel
                {
                    draw->AddCircleFilled(ImVec2(x + px(3), y + textSize(F.semibold, 13, "U").y / 2), px(3.5f), accentBright);
                    if (footerLink("##update", trf("Update to {1}", check.release.label).c_str(), x + px(14), y, accentBright,
                                   true, &width))
                        openPanel(Panel::Update);
                    x += width + px(14) + px(26);
                }
#endif
                // Game Files: the setup, for the disc
                const int result =
                    footerLink("##gamefiles", tr("Game Files"), x, y, alpha(kDim, 0.9f), !working(), &width) ? kOtherPage
                                                                                                               : kGoOn;
                // Credits, where the game names any: whose work the port is built on
                if (!game().credits.empty())
                {
                    x += width + px(26);
                    if (refocus == Panel::Credits)
                    {
                        ImGui::SetKeyboardFocusHere();
                        refocus = Panel::None;
                    }
                    if (footerLink("##credits", tr("Credits"), x, y, alpha(kDim, 0.9f), !working(), &width))
                    {
                        if (panel != Panel::Credits)
                            openPanel(Panel::Credits);
                        else // its own word again: closed
                            panel = Panel::None;
                    }
                }
                footerLinks(y);
                return result;
            }

            // a link at the footer's right, ending at `right`: its icon and its
            // name, the page opened in the browser; its left edge comes back
            float iconLink(const char *id, const Art &icon, const char *name, const char *url, float right, float y)
            {
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const ImVec2 size = textSize(F.semibold, 13, name);
                const float side = icon.set() ? icon.width : 0.0f, gap = icon.set() ? px(7) : 0.0f;
                const ImVec2 at(std::floor(right - side - gap - size.x), y);
                ImGui::SetCursorScreenPos(ImVec2(at.x - px(6), at.y - px(4)));
                const bool pressed = hit(id, ImVec2(side + gap + size.x + px(12), size.y + px(8)));
                const bool hot = hotItem();
                const ImU32 colour = hot ? kText : alpha(kDim, 0.9f);
                if (icon.set())
                {
                    const float top = std::floor(at.y + (size.y - side) / 2);
                    draw->AddImage(icon.texture, ImVec2(at.x, top), ImVec2(at.x + side, top + side), ImVec2(0, 0),
                                   ImVec2(1, 1), colour);
                }
                const float textX = at.x + side + gap;
                draw->AddText(F.semibold, px(13), ImVec2(textX, at.y), colour, name);
                if (hot)
                    draw->AddLine(ImVec2(textX, at.y + size.y + px(1)), ImVec2(textX + size.x, at.y + size.y + px(1)), accent,
                                  px(1.5f));
                if (pressed && cooldown == 0)
                    openLink(url);
                return at.x;
            }

            // The links the game gives, at the footer's right: the port's page
            // on GitHub, and its author's on Ko-fi after it.
            void footerLinks(float y)
            {
                const Game &g = game();
                if (!*g.githubUrl && !*g.kofiUrl)
                    return;
                if (!iconsMade)
                {
                    iconsMade = true;
                    const int size = std::clamp(static_cast<int>(std::lround(px(16))), 12, 128);
                    iconGithub = makeArt(outlinePicture(kIconGithubXY, kIconGithubCounts,
                                                        static_cast<int>(std::size(kIconGithubCounts)), size));
                    iconKofi = makeArt(
                        outlinePicture(kIconKofiXY, kIconKofiCounts, static_cast<int>(std::size(kIconKofiCounts)), size));
                }
                float right = W - px(56);
                if (*g.kofiUrl)
                    right = iconLink("##kofi", iconKofi, "Ko-fi", g.kofiUrl, right, y) - px(26);
                if (*g.githubUrl)
                    iconLink("##github", iconGithub, "GitHub", g.githubUrl, right, y);
            }

            // ---- the Credits panel ---------------------------------------

            // Whose work the port is built on, as the game names it
            // (Game::credits), in two columns: a name, what it does here and
            // its owner's line. The game's note is at the panel's foot. The
            // game's words, in the player's language where its catalogue
            // has them.
            void creditsPanel(ImVec2 body, ImVec2 size)
            {
                const std::vector<Credit> &credits = game().credits;
                const char *note = tr(game().creditsNote);
                float foot = 0;
                if (*note)
                {
                    // Two lines fit below the foot's rule; a note that takes
                    // more, as one may in another language, has the rule
                    // higher and the columns that much shorter.
                    const float height = textSize(F.regular, 13, note, size.x).y;
                    const float more = std::max(0.0f, height - px(36));
                    foot = px(64) + more;
                    ImDrawList *draw = ImGui::GetWindowDrawList();
                    const float y = body.y + size.y - px(44) - more;
                    draw->AddLine(ImVec2(body.x, y - px(16)), ImVec2(body.x + size.x, y - px(16)), kLine);
                    // from the foot's top; centred on it once it is longer than the two lines that fit below there
                    draw->AddText(F.regular, px(13),
                                  ImVec2(body.x, more > 0 ? y : std::min(y + px(4), y + (px(40) - height) / 2)), kDim, note,
                                  nullptr, size.x);
                }
                const int count = static_cast<int>(credits.size()), half = (count + 1) / 2;
                const float gap = px(28), width = (size.x - gap) / 2;
                for (int column = 0; column < 2; ++column)
                {
                    ImGui::SetCursorScreenPos(ImVec2(body.x + static_cast<float>(column) * (width + gap), body.y));
                    ImGui::BeginChild(column ? "##credits1" : "##credits0", ImVec2(width, size.y - foot), ImGuiChildFlags_None,
                                      ImGuiWindowFlags_NoBackground);
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, px(3)));
                    for (int i = column ? half : 0; i < (column ? count : half); ++i)
                    {
                        const Credit &credit = credits[static_cast<size_t>(i)];
                        para(F.semibold, 15, kText, tr(credit.name));
                        if (*credit.role)
                            para(F.regular, 13, kDim, tr(credit.role));
                        if (*credit.owner)
                            para(F.regular, 12, kFaint, tr(credit.owner));
                        ImGui::Dummy(ImVec2(0, px(11)));
                    }
                    ImGui::PopStyleVar();
                    ImGui::EndChild();
                }
            }

            // ---- the Settings panel --------------------------------------

            // Left or Right for the focused row `id`: -1, 1, or 0 for
            // neither. The row owns the keys meanwhile, so ImGui's navigation
            // (which reads only keys nobody owns) does not move the focus away.
            int stepDirection(ImGuiID id)
            {
                static const ImGuiKey less[] = {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft};
                static const ImGuiKey more[] = {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight};
                for (const ImGuiKey key : less)
                    ImGui::SetKeyOwner(key, id);
                for (const ImGuiKey key : more)
                    ImGui::SetKeyOwner(key, id);
                for (const ImGuiKey key : less)
                    if (ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, id))
                        return -1;
                for (const ImGuiKey key : more)
                    if (ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, id))
                        return 1;
                return 0;
            }

            void settingRow(const ps2x::SettingRow &row)
            {
                ImGui::PushID(row.key.c_str());
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const float width = ImGui::GetContentRegionAvail().x;
                const float boxWidth = px(250); // the value's box, at the right
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float boxX = at.x + width - boxWidth - px(10), wordsWidth = boxX - at.x - px(34);
                const char *description = tr(row.description.c_str());
                const ImVec2 words = textSize(F.regular, 13, description, wordsWidth);
                const float height = std::max(px(62), px(33) + words.y + px(13));
                hit("##row", ImVec2(width, height));
                const bool hot = hotItem();
                float &a = animOf(ImGui::GetItemID());
                approach(a, hot ? 1.0f : 0.0f);
                int direction = 0;
                if (ImGui::IsItemClicked() && cooldown == 0) // the left arrow steps back, anywhere else on
                {
                    const float mouse = ImGui::GetIO().MousePos.x;
                    direction = mouse >= boxX && mouse < boxX + px(40) ? -1 : 1;
                }
                if (!direction && ImGui::IsItemFocused() && cooldown == 0)
                {
                    direction = stepDirection(ImGui::GetItemID());
                    if (!direction && ImGui::IsItemActivated() && !ImGui::IsMouseClicked(0))
                        direction = 1; // Enter, Space, a pad's confirm
                }
                draw->AddRectFilled(at, at + ImVec2(width, height), IM_COL32(255, 255, 255, static_cast<int>(10 * a)), px(10));
                draw->AddText(F.semibold, px(15), ImVec2(at.x + px(14), at.y + px(11)), kText,
                              fitLine(F.semibold, 15, tr(row.label.c_str()), wordsWidth + px(10)).c_str());
                draw->AddText(F.regular, px(13), ImVec2(at.x + px(14), at.y + px(33)), kDim, description, nullptr, wordsWidth);
                // the value between two arrows, cut short where it is too long for them
                std::string other;
                const int chosen = current(row, &other);
                const std::string value =
                    fitLine(F.medium, 15,
                            chosen >= 0 ? std::string(tr(row.choices[static_cast<size_t>(chosen)].text.c_str()))
                                        : trf("Custom ({1})", other),
                            boxWidth - px(64));
                const float middle = at.y + height / 2;
                const ImVec2 box0(boxX, middle - px(17)), box1(boxX + boxWidth, middle + px(17));
                draw->AddRectFilled(box0, box1, IM_COL32(255, 255, 255, static_cast<int>(12 + 10 * a)), px(9));
                const ImVec2 valueSize = textSize(F.medium, 15, value.c_str());
                draw->AddText(F.medium, px(15), ImVec2(boxX + (boxWidth - valueSize.x) / 2, middle - valueSize.y / 2), kText,
                              value.c_str());
                const auto chevron = [&](float x, float towards) // pointing the way it steps
                {
                    const float r = px(4.5f);
                    const ImVec2 points[3] = {ImVec2(x - r * 0.5f * towards, middle - r), ImVec2(x + r * 0.5f * towards, middle),
                                              ImVec2(x - r * 0.5f * towards, middle + r)};
                    draw->AddPolyline(points, 3, alpha(kText, 0.45f + 0.5f * a), 0, px(1.8f));
                };
                chevron(boxX + px(20), -1.0f);
                chevron(boxX + boxWidth - px(20), 1.0f);
                // the dots: where the value is among the choices
                const int count = static_cast<int>(row.choices.size());
                if (count > 1 && count <= 12)
                {
                    const float gap = px(7), first = boxX + boxWidth / 2 - static_cast<float>(count - 1) * gap / 2;
                    for (int i = 0; i < count; ++i)
                        draw->AddCircleFilled(ImVec2(first + gap * static_cast<float>(i), box1.y + px(6)), px(1.6f),
                                              i == chosen ? accentBright : IM_COL32(255, 255, 255, 40));
                }
                if (direction && count > 1)
                {
                    const int next = chosen < 0 ? (direction > 0 ? 0 : count - 1) : (chosen + direction + count) % count;
                    save({{row.key, row.choices[static_cast<size_t>(next)].value}});
                }
                ImGui::PopID();
            }

            // a key's word as a cap; the x after it comes back
            float keyCap(ImDrawList *draw, float x, float top, float height, const std::string &word)
            {
                const ImVec2 size = textSize(F.semibold, 13, word.c_str());
                const ImVec2 from(x, top + height / 2 - px(13)), to(x + size.x + px(20), top + height / 2 + px(13));
                draw->AddRectFilled(from, to, IM_COL32(255, 255, 255, 22), px(6));
                draw->AddRect(from, to, IM_COL32(255, 255, 255, 30), px(6));
                draw->AddText(F.semibold, px(13), ImVec2(x + px(10), top + (height - size.y) / 2), kText, word.c_str());
                return to.x + px(8);
            }

            void startCapture(int binding, bool adds)
            {
                capture = binding;
                captureAdds = adds;
                captureFrames = 0;
                captureByMouse = ImGui::GetIO().MouseReleased[0] || ImGui::IsMouseDown(0);
                captureAt = now;
                // the keys go to the binding, not to moving about
                ImGui::GetIO().ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
            }

            void bindingRow(int i)
            {
                // Add and Reset at the row's end, as wide as the longer word
                // needs, and the gap before each
                // TRANSLATORS: A small button: one more key for a button of the pad. Also the setup's button
                // that adds the path typed. Keep it short.
                const char *add = tr("Add"), *reset = tr("Reset");
                const float kSideWidth =
                    std::max(64.0f, (std::max(textSize(F.semibold, 13, add).x, textSize(F.semibold, 13, reset).x) + px(16)) / s);
                const float kGap = 6;
                const Ps2xInputBinding &binding = bindings[i];
                const std::string key = bindingKey(static_cast<size_t>(i));
                const std::string name = fitLine(F.medium, 14, tr(binding.label), keysColumn - px(22));
                ImGui::PushID(binding.key);
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const float width = ImGui::GetContentRegionAvail().x - px(2 * (kSideWidth + kGap)), height = px(44);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const bool pressed = hit("##bind", ImVec2(width, height));
                const bool hot = hotItem();
                float &a = animOf(ImGui::GetItemID());
                approach(a, hot || capture == i ? 1.0f : 0.0f);
                if (pressed && cooldown == 0 && capture < 0)
                    startCapture(i, false); // the next key pressed is the binding (pollCapture)
                draw->AddRectFilled(at, at + ImVec2(width, height), IM_COL32(255, 255, 255, static_cast<int>(9 * a)), px(9));
                if (capture == i)
                    draw->AddRect(at, at + ImVec2(width, height), alpha(accentBright, 0.9f), px(9), 0, px(1.5f));
                const ImVec2 nameSize = textSize(F.medium, 14, name.c_str());
                draw->AddText(F.medium, px(14), ImVec2(at.x + px(14), at.y + (height - nameSize.y) / 2), kText, name.c_str());
                // the keys, as caps
                float x = at.x + keysColumn;
                const std::vector<std::string> words = keyWords(bindingValue(static_cast<size_t>(i)));
                if (capture != i || captureAdds)
                    for (const std::string &word : words)
                        x = keyCap(draw, x, at.y, height, keyShown(word));
                if (capture == i)
                {
                    // (Add and Reset are not drawn meanwhile: the words may run on into their place.)
                    const std::string ask = fitLine(F.medium, 13, tr("Press a key or a mouse button  \xC2\xB7  Esc cancels"),
                                                    at.x + width + px(2 * (kSideWidth + kGap)) - px(8) - x);
                    const ImVec2 askSize = textSize(F.medium, 13, ask.c_str());
                    draw->AddText(F.medium, px(13), ImVec2(x, at.y + (height - askSize.y) / 2), accentBright, ask.c_str());
                }
                else if (words.empty())
                    draw->AddText(F.regular, px(13), ImVec2(x, at.y + (height - nameSize.y) / 2), kFaint, tr("Not set"));

                // at the row's end: Add, for one more key; Reset, when it is not as it was at first
                const auto side = [&](const char *id, const char *text, bool enabled)
                {
                    ImGui::SameLine(0, px(kGap));
                    const ImVec2 sideAt = ImGui::GetCursorScreenPos();
                    ImGui::BeginDisabled(!enabled);
                    const bool sidePressed = hit(id, ImVec2(px(kSideWidth), height));
                    const bool sideHot = hotItem();
                    ImGui::EndDisabled();
                    if (enabled)
                    {
                        const ImVec2 size = textSize(F.semibold, 13, text);
                        draw->AddText(F.semibold, px(13),
                                      ImVec2(sideAt.x + (px(kSideWidth) - size.x) / 2, sideAt.y + (height - size.y) / 2),
                                      sideHot ? kText : kDim, text);
                    }
                    return sidePressed && enabled && cooldown == 0;
                };
                if (side("##add", add, capture < 0 && !words.empty()))
                    startCapture(i, true);
                const std::string own = bindingDefault(static_cast<size_t>(i));
                if (side("##reset", reset, capture < 0 && values.count(key) != 0 && keyWords(values.at(key)) != keyWords(own)))
                    // TRANSLATORS: {1} is a button of the pad ("Cross reset"): its keys are again as they were at first.
                    save({{key, own}}, trf("{1} reset", tr(binding.label)));
                ImGui::PopID();
            }

            // the key binding being set: the first key or button pressed
            void pollCapture()
            {
                if (capture < 0)
                    return;
                if (++captureFrames < 3)
                    return; // not the click or key that started it
                // (ImGui does not read the pad meanwhile: its back button is asked of the window.)
                const bool stop = backPressed() || padBackPressedNow();
                int key = stop ? 0 : keyPressedNow();
                // The second click of a double click on the row is not the binding.
                if (key == kMouseKeys && captureByMouse && now - captureAt < 0.35)
                    key = 0;
                if (key != 0)
                {
                    const size_t i = static_cast<size_t>(capture);
                    const std::string word = ps2xInputKeyWord(key);
                    std::vector<std::string> words = captureAdds ? keyWords(bindingValue(i)) : std::vector<std::string>();
                    if (std::find(words.begin(), words.end(), word) == words.end())
                        words.push_back(word);
                    std::string bound;
                    for (const std::string &each : words)
                        bound += (bound.empty() ? "" : ", ") + each;
                    save({{bindingKey(i), bound}}, std::string(tr(bindings[i].label)) + ": " + keyShown(word));
                }
                if (key != 0 || stop)
                {
                    capture = -1;
                    cooldown = 6; // the key that ended it does not also press what is under it
                    if (key >= kMouseKeys)
                    {
                        // Nor does the mouse button, however long it is held: what it
                        // went down on is let go of, and nothing is pressed until it is up.
                        ImGui::ClearActiveID();
                        releaseAwaited = true;
                    }
                    ImGuiIO &io = ImGui::GetIO();
                    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
                    io.ClearInputKeys(); // what was held when the pad was switched off is not held still
                }
            }

            void settingsPanel(ImVec2 body, ImVec2 size)
            {
                ImDrawList *draw = ImGui::GetWindowDrawList();
                const int pageCount = static_cast<int>(pages.size());
                // the pages' tabs: L1 / R1 move between them too
                if (capture < 0 && pageCount > 0)
                {
                    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1))
                        page = (page + pageCount - 1) % pageCount;
                    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1))
                        page = (page + 1) % pageCount;
                }
                float x = body.x;
                for (int i = 0; i < pageCount; ++i)
                {
                    const char *name = tr(pages[static_cast<size_t>(i)].c_str());
                    const ImVec2 nameSize = textSize(F.semibold, 14, name);
                    const ImVec2 at(x, body.y), tab(nameSize.x + px(32), px(36));
                    ImGui::SetCursorScreenPos(at);
                    ImGui::PushID(i);
                    if (hit("##tab", tab) && cooldown == 0 && capture < 0)
                        page = i;
                    const bool hot = hotItem();
                    ImGui::PopID();
                    if (i == page)
                        draw->AddRectFilled(at, at + tab, IM_COL32(255, 255, 255, 30), px(18));
                    else if (hot)
                        draw->AddRectFilled(at, at + tab, IM_COL32(255, 255, 255, 12), px(18));
                    draw->AddText(F.semibold, px(14), ImVec2(at.x + px(16), at.y + (tab.y - nameSize.y) / 2),
                                  i == page ? kText : kDim, name);
                    x += tab.x + px(6);
                }
                const float top = px(52);
                ImGui::SetCursorScreenPos(ImVec2(body.x, body.y + top));
                if (shownPage != page) // a page opens at its top
                    ImGui::SetNextWindowScroll(ImVec2(0, 0));
                shownPage = page;
                ImGui::BeginChild("##settings", ImVec2(size.x, size.y - top), ImGuiChildFlags_NavFlattened,
                                  ImGuiWindowFlags_NoBackground);
                const std::string &pageName = pages[static_cast<size_t>(page)]; // its English name: what the lines have
                const bool controls = pageName == "Controls";
                takeFocus();
                std::vector<const ps2x::SettingRow *> list;
                for (const ps2x::SettingRow &row : rows)
                    if (row.page == pageName && row.choices.size() > 1)
                        list.push_back(&row);
                for (const ps2x::SettingRow *row : list)
                    settingRow(*row);
                if (controls)
                {
                    ImGui::Dummy(ImVec2(0, px(14)));
                    label(F.semibold, 13, kDim, tr("KEYBOARD AND MOUSE"));
                    para(F.regular, 13, kFaint,
                         tr("Click a row, then press the key or mouse button for it; Add gives it one more. The keys stand "
                            "for the PlayStation 2 pad's buttons, so the game's own button settings still apply. A "
                            "controller needs no setting."));
                    ImGui::Dummy(ImVec2(0, px(6)));
                    // The keys begin where the longest of the buttons' names
                    // ends: further right in a language whose names are longer.
                    keysColumn = px(190);
                    for (size_t i = 0; i < bindingCount; ++i)
                        keysColumn = std::max(keysColumn, textSize(F.medium, 14, tr(bindings[i].label)).x + px(32));
                    keysColumn = std::min(keysColumn, px(280));
                    for (int i = 0; i < static_cast<int>(bindingCount); ++i)
                        bindingRow(i);
                }
                ImGui::Dummy(ImVec2(0, px(14)));
                if (button(tr("Restore Defaults"), 0, ButtonKind::Quiet, capture < 0))
                {
                    std::vector<std::pair<std::string, std::string>> defaults;
                    for (const ps2x::SettingRow *row : list)
                        defaults.emplace_back(row->key, row->choices[ps2x::settingDefault(*row)].value);
                    if (controls)
                        for (size_t i = 0; i < bindingCount; ++i)
                            defaults.emplace_back(bindingKey(i), bindingDefault(i));
                    save(defaults, tr("Defaults restored"));
                }
                ImGui::Dummy(ImVec2(0, px(8)));
                ImGui::EndChild();
            }

            // ---- updates -------------------------------------------------

#if defined(PS2X_LAUNCHER_UPDATES)
            void startUpdates()
            {
                const Game &g = game();
                if (!updatesSupported() || !*g.repository)
                    return;
                target.repository = g.repository;
                target.assetSuffix = "-win64.zip";
                target.version = g.version;
                target.program = std::string(g.program) + ".exe";
                target.envPrefix = g.environment;
                target.keep = {"game/"};
                target.keepIfPresent = {"settings.ini"};
                programDir = updateProgramDir();
                std::string from;
                if (updateCleanup(target, programDir, &from))
                    say(trf("Updated from {1} to {2}", from, g.version));
                if (updatesByOtherLauncher())
                {
                    std::fprintf(stderr,
                                 "[update] RECOMPLAUNCHER is set: that launcher updates the game, no check here\n");
                    return;
                }
                // A build from an untagged tree has no release to be older than, and asks for none.
                if (ps2x::settingOn(environmentName("UPDATE_CHECK").c_str(), "launcher.updates", true) &&
                    isReleaseVersion(updateCurrentVersion(target)))
                    check.start(target);
            }

            void startUpdate()
            {
                job = std::make_unique<UpdateJob>();
                job->start(target, programDir, check.release);
            }

            // The check's answer, and the install's end: a finished install
            // starts the new program and closes this one (*result).
            void pollUpdate(int *result)
            {
                if (check.collect() && check.found)
                {
                    updateFound = true;
                    updateNotes = noteLines(check.release.notes);
                    // TRANSLATORS: {1} is a version ("0.2.0 alpha is out"); Update is the word at the foot of the
                    // launcher that opens the Update panel.
                    say(trf("{1} is out: Update, at the bottom", check.release.label));
                    if (tests.update)
                    {
                        openPanel(Panel::Update);
                        startUpdate();
                    }
                }
                if (job && job->collect())
                {
                    if (job->ok && tests.update)
                    {
                        // The program restarted takes this one's environment:
                        // it is to close by itself, without a check of its
                        // own, and save its window apart from this one's.
                        setEnvironment("LAUNCHER_AUTO", "quit");
                        setEnvironment("UPDATE_CHECK", "0");
                        if (!tests.grab.empty())
                            setEnvironment("LAUNCHER_GRAB", (tests.grab + "_after").c_str());
                    }
                    if (job->ok && updateRestart(target, programDir))
                        *result = kQuit;
                    else if (tests.update)
                    {
                        std::fprintf(stderr, "[launcher] update %s\n",
                                     job->ok ? "installed, not restarted" : job->error.c_str());
                        *result = kQuit;
                    }
                }
            }

            void updatePanel(ImVec2 body, ImVec2 size)
            {
                const Release &release = check.release;
                if (job && (job->running() || job->ok))
                {
                    ImGui::SetCursorScreenPos(body);
                    ImGui::BeginChild("##updating", size, ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
                    if (job->ok) // installed, but the new one could not be started
                    {
                        label(F.semibold, 19, kText, tr("Installed"));
                        ImGui::Dummy(ImVec2(0, px(6)));
                        para(F.regular, 14, kDim,
                             trf("Close the launcher and start {1} again to play {2}.", target.program, release.label).c_str());
                    }
                    else
                    {
                        const int step = job->step;
                        const uint64_t done = job->done, total = job->total;
                        label(F.semibold, 19, kText, (job->what() + "...").c_str());
                        ImGui::Dummy(ImVec2(0, px(14)));
                        progress(total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.0f);
                        ImGui::Dummy(ImVec2(0, px(8)));
                        para(F.regular, 13, kDim,
                             (step == UpdateJob::kInstalling || step == UpdateJob::kUnpacking
                                  ? trf("{1} of {2} files", done, total)
                                  : step == UpdateJob::kChecking ? std::string(tr("Its SHA-256 against the one GitHub lists"))
                                                                 : trf("{1} of {2}", sizeText(done), sizeText(total)))
                                 .c_str());
                        ImGui::Dummy(ImVec2(0, px(14)));
                        if (step < UpdateJob::kInstalling)
                        {
                            takeFocus();
                            if (button(job->cancel ? tr("Cancelling...") : tr("Cancel"), 0, ButtonKind::Quiet, !job->cancel))
                                job->cancel = true;
                        }
                        else
                            para(F.regular, 13, kFaint, tr("The launcher starts again when it is done."));
                    }
                    ImGui::EndChild();
                    return;
                }
                // the offer, with a failed try's reason
                const float y = body.y + size.y - px(44);
                ImDrawList *draw = ImGui::GetWindowDrawList();
                draw->AddLine(ImVec2(body.x, y - px(16)), ImVec2(body.x + size.x, y - px(16)), kLine);
                ImGui::SetCursorScreenPos(ImVec2(body.x, y));
                takeFocus();
                if (button(tr("Install Update"), 0, ButtonKind::Main))
                    startUpdate();
                ImGui::SameLine(0, px(10));
                if (button(tr("Release Page"), 0))
                    openInBrowser(release.page);
                const float after = ImGui::GetItemRectMax().x + px(18);
                // beside the buttons, about their middle: two lines in English, more where the words are longer
                const char *stays =
                    tr("Your game, saves and settings stay as they are. The launcher starts again when it is done.");
                const float staysHeight = textSize(F.regular, 13, stays, body.x + size.x - after).y;
                draw->AddText(F.regular, px(13), ImVec2(after, std::min(y + px(4), y + (px(40) - staysHeight) / 2)), kDim, stays,
                              nullptr, body.x + size.x - after);
                ImGui::SetCursorScreenPos(body);
                ImGui::BeginChild("##update", ImVec2(size.x, size.y - px(64)), ImGuiChildFlags_NavFlattened,
                                  ImGuiWindowFlags_NoBackground);
                label(F.semibold, 19, kText, (productName() + " " + release.label).c_str());
                std::vector<std::string> about;
                if (!release.date.empty())
                    about.push_back(trf("Released {1}", release.date));
                // TRANSLATORS: Of a release, after its date: how much there is to download ("31 MB download").
                if (release.size)
                    about.push_back(trf("{1} download", sizeText(release.size)));
                // TRANSLATORS: After that, the version the player has now ("you have 0.1.0 alpha").
                about.push_back(trf("you have {1}", game().version));
                para(F.regular, 13, kDim, joined(about).c_str());
                if (job && !job->error.empty())
                {
                    ImGui::Dummy(ImVec2(0, px(6)));
                    para(F.medium, 14, job->cancel ? kDim : kErr, job->error.c_str());
                    if (job->changed)
                        para(F.regular, 13, kWarn, tr("Unzip the release from its page into this folder to finish."));
                }
                ImGui::Dummy(ImVec2(0, px(10)));
                for (const NoteLine &note : updateNotes)
                {
                    if (note.heading)
                    {
                        ImGui::Dummy(ImVec2(0, px(6)));
                        label(F.semibold, 15, kText, note.text.c_str());
                    }
                    else
                        para(F.regular, 13, note.item ? alpha(kText, 0.82f) : kDim,
                             (note.item ? "\xE2\x80\xA2  " + note.text : note.text).c_str());
                    ImGui::Dummy(ImVec2(0, px(3)));
                }
                ImGui::EndChild();
            }
#else
            void startUpdates() {}
            void pollUpdate(int *) {}
            void updatePanel(ImVec2, ImVec2) {}
#endif

            // ---- the frame -----------------------------------------------

            int frame() override
            {
                beginFrame();
                if (releaseAwaited)
                {
                    if (ImGui::IsAnyMouseDown())
                        cooldown = std::max(cooldown, 2);
                    else
                        releaseAwaited = false;
                }
                pressTestKeys();
                pollCapture();
                int restart = kGoOn;
                pollUpdate(&restart);

                backdrop(shared.art, shared.artShown(), shared.language.open ? 1.0f : panelIn());
                beginWindow("##launcher");
                title();
                // The first start's question, in the place of all else: the
                // Settings' line then shows what was answered.
                if (shared.language.open)
                {
                    if (shared.language.draw(*this))
                        values[kLanguageKey] = shared.language.chosen;
                    ImGui::End();
                    toastDraw();
                    return testStep(restart);
                }
                int result = menu();
                if (const int chosen = footer(); chosen != kGoOn)
                    result = chosen;
                if (restart != kGoOn)
                    result = restart;

                if (panel == Panel::Achievements)
                {
                    // Drawn by its own source (ui/achievements_panel.cpp); closed as the others are.
                    ImVec2 body, size;
                    const bool close =
                        panelFrame(tr("Achievements"), tr("What there is to do in the game, and what you have done."),
                                   panelIn(), true, &body, &size);
                    achievements.draw(*this, body, size, focusPanel);
                    focusPanel = false;
                    if ((close || (backPressed() && cooldown == 0)) && !working())
                    {
                        if (ImGui::GetIO().NavVisible)
                            refocus = panel;
                        panel = Panel::None;
                    }
                }
                else if (panel != Panel::None)
                {
                    ImVec2 body, size;
                    const bool settings = panel == Panel::Settings, credits = panel == Panel::Credits;
                    const std::string sub =
                        settings ? trf("Saved to {1} as you change them; used at the next start.", ps2x::settingsPath())
                        : credits ? tr("The work this port is built on.")
                                  : tr("A newer release of the port, from its GitHub page.");
                    const bool close =
                        panelFrame(settings ? tr("Settings") : credits ? tr("Credits") : trc("heading", "Update"), sub.c_str(),
                                   panelIn(), true, &body, &size);
                    if (settings)
                        settingsPanel(body, size);
                    else if (credits)
                    {
                        creditsPanel(body, size);
                        focusPanel = false; // nothing in it takes the focus
                    }
                    else
                        updatePanel(body, size);
                    const bool back = backPressed() && capture < 0 && cooldown == 0;
                    if ((close || back) && !working() && capture < 0)
                    {
                        if (ImGui::GetIO().NavVisible)
                            refocus = panel;
                        panel = Panel::None;
                        focusPanel = false;
                    }
                }
                ImGui::End();
                toastDraw();
                return testStep(result);
            }

            // ---- tests (the top of this file) ----------------------------

            void readTestEnvironment()
            {
                if (const char *prefix = environment("LAUNCHER_GRAB"))
                    tests.grab = prefix;
                if (const char *automatic = environment("LAUNCHER_AUTO"))
                {
                    tests.quit = std::strcmp(automatic, "quit") == 0;
                    tests.play = std::strcmp(automatic, "play") == 0;
                    tests.update = std::strcmp(automatic, "update") == 0;
                }
                if (const char *open = environment("LAUNCHER_OPEN"))
                {
                    panel = std::strncmp(open, "settings", 8) == 0 ? Panel::Settings
                            : std::strncmp(open, "update", 6) == 0 ? Panel::Update
                            : std::strncmp(open, "credits", 7) == 0 && !game().credits.empty() ? Panel::Credits
                                                                                               : Panel::None;
                    if (const char *colon = std::strchr(open, ':'))
                        page = std::clamp(std::atoi(colon + 1), 0, static_cast<int>(pages.size()) - 1);
                    if (std::strncmp(open, "achievements", 12) == 0 && achievements.listed)
                    {
                        panel = Panel::Achievements;
                        if (const char *colon = std::strchr(open, ':'))
                            achievements.filter = std::clamp(std::atoi(colon + 1), 0, 2);
                    }
                }
                static const struct
                {
                    const char *name;
                    ImGuiKey key;
                } names[] = {{"Up", ImGuiKey_UpArrow},       {"Down", ImGuiKey_DownArrow}, {"Left", ImGuiKey_LeftArrow},
                             {"Right", ImGuiKey_RightArrow}, {"Space", ImGuiKey_Space},    {"Enter", ImGuiKey_Enter},
                             {"Esc", ImGuiKey_Escape},       {"Tab", ImGuiKey_Tab},        {"L1", ImGuiKey_GamepadL1},
                             {"R1", ImGuiKey_GamepadR1}};
                if (const char *keys = environment("LAUNCHER_KEYS"))
                    for (const std::string &word : keyWords(keys))
                        for (const auto &name : names)
                            if (word == name.name)
                                tests.keys.push_back(name.key);
            }

            // the keys to press: each down at a frame that is a multiple of 12, up the frame after
            void pressTestKeys()
            {
                if (tests.nextKey >= tests.keys.size() || frames <= 40)
                    return;
                if (frames % 12 == 0)
                    ImGui::GetIO().AddKeyEvent(tests.keys[tests.nextKey], true);
                else if (frames % 12 == 1)
                    ImGui::GetIO().AddKeyEvent(tests.keys[tests.nextKey++], false);
            }

            // the grab once the window has settled; a test's end
            int testStep(int result)
            {
                const int settled = 80 + static_cast<int>(tests.keys.size()) * 12;
                if (!tests.grab.empty() && frames == settled)
                    saveThisFrame(tests.grab + "_0.png");
                if (frames >= settled + 10 && !working())
                {
                    if (tests.quit)
                        result = kQuit;
                    if (tests.play)
                        result = kPlay;
                }
                return result;
            }
        };
    }

    std::unique_ptr<Page> makeLauncher(Shared &shared)
    {
        return std::make_unique<Launcher>(shared);
    }
}
