// The two pages the window shows (ui/ui.h, runFrontEnd): the setup
// (ui/setup.cpp) and the launcher (ui/launcher.cpp), each a set of widgets in
// the shared look, and what the window keeps for both: the picture behind
// them, and the first start's question, which language (ui/language.cpp).
#pragma once

#include "ui/look.h"
#include "ui/ui.h"
#include "runtime/ps2_lang.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ps2x::launcher
{
    // The first start's question: which language (runtime/ps2_lang.h). It is
    // asked once, by the page that opens first - the setup on a new install,
    // the launcher after an update that brought translations - while there
    // is a translation to choose and nothing has chosen yet: the settings
    // file has no [launcher] language and the environment no
    // PS2X_UI_LANGUAGE. Each language is listed under its own name, the one
    // the system is set to picked, and the page speaks the one pointed at.
    // The answer is written to the settings file; the Settings change it
    // later (Interface Language, on the System page).
    //
    // Tests: a window that a test drives is not asked (any of
    // <ENVIRONMENT>_SETUP_AUTO, _SETUP_GRAB, _SETUP_ADD, _LAUNCHER_AUTO,
    // _LAUNCHER_GRAB, _LAUNCHER_KEYS or _LAUNCHER_OPEN set), and so runs as
    // it did before there was a question, in the system's language.
    // <ENVIRONMENT>_LAUNCHER_OPEN=language asks whatever has been chosen:
    // the launcher's own switches then save it, press keys on it and close,
    // and in the setup it is the first of the pages <ENVIRONMENT>_SETUP_AUTO
    // counts.
    struct LanguagePage
    {
        bool open = false;
        // Is it to be asked: once, as the window opens.
        void start();
        // The page, in the place of the window's own, after its backdrop and
        // title. `press` answers with the language picked (tests). True the
        // frame it is answered: `chosen` is then the code written.
        bool draw(look::Kit &kit, bool press = false);

        std::vector<ps2x::UiLanguage> list; // English, then the translations
        int picked = 0;
        std::string chosen;
        bool focus = true;    // the first frame: the picked row takes the focus
        double openedAt = -1; // when it opened, on ImGui's clock: the panel comes in
    };

    // The window's own, the same whichever page is up.
    struct Shared
    {
        std::filesystem::path base; // where the game is installed
        look::Fonts fonts;
        look::Art art;                 // the picture behind the pages, once there is one
        double artAt = look::kLongAgo; // when it came, on ImGui's clock: it fades in
        bool artWanted = false;        // a page asks for the picture to be made (again): the game was just installed
        LanguagePage language;         // the first start's question, while it is open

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
