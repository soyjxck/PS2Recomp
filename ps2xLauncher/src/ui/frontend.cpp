// The window with the setup or the launcher in it: see ui/ui.h.
#include "ui/pages.h"
#include "ui/window.h"
#include "game.h"
#include "install/install.h"

#include <chrono>
#include <future>

namespace ps2x::launcher
{
    namespace
    {
        // The picture behind the pages, made from the installed game on a
        // thread of its own: it may take a moment (a frame of a movie decoded).
        struct ArtJob
        {
            std::future<Picture> made;
            bool running = false;

            void start(const fs::path &gameFolder)
            {
                running = true;
                made = std::async(std::launch::async, [gameFolder]
                                  {
                                      Picture picture;
                                      if (!game().keyArt(gameFolder, &picture))
                                          picture = Picture();
                                      return picture;
                                  });
            }

            // True once, when it has finished.
            bool collect(Picture *picture)
            {
                if (!running || made.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    return false;
                running = false;
                *picture = made.get();
                return true;
            }

            void wait()
            {
                if (running)
                    made.wait();
            }
        };
    }

    int runFrontEnd(const fs::path &base, FirstPage first)
    {
        Shared shared;
        shared.base = base;
        if (!openWindow(productName(), &shared.fonts))
            return -1;
        shared.language.start(); // the first start asks which language, of whichever page opens
        clearStaging(base);
        shared.artWanted = installed(base).ready();
        ArtJob art;
        int result = kQuit;
        {
            bool setup = first == FirstPage::Setup;
            std::unique_ptr<Page> page = setup ? makeSetup(shared) : makeLauncher(shared);
            while (beginFrame())
            {
                if (shared.artWanted && !art.running)
                {
                    shared.artWanted = false;
                    if (game().keyArt)
                        art.start(base / "game");
                }
                if (Picture picture; art.collect(&picture) && !picture.rgba.empty())
                {
                    dropArt(shared.art);
                    shared.art = makeArt(picture);
                    shared.artAt = ImGui::GetTime();
                }
                const int chosen = page->frame();
                endFrame();
                if (chosen == kGoOn)
                    continue;
                // To the other page; but the launcher is for a game that is installed.
                if (chosen != kOtherPage || (setup && !installed(base).ready()))
                {
                    result = chosen == kOtherPage ? static_cast<int>(kQuit) : chosen;
                    break;
                }
                setup = !setup;
                page.reset(); // an install or a check that runs stops first
                page = setup ? makeSetup(shared) : makeLauncher(shared);
            }
        }
        art.wait();
        dropArt(shared.art);
        if (result == kPlay)
            handOverFront();
        closeWindow();
        return result == kPlay && installed(base).ready() ? kPlay : kQuit;
    }
}
