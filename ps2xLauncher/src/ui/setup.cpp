// The setup's pages (install/install.h does the work). The player adds their
// disc - an .iso, or the folder holding its files, picked or dropped on the
// window - it is checked as it is added, and a light shows what is still
// needed.
//
//   Welcome -> Game Disc -> Install (space check) -> Installing -> Done / Failed
//
// It looks as the launcher does (ui/look.h): the title and the steps on the
// left, the page in a panel on the right.
//
// Tests: <ENVIRONMENT>_SETUP_ADD=<path> adds a file or folder as the buttons
// would; <ENVIRONMENT>_SETUP_AUTO=<n> presses the primary button of the next n
// pages; with <ENVIRONMENT>_SETUP_GRAB=<prefix> every page is saved as
// <prefix>_<n>.png. With <ENVIRONMENT>_LAUNCHER_AUTO=quit as well, the page an
// install ends on is closed once it has been saved: the launcher it closes to
// then quits, and so the test ends by itself.
#include "ui/pages.h"
#include "ui/window.h"
#include "game.h"
#include "install/install.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <future>
#include <mutex>
#include <thread>

namespace ps2x::launcher
{
    namespace
    {
        using namespace look;

        enum class Step { Welcome, Disc, Confirm, Installing, Done, Failed };

        constexpr int kGrabAt = 40; // the frame of a page that a test saves: its widgets have settled

        // A button at the foot of a page.
        struct Choice
        {
            const char *label;
            bool primary = false; // the accent; Enter or a pad's confirm button when nothing shows the focus
            bool enabled = true;
            bool back = false; // Esc or a pad's back button
        };

        struct Setup : Page
        {
            Shared &shared;
            const fs::path base;
            Step step = Step::Welcome;
            bool stepNew = true; // the first frame of a page: its primary button takes the focus
            int stepFrames = 0;
            const double openedAt = ImGui::GetTime();
            Status have;
            Source disc;                    // what the player added
            std::vector<std::string> notes; // why the last files added were refused
            struct Check
            {
                fs::path path;
                std::future<std::pair<Source, std::string>> result;
            };
            std::vector<Check> checks; // files being recognised
            char typed[1024] = "";     // the path field, where there is no picker

            // the install, on its own thread
            std::thread worker;
            std::atomic<bool> cancel{false}, finished{false};
            std::atomic<uint64_t> done{0}, total{1};
            std::mutex whatMutex;
            std::string what, error;
            bool ok = false;
            std::chrono::steady_clock::time_point started;

            // tests (the top of this file)
            int autoLeft = 0, grabs = 0;
            std::string grab;
            bool closeWhenDone = false;

            explicit Setup(Shared &window) : shared(window), base(window.base), have(installed(window.base))
            {
                F = shared.fonts;
                if (const char *count = environment("SETUP_AUTO"))
                    autoLeft = std::atoi(count);
                if (const char *prefix = environment("SETUP_GRAB"))
                    grab = prefix;
                if (const char *path = environment("SETUP_ADD"))
                    add({pathFromUtf8(path)});
                if (const char *automatic = environment("LAUNCHER_AUTO"))
                    closeWhenDone = std::strcmp(automatic, "quit") == 0;
            }

            ~Setup() override
            {
                // the window was closed mid-install: the install stops first
                if (worker.joinable())
                {
                    cancel = true;
                    worker.join();
                }
                for (Check &check : checks)
                    check.result.wait();
            }

            void go(Step next)
            {
                step = next;
                stepNew = true;
                stepFrames = 0;
            }

            // ---- the disc added -----------------------------------------

            void add(const std::vector<fs::path> &paths)
            {
                if (paths.empty())
                    return;
                notes.clear();
                for (const fs::path &path : paths)
                    checks.push_back({path, std::async(std::launch::async, [path]
                                                       {
                                                           Source source;
                                                           std::string err;
                                                           try
                                                           {
                                                               if (!identify(path, &source, &err))
                                                                   source = Source();
                                                           }
                                                           catch (const std::exception &thrown)
                                                           {
                                                               source = Source();
                                                               err = thrown.what();
                                                           }
                                                           return std::make_pair(source, err);
                                                       })});
            }

