// The windows a player sees before the game: the setup (ui/setup.cpp), which
// installs it from their disc, and the launcher (ui/launcher.cpp), which opens
// at each start after that. Both are Dear ImGui in one raylib window
// (ui/window.h), the libraries the runtime's debug panel already uses, in one
// look (ui/look.h); the native pickers are the platform's (ui/pick_win.cpp,
// ui/pick_posix.cpp).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace ps2x::launcher
{
    // The native pickers, modal. Empty when cancelled, or where there is no
    // picker (pickersAvailable): files can always be dropped on the window.
    // `window` is the platform's handle of the window, or nullptr.
    bool pickersAvailable();
    std::vector<std::filesystem::path> pickFiles(void *window, const char *title);
    std::filesystem::path pickFolder(void *window, const char *title);

    // An https address in the player's browser, by the system's own handler
    // for links (ShellExecute; `open` on a Mac; xdg-open elsewhere). Not
    // waited for; anything that is not an https address is left alone.
    void openLink(const std::string &url);

    // Called while the launcher's window is still the one in front, just
    // before it closes for the game: lets the game's window, opened next by
    // a process of its own, come to the front and have the keyboard.
    // (Windows lets a process take the front only from the one that has it;
    // without this the game's window could open behind, or over everything
    // without the keys, so that Alt+F4 went elsewhere.) Elsewhere nothing.
    void handOverFront();

    // What a page's frame comes to: nothing yet, start the game, quit, or go
    // to the other page (the launcher's Game Files; the setup's Close).
    enum Result { kGoOn = -1, kPlay = 0, kQuit = 1, kOtherPage = 2 };

    enum class FirstPage { Setup, Launcher };

    // The window with the setup or the launcher in it, and from one to the
    // other as the player goes, until the game is to start (kPlay) or they
    // quit (kQuit). `base` is where the game is installed (install/install.h).
    // -1 if no window could be opened (the command line installs too).
    int runFrontEnd(const std::filesystem::path &base, FirstPage first);
}
