// The setup's pages (install/install.h does the work). The player adds their
// disc - an .iso, or the folder holding its files, picked or dropped on the
// window - it is checked as it is added, and a light shows what is still
// needed. Where the game knows variants of its disc (Game::discVariants: an
// undub), a disc of one is said to be one, and a patch that makes one (an
// .xdelta) is taken with the release's image, added or found beside it: the
// variant is then installed beside the release's files, or in their place.
//
//   Welcome -> Game Disc -> Install (space check) -> Installing -> Done / Failed
//
// It looks as the launcher does (ui/look.h): the title and the steps on the
// left, the page in a panel on the right. Its sentences are in the player's
// language where there is a catalogue for it (runtime/ps2_lang.h), and on a
// new install the first thing it asks is which (ui/pages.h, LanguagePage).
//
// Tests: <ENVIRONMENT>_SETUP_ADD=<path> adds a file or folder as the buttons
// would (several, separated as PATH separates folders);
// <ENVIRONMENT>_SETUP_KEEP=0 keeps no release's files beside a variant;
// <ENVIRONMENT>_SETUP_AUTO=<n> presses the primary button of the next n
// pages; with <ENVIRONMENT>_SETUP_GRAB=<prefix> every page is saved as
// <prefix>_<n>.png. With <ENVIRONMENT>_LAUNCHER_AUTO=quit as well, the page an
// install ends on is closed once it has been saved: the launcher it closes to
// then quits, and so the test ends by itself.
#include "ui/pages.h"
#include "ui/window.h"
#include "game.h"
#include "install/install.h"
#include "runtime/ps2_lang.h"
#include "runtime/ps2_settings_store.h"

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
            Patch patch;                    // a patch that makes a variant of it, added or found beside it
            bool patchFound = false;        // found beside the disc image, not added
            bool keepRelease = true;        // a variant goes beside the release's files, not in their place
            bool selected = false;          // the install gave the settings the variant it put beside the release
            std::vector<std::string> notes; // why the last files added were refused
            // What a file added came to: a disc, a patch, or why neither.
            struct Added
            {
                Source source;
                Patch patch, beside;
                std::string err;
            };
            struct Check
            {
                fs::path path;
                std::future<Added> result;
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
                if (const char *keep = environment("SETUP_KEEP"))
                    keepRelease = std::strcmp(keep, "0") != 0;
                if (const char *paths = environment("SETUP_ADD"))
                {
#if defined(_WIN32)
                    const char separator = ';';
#else
                    const char separator = ':';
#endif
                    std::vector<fs::path> list;
                    std::string text = paths;
                    for (size_t start = 0; start <= text.size();)
                    {
                        size_t end = text.find(separator, start);
                        if (end == std::string::npos)
                            end = text.size();
                        if (end > start)
                            list.push_back(pathFromUtf8(text.substr(start, end - start)));
                        start = end + 1;
                    }
                    add(list);
                }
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
                                                           Added added;
                                                           try
                                                           {
                                                               if (looksLikePatch(path))
                                                               {
                                                                   if (!identifyPatch(path, &added.patch, &added.err))
                                                                       added.patch = Patch();
                                                               }
                                                               else if (identify(path, &added.source, &added.err))
                                                               {
                                                                   if (added.source.image && added.source.variant < 0)
                                                                       patchBeside(path, &added.beside);
                                                               }
                                                               else
                                                                   added.source = Source();
                                                           }
                                                           catch (const std::exception &thrown)
                                                           {
                                                               added = Added();
                                                               added.err = thrown.what();
                                                           }
                                                           return added;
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
                    Added added = checks[i].result.get();
                    const fs::path &path = checks[i].path;
                    if (added.patch.set())
                    {
                        patch = added.patch;
                        patchFound = false;
                    }
                    else if (added.source.set())
                    {
                        disc = added.source;
                        if (disc.variant >= 0)
                            patch = Patch(); // a disc of the variant needs no patch
                        else if (added.beside.set() && (!patch.set() || patchFound))
                        {
                            patch = added.beside;
                            patchFound = true;
                        }
                    }
                    else
                        notes.push_back(utf8(path.filename().empty() ? path : path.filename()) + ": " + added.err);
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
                add(pickFiles(windowHandle(), trf("Add your {1} disc image", gameName()).c_str()));
                forgetInput();
            }

            void addFolder()
            {
                const fs::path folder = pickFolder(windowHandle(), tr("The folder that holds the disc's files"));
                if (!folder.empty())
                    add({folder});
                forgetInput();
            }

            // What the install writes, about: the disc added, with or
            // without the release's files a variant goes beside.
            uint64_t needed() const { return installBytes(have, disc, patch, keepRelease); }

            uint64_t spaceShort() const // how many bytes the drive lacks for the disc added; 0 when it has room
            {
                const uint64_t space = freeBytes(base);
                return space != 0 && needed() > space ? needed() - space : 0;
            }

            // Can the disc added, with the patch if one is, be installed? `why` says what is wrong.
            bool installable(std::string *why = nullptr) const
            {
                std::string ignored;
                if (!disc.set())
                {
                    if (why && patch.set())
                        *why = trf("Add the {1} disc's image too: the patch is applied to it.", game().release);
                    return false;
                }
                if (needsPatch(disc, patch, why ? why : &ignored))
                    return false;
                return !patch.set() || patchApplies(disc, patch, why ? why : &ignored);
            }

            // The variant the install puts in, -1 for none.
            int variantIn() const { return patch.set() ? patch.variant : disc.variant; }

            // Does the game know variants of its disc? Without, the pages
            // say nothing of them, as they did before there were any.
            static bool variantsKnown() { return !game().discVariants.empty(); }

            // " · the US release" after what a disc is, where the game knows variants.
            static std::string variantNote(int variant)
            {
                return variantsKnown() ? " \xC2\xB7 " + variantName(variant) : std::string();
            }

            // "the US release", "the US release, with the undub v1.0a (Japanese voices) beside it"
            std::string installedText() const
            {
                std::string text = variantName(have.variant);
                for (const int variant : have.beside)
                    // TRANSLATORS: What is installed: "the US release, with the undub v1.0a (Japanese voices) beside it".
                    text = trf("{1}, with {2} beside it", text, variantName(variant));
                return text;
            }

            // A choice that is on or off: the whole line is pressed to change it.
            void toggleRow(const char *id, bool *on, const char *text)
            {
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::PushID(id);
                const bool pressed = hit("##toggle", ImVec2(std::max(px(40), ImGui::GetContentRegionAvail().x), px(24))) &&
                                     cooldown == 0;
                const bool hot = hotItem();
                ImGui::PopID();
                if (pressed)
                    *on = !*on;
                const ImVec2 after = ImGui::GetCursorScreenPos();
                ImGui::SetCursorScreenPos(at);
                listRow(*on ? kTickMark : kRingMark, *on ? kOk : kFaint, text, hot ? kText : alpha(kText, 0.85f), nullptr,
                        kFaint, F.medium, 15);
                ImGui::SetCursorScreenPos(after);
            }

            // ---- pieces --------------------------------------------------

            // what is being checked, and what the last files came to
            void statusLines()
            {
                if (!checks.empty())
                {
                    static const char *const dots[] = {"", ".", "..", "..."};
                    // TRANSLATORS: While a file that was added is looked at; dots follow it.
                    para(F.regular, 14, kDim, (std::string(tr("Checking")) + dots[static_cast<int>(now * 3) % 4]).c_str());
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
                const std::string discAbout =
                    trf("The {1} release ({2}): an .iso image of the disc, or the folder holding its files.", g.release,
                        g.serial);
                if (disc.set())
                    needRow(tr("The game disc"), discAbout.c_str(), tr("Added"), kOk);
                else if (have.disc)
                {
                    // TRANSLATORS: What is installed, on the Game Files page: "Installed: the US release."
                    const std::string about = variantsKnown() ? trf("Installed: {1}.", installedText()) : discAbout;
                    needRow(tr("The game disc"), about.c_str(), tr("Installed"), kOk);
                }
                else
                    needRow(tr("The game disc"), discAbout.c_str(), tr("Required"), kWarn);
                // Each variant the game knows a patch of, optional.
                for (size_t v = 0; v < g.discVariants.size(); ++v)
                {
                    const DiscVariant &variant = g.discVariants[v];
                    if (!*variant.patch.name)
                        continue;
                    const int index = static_cast<int>(v);
                    const bool there = have.variant == index ||
                                       std::find(have.beside.begin(), have.beside.end(), index) != have.beside.end();
                    // TRANSLATORS: A line of the setup's first page: something it can install besides the game,
                    // "Optional: the undub v1.0a (Japanese voices)".
                    const std::string name = trf("Optional: {1}", variantName(index));
                    const std::string about =
                        trf("Its patch, {1}, added with the disc's image; or the image the patch makes, in the place of "
                            "the disc.",
                            variant.patch.name);
                    needRow(name.c_str(), about.c_str(),
                            patch.variant == index || disc.variant == index ? tr("Added") : there ? tr("Installed") : tr("Optional"),
                            patch.variant == index || disc.variant == index || there ? kOk : kFaint);
                }
                if (!have.ready() || disc.set())
                {
                    const uint64_t space = freeBytes(base);
                    const uint64_t need = disc.set() ? needed() : static_cast<uint64_t>(g.discGigabytes * 1073741824.0);
                    char gigabytes[32];
                    std::snprintf(gigabytes, sizeof(gigabytes), "%.1f", static_cast<double>(need) / 1073741824.0);
                    const std::string about = trf("About {1} GB on the drive the game is installed to.", gigabytes);
                    // TRANSLATORS: The room on a drive, in a small label ("41.3 GB free").
                    const std::string free = space ? trf("{1} free", sizeText(space)) : tr("Unknown");
                    needRow(tr("Free space"), about.c_str(), free.c_str(), space == 0 ? kFaint : space >= need ? kOk : kWarn);
                }
                cardEnd();
                para(F.regular, 13, kDim,
                     have.ready()
                         ? tr("Add the disc on the next page to install the game afresh. Your saves and settings are kept.")
                         : tr("Nothing is changed in what you add. Your saves are kept if you install again."));
                // A variant added later is made from the whole image: say so where one can be.
                for (size_t v = 0; have.ready() && v < g.discVariants.size(); ++v)
                    if (*g.discVariants[v].patch.name && have.variant != static_cast<int>(v) &&
                        std::find(have.beside.begin(), have.beside.end(), static_cast<int>(v)) == have.beside.end())
                        para(F.regular, 13, kDim,
                             trf("To add {1}, add the {2} disc's image and the patch on the next page: the patch is "
                                 "applied to the whole image, which is needed again for it.",
                                 variantName(static_cast<int>(v)), g.release)
                                 .c_str());
                ImGui::Dummy(ImVec2(0, px(2)));
                // TRANSLATORS: A folder's path follows, as it does "Installing to ", "From ", "To " and "In ".
                pathLine(F.regular, 13, kFaint, have.ready() ? tr("Installed in ") : tr("Installing to "), base);
            }

            void pageDisc()
            {
                const Game &g = game();
                cardBegin();
                cardTitle(tr("Game disc"), disc.set() ? tr("Added") : have.disc ? tr("Installed") : tr("Needed"),
                          disc.set() || have.disc ? kOk : kWarn);
                para(F.medium, 13, kDim, trf("{1} \xC2\xB7 the {2} release", g.serial, g.release).c_str());
                ImGui::Dummy(ImVec2(0, px(4)));
                if (disc.set())
                {
                    pathLine(F.regular, 13, alpha(kText, 0.82f), "", disc.path);
                    para(F.regular, 13, kFaint,
                         (std::string(disc.image ? tr("Disc image") : tr("Disc folder")) + " \xC2\xB7 " + sizeText(disc.bytes) +
                          variantNote(disc.variant))
                             .c_str());
                }
                else if (have.disc)
                    para(F.regular, 14, alpha(kText, 0.82f), tr("Installed. Add it again to replace it."));
                else
                    para(F.regular, 14, alpha(kText, 0.82f),
                         (pickersAvailable() ? trf("Add the .iso with Add File, or the folder holding the disc's files "
                                                   "(SYSTEM.CNF, {1}, ...) with Add Folder.",
                                                   g.bootFile)
                                             : trf("Enter the path of the .iso, or of the folder holding the disc's files "
                                                   "(SYSTEM.CNF, {1}, ...), below.",
                                                   g.bootFile))
                             .c_str());
                cardEnd();
                patchCard();
                statusLines();
                para(F.regular, 13, kFaint, tr("A file or folder can also be dropped onto this window."));
            }

            // The patch: what it makes, and whether it can be applied to the disc added.
            void patchCard()
            {
                const Game &g = game();
                const bool any = std::any_of(g.discVariants.begin(), g.discVariants.end(),
                                             [](const DiscVariant &variant) { return *variant.patch.name != '\0'; });
                if (!any || disc.variant >= 0)
                    return;
                ImGui::Dummy(ImVec2(0, px(6)));
                cardBegin();
                std::string why;
                const bool ok = installable(&why);
                const bool needed = !g.releaseAlone;
                // TRANSLATORS: The state of the patch card where the port is made for a version of the disc a patch
                // makes, and no patch has been added.
                cardTitle(tr("Patch"), patch.set() ? (ok ? tr("Added") : tr("Not usable")) : needed ? tr("Needed") : tr("Optional"),
                          patch.set() ? (ok ? kOk : kWarn) : needed ? kWarn : kFaint);
                if (patch.set())
                {
                    pathLine(F.regular, 13, alpha(kText, 0.82f), "", patch.path);
                    // TRANSLATORS: Under the patch added: "It makes the undub v1.0a (Japanese voices) as the game is installed."
                    para(F.regular, 13, kFaint,
                         (trf("It makes {1} as the game is installed.", variantName(patch.variant)) +
                          (patchFound ? std::string(" ") + tr("Found beside the disc image.") : std::string()))
                             .c_str());
                    if (!ok && !why.empty())
                        para(F.regular, 13, disc.set() ? kErr : kWarn, why.c_str());
                    ImGui::Dummy(ImVec2(0, px(2)));
                    if (button(tr("Remove Patch"), 0))
                    {
                        patch = Patch();
                        patchFound = false;
                    }
                }
                else if (needed)
                {
                    Source release; // the disc added, or the one to add
                    release.files = 1;
                    std::string said;
                    if (needsPatch(release, patch, &said))
                        para(F.regular, 13, alpha(kText, 0.82f), said.c_str());
                }
                else
                    for (size_t v = 0; v < g.discVariants.size(); ++v)
                        if (*g.discVariants[v].patch.name)
                            para(F.regular, 13, alpha(kText, 0.82f),
                                 trf("For {1}, add its patch as well, {2}, or add the image it makes in the place of the "
                                     "disc.",
                                     variantName(static_cast<int>(v)), g.discVariants[v].patch.name)
                                     .c_str());
                cardEnd();
            }

            void pageConfirm()
            {
                if (!disc.set())
                {
                    para(F.regular, 14, alpha(kText, 0.82f),
                         have.ready() ? tr("The game is installed, and no disc has been added to install it again.")
                                      : tr("Add the game disc first."));
                    return;
                }
                const int variant = variantIn();
                const bool canKeep = canKeepRelease(have, disc, patch);
                const bool beside = canKeep && keepRelease;
                const bool onlyVariant = beside && have.disc && have.variant < 0;
                cardBegin();
                if (!onlyVariant)
                    listRow(kDotMark, kOk, tr("Game disc"), kText,
                            variantsKnown() ? (variantName(patch.set() ? -1 : disc.variant) + " \xC2\xB7 " + sizeText(disc.bytes)).c_str()
                                            : sizeText(disc.bytes).c_str(),
                            kFaint, F.medium, 15);
                if (variant >= 0 && (patch.set() || beside))
                    listRow(kDotMark, kOk, variantName(variant).c_str(), kText,
                            (std::string(beside ? tr("beside the game") : tr("as the game")) + " \xC2\xB7 " +
                             sizeText(variantBytes(variant)))
                                .c_str(),
                            kFaint, F.medium, 15);
                ImGui::Dummy(ImVec2(0, px(2)));
                pathLine(F.regular, 13, kDim, tr("From "), disc.path);
                if (patch.set())
                    pathLine(F.regular, 13, kDim, tr("With "), patch.path);
                pathLine(F.regular, 13, kDim, tr("To "), base);
                cardEnd();
                if (canKeep)
                {
                    const DiscVariant &described = game().discVariants[static_cast<size_t>(variant)];
                    const std::string label =
                        *described.keepLabel ? std::string(tr(described.keepLabel))
                                             // TRANSLATORS: The choice to keep the game's release beside a variant of it.
                                             : trf("Keep {1} as well", variantName(-1));
                    ImGui::Dummy(ImVec2(0, px(2)));
                    toggleRow("keep", &keepRelease, label.c_str());
                    if (*described.settingNote)
                        para(F.regular, 13, kFaint, tr(described.settingNote));
                }
                const uint64_t space = freeBytes(base);
                para(F.regular, 13, kFaint,
                     (space ? trf("Needs {1}; {2} free on the drive.", sizeText(needed()), sizeText(space))
                            : trf("Needs {1}.", sizeText(needed())))
                         .c_str());
                if (const uint64_t lacking = spaceShort())
                    para(F.medium, 14, kErr, trf("Not enough space. Free {1} and come back.", sizeText(lacking)).c_str());
                std::string why;
                if (!installable(&why) && !why.empty())
                    para(F.medium, 14, kErr, why.c_str());
                if (onlyVariant)
                    para(F.regular, 13, kFaint,
                         trf("The installed game stays as it is, and {1} is put beside it.", variantName(variant)).c_str());
                else if (have.ready())
                    para(F.regular, 13, kFaint, tr("The installed game is replaced. Your saves and settings are kept."));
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
                    char speed[32], seconds[16];
                    std::snprintf(speed, sizeof(speed), "%.0f", rate / 1048576.0);
                    std::snprintf(seconds, sizeof(seconds), "%02d", static_cast<int>(left) % 60);
                    // TRANSLATORS: After "1.2 GB of 3.3 GB" while the game is copied: megabytes a second, and
                    // the minutes and seconds left. It begins with a space.
                    more = trf(" \xC2\xB7 {1} MB/s, about {2} min {3} s left", speed, static_cast<int>(left) / 60, seconds);
                }
                installProgress(stepNow, d, t, more);
                if (cancel)
                    para(F.regular, 13, kWarn, tr("Cancelling..."));
            }

            void pageDone()
            {
                cardBegin();
                listRow(kTickMark, kOk, tr("The game"), kText, variantsKnown() ? installedText().c_str() : nullptr, kFaint,
                        F.medium, 15);
                ImGui::Dummy(ImVec2(0, px(2)));
                pathLine(F.regular, 13, kDim, tr("In "), base);
                cardEnd();
                if (selected && !have.beside.empty())
                {
                    const DiscVariant &described = game().discVariants[static_cast<size_t>(have.beside.back())];
                    para(F.regular, 14, alpha(kText, 0.82f),
                         (trf("The game plays {1} from now on.", variantName(have.beside.back())) +
                          (*described.settingNote ? std::string(" ") + tr(described.settingNote) : std::string()))
                             .c_str());
                }
                para(F.regular, 14, alpha(kText, 0.82f),
                     tr("From now on the game opens on its launcher: Play, the settings and the game's files."));
            }

            void pageFailed()
            {
                if (!cancel)
                {
                    para(F.medium, 14, kErr, error.c_str());
                    ImGui::Dummy(ImVec2(0, px(6)));
                }
                para(F.regular, 14, kDim,
                     have.ready() ? tr("What was being copied has been removed; the game that was installed is as it was.")
                                  : tr("What was being copied has been removed."));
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
                const Patch patchNow = patch;
                const bool keepNow = keepRelease;
                worker = std::thread([this, source, patchNow, keepNow]
                                     {
                                         std::string err;
                                         try
                                         {
                                             ok = install(
                                                 base, source, patchNow, keepNow,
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
                case Step::Disc:
                    return disc.set() ? (patch.set() ? tr("Added, with a patch") : tr("Added"))
                           : have.disc ? tr("Installed")
                                       : tr("The disc is needed");
                case Step::Confirm:
                    if (step == Step::Installing)
                    {
                        char percent[16];
                        std::snprintf(percent, sizeof(percent), "%d%%",
                                      static_cast<int>(100.0 * static_cast<double>(done) / static_cast<double>(total)));
                        return percent;
                    }
                    return step == Step::Done     ? tr("Done")
                           : step == Step::Failed ? (cancel ? tr("Cancelled") : tr("Failed"))
                                                  : "";
                default: return "";
                }
            }

            void steps()
            {
                // In English: looked up as they are drawn. (Install, the
                // step's name, is not the button's word in every language:
                // its context tells the two apart.)
                static const struct
                {
                    const char *label;
                    Step step;
                } list[] = {{TR_NOOP("Welcome"), Step::Welcome}, {TR_NOOP("Game Disc"), Step::Disc}, {"Install", Step::Confirm}};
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
                    draw->AddText(F.medium, px(19), ImVec2(labelX, y + px(1)), colour,
                                  list[i].step == Step::Confirm ? trc("heading", "Install") : tr(list[i].label));
                    const std::string note = stepNote(list[i].step);
                    if (!note.empty())
                        draw->AddText(F.regular, px(13), ImVec2(labelX, y + px(25)), current ? kDim : alpha(kDim, 0.7f),
                                      note.c_str());
                    y += pitch;
                }
                const std::string version = trf("Version {1}  \xC2\xB7  Setup", game().version);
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
                    if (button(tr("Add File..."), 0, disc.set() || have.disc ? ButtonKind::Quiet : ButtonKind::Main))
                        addFile();
                    ImGui::SameLine(0, px(10));
                    if (button(tr("Add Folder..."), 0))
                        addFolder();
                    return;
                }
                ImGui::PushFont(F.regular, 14);
                ImGui::SetNextItemWidth(px(260));
                const bool entered = ImGui::InputTextWithHint("##path", tr("the .iso, or the folder"), typed, sizeof(typed),
                                                              ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::PopFont();
                ImGui::SameLine(0, px(10));
                if ((button(tr("Add"), 0) || entered) && typed[0] != '\0')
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
                const char *close = have.ready() ? tr("Close") : tr("Quit");
                const int closed = have.ready() ? kOtherPage : kQuit;
                int result = kGoOn;
                switch (step)
                {
                case Step::Welcome:
                    if (have.ready())
                        switch (choose(y, right,
                                       {{.label = close}, {.label = tr("Play")}, {.label = tr("Next"), .primary = true}}))
                        {
                        case 0: result = closed; break;
                        case 1: result = kPlay; break;
                        case 2: go(Step::Disc); break;
                        }
                    else
                        switch (choose(y, right, {{.label = close}, {.label = tr("Next"), .primary = true}}))
                        {
                        case 0: result = closed; break;
                        case 1: go(Step::Disc); break;
                        }
                    break;
                case Step::Disc:
                    switch (choose(y, right,
                                   {{.label = tr("Back"), .back = true},
                                    {.label = tr("Next"), .primary = true, .enabled = installable() && !busy}}))
                    {
                    case 0: go(Step::Welcome); break;
                    case 1: go(Step::Confirm); break;
                    }
                    break;
                case Step::Confirm:
                    switch (choose(y, right,
                                   {{.label = tr("Back"), .back = true},
                                    {.label = tr("Install"),
                                     .primary = true,
                                     .enabled = installable() && !busy && spaceShort() == 0}}))
                    {
                    case 0: go(Step::Disc); break;
                    case 1: startInstall(); break;
                    }
                    break;
                case Step::Installing:
                    if (choose(y, right, {{.label = cancel ? tr("Cancelling...") : tr("Cancel"), .enabled = !cancel}}) == 0)
                        cancel = true;
                    break;
                case Step::Done:
                    switch (choose(y, right, {{.label = close}, {.label = tr("Play"), .primary = true}}))
                    {
                    case 0: result = closed; break;
                    case 1: result = kPlay; break;
                    }
                    break;
                case Step::Failed:
                    switch (choose(y, right, {{.label = close}, {.label = tr("Back"), .primary = true}}))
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
                switch (step)
                {
                case Step::Welcome:
                    if (have.ready())
                        return {tr("Game Files"),
                                trf("{1} is installed. It can be installed again from your disc.", gameName())};
                    return {tr("Welcome"), trf("{1} installs the game from your own copy of it.", productName())};
                case Step::Disc: return {tr("Game Disc"), tr("Add your disc. It is checked as it is added.")};
                case Step::Confirm:
                    return {trc("heading", "Install"), disc.set() ? tr("Ready to install.") : tr("Nothing new to install.")};
                case Step::Installing:
                    return {tr("Installing"), patch.set() ? tr("The disc's files are copied and the patch is applied; this "
                                                               "takes a few minutes.")
                                                          : tr("The disc's files are copied; this takes a few minutes.")};
                case Step::Done: return {tr("Installed"), trf("{1} is ready to play.", gameName())};
                case Step::Failed:
                    if (cancel)
                        return {tr("Cancelled"), tr("Nothing was installed.")};
                    return {tr("Installation Failed"), tr("Something went wrong while installing.")};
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
                    const int variant = variantIn();
                    have = installed(base);
                    if (ok)
                    {
                        selected = variant >= 0 &&
                                   std::find(have.beside.begin(), have.beside.end(), variant) != have.beside.end() &&
                                   selectVariant(pathFromUtf8(ps2x::settingsPath()), variant);
                        disc = Source();
                        patch = Patch();
                        patchFound = false;
                        shared.artWanted = true; // there is a game to make the picture from now
                        go(Step::Done);
                    }
                    else
                        go(Step::Failed);
                }
                backdrop(shared.art, shared.artShown(), 1.0f);
                beginWindow("##setup");
                title();
                // The first start's question, in the place of all else. For a
                // test it is one of the pages: saved, and answered as it
                // stands by the press that would have been the next page's.
                if (shared.language.open)
                {
                    const bool press = autoLeft > 0 && stepFrames >= kGrabAt + 5;
                    if (shared.language.draw(*this, press))
                    {
                        if (press)
                            --autoLeft;
                        go(step); // the page behind it opens as new
                    }
                    ImGui::End();
                    toastDraw();
                    return kGoOn;
                }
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