            void pollChecks()
            {
                for (size_t i = 0; i < checks.size();)
                {
                    if (checks[i].result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    {
                        ++i;
                        continue;
                    }
                    auto [source, err] = checks[i].result.get();
                    const fs::path &path = checks[i].path;
                    if (source.set())
                        disc = source;
                    else
                        notes.push_back(utf8(path.filename().empty() ? path : path.filename()) + ": " + err);
                    checks.erase(checks.begin() + static_cast<std::ptrdiff_t>(i));
                }
            }

            void pollDrops()
            {
                const std::vector<fs::path> dropped = droppedFiles();
                if (dropped.empty() || !(step == Step::Welcome || step == Step::Disc || step == Step::Confirm))
                    return;
                add(dropped);
                if (step == Step::Welcome)
                    go(Step::Disc);
            }

            void addFile()
            {
                add(pickFiles(windowHandle(), (std::string("Add your ") + game().name + " disc image").c_str()));
                forgetInput();
            }

            void addFolder()
            {
                const fs::path folder = pickFolder(windowHandle(), "The folder that holds the disc's files");
                if (!folder.empty())
                    add({folder});
                forgetInput();
            }

            uint64_t spaceShort() const // how many bytes the drive lacks for the disc added; 0 when it has room
            {
                const uint64_t space = freeBytes(base);
                return space != 0 && disc.bytes > space ? disc.bytes - space : 0;
            }

            // ---- pieces --------------------------------------------------

            // what is being checked, and what the last files came to
            void statusLines()
            {
                if (!checks.empty())
                {
                    static const char *const dots[] = {"", ".", "..", "..."};
                    para(F.regular, 14, kDim, (std::string("Checking") + dots[static_cast<int>(now * 3) % 4]).c_str());
                }
                for (const std::string &note : notes)
                    para(F.regular, 14, kErr, note.c_str());
            }

            // a card's title with a pill at its right
            void cardTitle(const char *text, const char *pillText, ImU32 pillColour)
            {
                label(F.semibold, 18, kText, text);
                const ImVec2 at = ImGui::GetItemRectMin();
                pill(ImGui::GetWindowDrawList(), ImVec2(cardX1 - px(18), at.y + px(2)), pillText, pillColour);
            }

            // something the install needs, on the Welcome page: what it is, and how it stands
            void needRow(const char *name, const char *about, const char *state, ImU32 stateColour)
            {
                const float right = wrapRight;
                wrapRight = right - textSize(F.semibold, 12, state).x - px(34); // the name clear of the pill
                const ImVec2 at = ImGui::GetCursorScreenPos();
                para(F.semibold, 15, kText, name);
                wrapRight = right;
                para(F.regular, 13, kDim, about);
                pill(ImGui::GetWindowDrawList(), ImVec2(cardX1 - px(18), at.y), state, stateColour);
                ImGui::Dummy(ImVec2(0, px(7)));
            }

            // ---- the pages -----------------------------------------------

            void pageWelcome()
            {
                const Game &g = game();
                cardBegin();
                const std::string discAbout = std::string("The ") + g.release + " release (" + g.serial +
                                              "): an .iso image of the disc, or the folder holding its files.";
                if (disc.set())
                    needRow("The game disc", discAbout.c_str(), "Added", kOk);
                else if (have.disc)
                    needRow("The game disc", discAbout.c_str(), "Installed", kOk);
                else
                    needRow("The game disc", discAbout.c_str(), "Required", kWarn);
                if (!have.ready() || disc.set())
                {
                    const uint64_t space = freeBytes(base);
                    const uint64_t need = disc.set() ? disc.bytes : static_cast<uint64_t>(g.discGigabytes * 1073741824.0);
                    char about[96];
                    std::snprintf(about, sizeof(about), "About %.1f GB on the drive the game is installed to.",
                                  static_cast<double>(need) / 1073741824.0);
                    const std::string free = space ? sizeText(space) + " free" : "Unknown";
                    needRow("Free space", about, free.c_str(), space == 0 ? kFaint : space >= need ? kOk : kWarn);
                }
                cardEnd();
                para(F.regular, 13, kDim,
                     have.ready() ? "Add the disc on the next page to install the game afresh. Your saves and settings are kept."
                                  : "Nothing is changed in what you add. Your saves are kept if you install again.");
                ImGui::Dummy(ImVec2(0, px(2)));
                pathLine(F.regular, 13, kFaint, have.ready() ? "Installed in " : "Installing to ", base);
            }

            void pageDisc()
            {
                const Game &g = game();
                cardBegin();
                cardTitle("Game disc", disc.set() ? "Added" : have.disc ? "Installed" : "Needed",
                          disc.set() || have.disc ? kOk : kWarn);
                para(F.medium, 13, kDim, (std::string(g.serial) + " \xC2\xB7 the " + g.release + " release").c_str());
                ImGui::Dummy(ImVec2(0, px(4)));
                if (disc.set())
                {
                    pathLine(F.regular, 13, alpha(kText, 0.82f), "", disc.path);
                    para(F.regular, 13, kFaint,
                         (std::string(disc.image ? "Disc image" : "Disc folder") + " \xC2\xB7 " + sizeText(disc.bytes)).c_str());
                }
                else if (have.disc)
                    para(F.regular, 14, alpha(kText, 0.82f), "Installed. Add it again to replace it.");
                else
                    para(F.regular, 14, alpha(kText, 0.82f),
                         (std::string(pickersAvailable() ? "Add the .iso with Add File, or the folder holding the disc's files "
                                                           "(SYSTEM.CNF, "
                                                         : "Enter the path of the .iso, or of the folder holding the disc's "
                                                           "files (SYSTEM.CNF, ") +
                          g.bootFile + (pickersAvailable() ? ", ...) with Add Folder." : ", ...), below."))
                             .c_str());
                cardEnd();
                statusLines();
                para(F.regular, 13, kFaint, "A file or folder can also be dropped onto this window.");
            }

            void pageConfirm()
            {
                if (!disc.set())
                {
                    para(F.regular, 14, alpha(kText, 0.82f),
                         have.ready() ? "The game is installed, and no disc has been added to install it again."
                                      : "Add the game disc first.");
                    return;
                }
                cardBegin();
                listRow(kDotMark, kOk, "Game disc", kText, sizeText(disc.bytes).c_str(), kFaint, F.medium, 15);
                ImGui::Dummy(ImVec2(0, px(2)));
                pathLine(F.regular, 13, kDim, "From ", disc.path);
                pathLine(F.regular, 13, kDim, "To ", base);
                cardEnd();
                const uint64_t space = freeBytes(base);
                para(F.regular, 13, kFaint,
                     ("Needs " + sizeText(disc.bytes) + (space ? "; " + sizeText(space) + " free on the drive." : ".")).c_str());
                if (const uint64_t lacking = spaceShort())
                    para(F.medium, 14, kErr, ("Not enough space. Free " + sizeText(lacking) + " and come back.").c_str());
                if (have.ready())
                    para(F.regular, 13, kFaint, "The installed game is replaced. Your saves and settings are kept.");
                statusLines();
            }

            void pageInstalling()
            {
                std::string stepNow;
                {
                    const std::lock_guard<std::mutex> guard(whatMutex);
                    stepNow = what;
                }
                const uint64_t d = done, t = total != 0 ? total.load() : 1;
                const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
                std::string more;
                if (seconds > 3 && d > 0 && d < t)
                {
                    const double rate = static_cast<double>(d) / seconds, left = static_cast<double>(t - d) / rate;
                    char text[96];
                    std::snprintf(text, sizeof(text), " \xC2\xB7 %.0f MB/s, about %d min %02d s left", rate / 1048576.0,
                                  static_cast<int>(left) / 60, static_cast<int>(left) % 60);
                    more = text;
                }
                installProgress(stepNow, d, t, more);
                if (cancel)
                    para(F.regular, 13, kWarn, "Cancelling...");
            }

            void pageDone()
            {
                cardBegin();
                listRow(kTickMark, kOk, "The game", kText, nullptr, kFaint, F.medium, 15);
                ImGui::Dummy(ImVec2(0, px(2)));
                pathLine(F.regular, 13, kDim, "In ", base);
                cardEnd();
                para(F.regular, 14, alpha(kText, 0.82f),
                     "From now on the game opens on its launcher: Play, the settings and the game's files.");
            }

            void pageFailed()
            {
                if (!cancel)
                {
                    para(F.medium, 14, kErr, error.c_str());
                    ImGui::Dummy(ImVec2(0, px(6)));
                }
                para(F.regular, 14, kDim,
                     have.ready() ? "What was being copied has been removed; the game that was installed is as it was."
                                  : "What was being copied has been removed.");
            }

            void startInstall()
            {
                cancel = false;
                finished = false;
                done = 0;
                total = 1;
                {
                    const std::lock_guard<std::mutex> guard(whatMutex);
                    what.clear();
                }
                started = std::chrono::steady_clock::now();
                const Source source = disc;
                worker = std::thread([this, source]
                                     {
                                         std::string err;
                                         try
                                         {
                                             ok = install(
                                                 base, source,
                                                 [this](uint64_t d, uint64_t t, const std::string &stepNow)
                                                 {
                                                     done = d;
                                                     total = t != 0 ? t : 1;
                                                     {
                                                         const std::lock_guard<std::mutex> guard(whatMutex);
                                                         what = stepNow;
                                                     }
                                                     return !cancel.load();
                                                 },
                                                 &err);
                                         }
                                         catch (const std::exception &thrown)
                                         {
                                             ok = false;
                                             err = thrown.what();
                                         }
                                         error = err;
                                         finished = true;
                                     });
                go(Step::Installing);
            }

            // ---- the steps, on the left ----------------------------------

            bool locked() const { return step == Step::Installing || step == Step::Done || step == Step::Failed; }

            std::string stepNote(Step of) const
            {
                switch (of)
                {
                case Step::Disc: return disc.set() ? "Added" : have.disc ? "Installed" : "The disc is needed";
                case Step::Confirm:
                    if (step == Step::Installing)
                    {
                        char percent[16];
                        std::snprintf(percent, sizeof(percent), "%d%%",
                                      static_cast<int>(100.0 * static_cast<double>(done) / static_cast<double>(total)));
                        return percent;
                    }
                    return step == Step::Done ? "Done" : step == Step::Failed ? (cancel ? "Cancelled" : "Failed") : "";
                default: return "";
                }
            }

            void steps()
            {
                static const struct
                {
                    const char *label;
                    Step step;
                } list[] = {{"Welcome", Step::Welcome}, {"Game Disc", Step::Disc}, {"Install", Step::Confirm}};
                const int count = static_cast<int>(std::size(list));
                const Step shown = locked() ? Step::Confirm : step;
                int at = 0;
                for (int i = 0; i < count; ++i)
                    if (list[i].step == shown)
                        at = i;

                ImDrawList *draw = ImGui::GetWindowDrawList();
                const float x = px(72), pitch = px(58), r = px(12);
                float y = px(236);
                for (int i = 0; i < count; ++i)
                {
                    const bool current = i == at, past = i < at || step == Step::Done;
                    const bool can = i < at && !locked(); // back to an earlier step
                    ImGui::SetCursorScreenPos(ImVec2(x - px(10), y - px(8)));
                    ImGui::PushID(i);
                    ImGui::BeginDisabled(!can);
                    const bool pressed = hit("##step", ImVec2(px(300), px(50))) && cooldown == 0;
                    const bool hot = can && hotItem();
                    ImGui::EndDisabled();
                    ImGui::PopID();
                    float &a = animOf(ImGui::GetItemID());
                    approach(a, hot ? 1.0f : 0.0f, 16.0f);
                    if (pressed && can)
                        go(list[i].step);

                    const ImVec2 centre(x + r, y + r);
                    if (i + 1 < count) // the line down to the next step
                        draw->AddLine(ImVec2(centre.x, centre.y + r + px(5)), ImVec2(centre.x, centre.y + pitch - r - px(5)),
                                      past && i + 1 <= at ? alpha(kOk, 0.35f) : kLine, px(1.5f));
                    char number[8];
                    std::snprintf(number, sizeof(number), "%d", i + 1);
                    const ImVec2 numberSize = textSize(F.semibold, 12, number);
                    const ImVec2 numberAt(centre.x - numberSize.x / 2, centre.y - numberSize.y / 2);
                    if (current && step != Step::Done)
                    {
                        draw->AddCircleFilled(centre, r, step == Step::Failed ? kErr : accent);
                        draw->AddText(F.semibold, px(12), numberAt, kText, number);
                    }
                    else if (past)
                    {
                        draw->AddCircleFilled(centre, r, alpha(kOk, 0.14f + 0.10f * a));
                        tick(draw, centre, kOk);
                    }
                    else
                    {
                        draw->AddCircle(centre, r, alpha(kText, 0.22f), 0, px(1.4f));
                        draw->AddText(F.semibold, px(12), numberAt, kFaint, number);
                    }
                    const ImU32 colour = current ? kText : past ? mix(alpha(kText, 0.72f), kText, a) : alpha(kText, 0.42f);
                    const float labelX = x + r * 2 + px(16) + px(6) * a;
                    draw->AddText(F.medium, px(19), ImVec2(labelX, y + px(1)), colour, list[i].label);
                    const std::string note = stepNote(list[i].step);
                    if (!note.empty())
                        draw->AddText(F.regular, px(13), ImVec2(labelX, y + px(25)), current ? kDim : alpha(kDim, 0.7f),
                                      note.c_str());
                    y += pitch;
                }
                const std::string version = std::string("Version ") + game().version + "  \xC2\xB7  Setup";
                draw->AddText(F.regular, px(13), ImVec2(px(72), H - px(52)), alpha(kDim, 0.8f), version.c_str());
            }

            // ---- the foot: adding on the left, the way on at the right ---

            // the buttons at the foot's right, in order; the one pressed, or -1
            int choose(float y, float right, const std::vector<Choice> &choices)
            {
                const float kPrimaryWidth = 136, kOtherWidth = 104; // the narrowest they are drawn
                const ImGuiIO &io = ImGui::GetIO();
                const float gap = px(10);
                std::vector<float> widths;
                float span = -gap;
                for (const Choice &choice : choices)
                {
                    widths.push_back(std::max(choice.primary ? kPrimaryWidth : kOtherWidth, buttonWidth(choice.label) / s));
                    span += px(widths.back()) + gap;
                }
                float x = right - span;
                int pressed = -1, primary = -1, back = -1;
                for (size_t i = 0; i < choices.size(); ++i)
                {
                    const Choice &choice = choices[i];
                    ImGui::SetCursorScreenPos(ImVec2(x, y));
                    if (choice.primary)
                    {
                        primary = static_cast<int>(i);
                        if (stepNew && io.NavVisible)
                            ImGui::SetKeyboardFocusHere();
                    }
                    if (choice.back)
                        back = static_cast<int>(i);
                    if (button(choice.label, widths[i], choice.primary ? ButtonKind::Main : ButtonKind::Quiet, choice.enabled))
                        pressed = static_cast<int>(i);
                    x += px(widths[i]) + gap;
                }
                if (pressed < 0 && primary >= 0 && choices[static_cast<size_t>(primary)].enabled)
                {
                    if (autoLeft > 0 && stepFrames >= kGrabAt + 5) // after the page's grab
                    {
                        --autoLeft;
                        pressed = primary;
                    }
                    else if (!io.NavVisible && cooldown == 0 && checks.empty() && !io.WantTextInput && confirmPressed())
                        pressed = primary;
                }
                if (pressed < 0 && back >= 0 && choices[static_cast<size_t>(back)].enabled && cooldown == 0 &&
                    !io.WantTextInput && backPressed())
                    pressed = back;
                return pressed;
            }

            // The Add buttons; or, where there is no picker, a field for the path.
            void adding()
            {
                if (pickersAvailable())
                {
                    if (button("Add File...", 0, disc.set() || have.disc ? ButtonKind::Quiet : ButtonKind::Main))
                        addFile();
                    ImGui::SameLine(0, px(10));
                    if (button("Add Folder...", 0))
                        addFolder();
                    return;
                }
                ImGui::PushFont(F.regular, 14);
                ImGui::SetNextItemWidth(px(260));
                const bool entered = ImGui::InputTextWithHint("##path", "the .iso, or the folder", typed, sizeof(typed),
                                                              ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::PopFont();
                ImGui::SameLine(0, px(10));
                if ((button("Add", 0) || entered) && typed[0] != '\0')
                {
                    add({pathFromUtf8(typed)});
                    typed[0] = '\0';
                }
            }

            // kGoOn, or what the setup comes to
            int foot(ImVec2 body, ImVec2 size)
            {
                const float y = body.y + size.y - px(44), right = body.x + size.x;
                ImGui::GetWindowDrawList()->AddLine(ImVec2(body.x, y - px(16)), ImVec2(right, y - px(16)), kLine);
                ImGui::SetCursorScreenPos(ImVec2(body.x, y));
                if (step == Step::Disc)
                    adding();
                const bool busy = !checks.empty();
                // with a game installed there is a launcher to go back to
                const char *close = have.ready() ? "Close" : "Quit";
                const int closed = have.ready() ? kOtherPage : kQuit;
                int result = kGoOn;
                switch (step)
                {
                case Step::Welcome:
                    if (have.ready())
                        switch (choose(y, right, {{.label = close}, {.label = "Play"}, {.label = "Next", .primary = true}}))
                        {
                        case 0: result = closed; break;
                        case 1: result = kPlay; break;
                        case 2: go(Step::Disc); break;
                        }
                    else
                        switch (choose(y, right, {{.label = close}, {.label = "Next", .primary = true}}))
                        {
                        case 0: result = closed; break;
                        case 1: go(Step::Disc); break;
                        }
                    break;
                case Step::Disc:
                    switch (choose(y, right,
                                   {{.label = "Back", .back = true},
                                    {.label = "Next", .primary = true, .enabled = disc.set() && !busy}}))
                    {
                    case 0: go(Step::Welcome); break;
                    case 1: go(Step::Confirm); break;
                    }
                    break;
                case Step::Confirm:
                    switch (choose(y, right,
                                   {{.label = "Back", .back = true},
                                    {.label = "Install", .primary = true, .enabled = disc.set() && !busy && spaceShort() == 0}}))
                    {
                    case 0: go(Step::Disc); break;
                    case 1: startInstall(); break;
                    }
                    break;
                case Step::Installing:
                    if (choose(y, right, {{.label = cancel ? "Cancelling..." : "Cancel", .enabled = !cancel}}) == 0)
                        cancel = true;
                    break;
                case Step::Done:
                    switch (choose(y, right, {{.label = close}, {.label = "Play", .primary = true}}))
                    {
                    case 0: result = closed; break;
                    case 1: result = kPlay; break;
                    }
                    break;
                case Step::Failed:
                    switch (choose(y, right, {{.label = close}, {.label = "Back", .primary = true}}))
                    {
                    case 0: result = closed; break;
                    case 1:
                        cancel = false;
                        go(disc.set() ? Step::Confirm : Step::Disc);
                        break;
                    }
                    break;
                }
                // a test's end: the page the install ended on, once it has been saved
                if (closeWhenDone && result == kGoOn && (step == Step::Done || step == Step::Failed) &&
                    stepFrames >= kGrabAt + 5)
                    result = closed;
                return result;
            }

            // ---- the frame -----------------------------------------------

            // the panel's heading, and the line under it
            std::pair<const char *, std::string> heading() const
            {
                const std::string name = game().name;
                switch (step)
                {
                case Step::Welcome:
                    if (have.ready())
                        return {"Game Files", name + " is installed. It can be installed again from your disc."};
                    return {"Welcome", productName() + " installs the game from your own copy of it."};
                case Step::Disc: return {"Game Disc", "Add your disc. It is checked as it is added."};
                case Step::Confirm: return {"Install", disc.set() ? "Ready to install." : "Nothing new to install."};
                case Step::Installing: return {"Installing", "The disc's files are copied; this takes a few minutes."};
                case Step::Done: return {"Installed", name + " is ready to play."};
                case Step::Failed:
                    if (cancel)
                        return {"Cancelled", "Nothing was installed."};
                    return {"Installation Failed", "Something went wrong while installing."};
                }
                return {"", ""};
            }

            int frame() override
            {
                const Step before = step;
                beginFrame();
                ++stepFrames;
                if (!grab.empty() && stepFrames == kGrabAt)
                    saveThisFrame(grab + "_" + std::to_string(grabs++) + ".png");
                pollDrops();
                pollChecks();
                if (step == Step::Installing && finished)
                {
                    worker.join();
                    have = installed(base);
                    if (ok)
                    {
                        disc = Source();
                        shared.artWanted = true; // there is a game to make the picture from now
                        go(Step::Done);
                    }
                    else
                        go(Step::Failed);
                }
                backdrop(shared.art, shared.artShown(), 1.0f);
                beginWindow("##setup");
                title();
                steps();

                const auto [head, sub] = heading();
                ImVec2 body, size;
                panelFrame(head, sub.c_str(), easeOut(static_cast<float>(now - openedAt) / 0.3f), false, &body, &size);
                ImGui::SetCursorScreenPos(body);
                if (stepNew)
                    ImGui::SetNextWindowScroll(ImVec2(0, 0)); // a page opens at its top
                ImGui::BeginChild("##page", ImVec2(size.x, size.y - px(64)), ImGuiChildFlags_NavFlattened,
                                  ImGuiWindowFlags_NoBackground);
                switch (step)
                {
                case Step::Welcome: pageWelcome(); break;
                case Step::Disc: pageDisc(); break;
                case Step::Confirm: pageConfirm(); break;
                case Step::Installing: pageInstalling(); break;
                case Step::Done: pageDone(); break;
                case Step::Failed: pageFailed(); break;
                }
                ImGui::Dummy(ImVec2(0, px(4)));
                ImGui::EndChild();
                const int result = foot(body, size);
                if (step == before)
                    stepNew = false; // a page just opened focuses its primary button next frame
                ImGui::End();
                toastDraw();
                return result;
            }
        };
    }

    std::unique_ptr<Page> makeSetup(Shared &shared)
    {
        return std::make_unique<Setup>(shared);
    }
}
