// The two pages the window shows (ui/ui.h, runFrontEnd): the setup
// (ui/setup.cpp) and the launcher (ui/launcher.cpp), each a set of widgets in
// the shared look, and what the window keeps for both.
#pragma once

#include "ui/look.h"
#include "ui/ui.h"

#include <filesystem>
#include <memory>

namespace ps2x::launcher
{
    // The window's own, the same whichever page is up.
    struct Shared
    {
        std::filesystem::path base; // where the game is installed
        look::Fonts fonts;
        look::Art art;                 // the picture behind the pages, once there is one
        double artAt = look::kLongAgo; // when it came, on ImGui's clock: it fades in
        bool artWanted = false;        // a page asks for the picture to be made (again): the game was just installed

        // How much of the picture shows by now, 0 to 1.
        float artShown() const
        {
            return art.set() ? look::easeOut(static_cast<float>(ImGui::GetTime() - artAt) / 1.2f) : 0.0f;
        }
    };

    struct Page : look::Kit
    {
        virtual ~Page() = default;
        // A frame's widgets. A Result of ui/ui.h: kOtherPage is the
        // launcher's Game Files and the setup's Close.
        virtual int frame() = 0;
    };

    std::unique_ptr<Page> makeSetup(Shared &shared);
    std::unique_ptr<Page> makeLauncher(Shared &shared);
}
