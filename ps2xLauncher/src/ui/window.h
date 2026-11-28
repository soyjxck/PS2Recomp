// The window the setup and the launcher are drawn in: raylib's, with Dear
// ImGui through rlImGui. Everything of raylib's that the pages need is behind
// these few functions, so the pages themselves are ImGui only.
#pragma once

#include "ps2x_launcher.h"
#include "ui/look.h"

#include <filesystem>
#include <string>
#include <vector>

namespace ps2x::launcher
{
    // 1280 by 720 at the display's scale (smaller, the shape kept, on a
    // screen without room for it), with ImGui set up in the look's style and
    // fonts and its keyboard and controller navigation on. False when no
    // window can be opened.
    //
    // Tests: <ENVIRONMENT>_WINDOW_UNFOCUSED=1 opens it without taking the
    // focus from whatever has it; <ENVIRONMENT>_WINDOW_HIDDEN=1 does not show
    // it at all (it is drawn all the same, for a saved frame).
    bool openWindow(const std::string &title, look::Fonts *fonts);
    void closeWindow();

    // A frame, around the pages' ImGui calls. beginFrame is false once the
    // player has closed the window.
    bool beginFrame();
    void endFrame();

    // The platform's handle of the window, for the pickers.
    void *windowHandle();
    // The files dropped on the window since the last call.
    std::vector<std::filesystem::path> droppedFiles();
    // After a native dialog the window never saw the keys and buttons go up.
    void forgetInput();

    // A picture as something the look can draw, and done with.
    look::Art makeArt(const Picture &picture);
    void dropArt(look::Art &art);

    // The key or mouse button that went down this frame, as the runtime's
    // key bindings number them (ps2xInputKeyWord), 0 for none; the keys that
    // have no word there do not count. The mouse's buttons are numbered from
    // kMouseKeys, the left one first.
    constexpr int kMouseKeys = 1000;
    int keyPressedNow();

    // A controller's back button (B, circle) went down this frame: read from
    // raylib, for while ImGui's own reading of the pad is switched off.
    bool padBackPressedNow();

    // Tests: this frame, once it is drawn, saved as a PNG.
    void saveThisFrame(const std::string &file);
}
