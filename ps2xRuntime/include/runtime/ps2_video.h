#pragma once

// Which graphics API shows the game, and the window's frame in the ones
// that are not OpenGL.
//
//   [display] api = opengl | d3d12 | vulkan      (PS2X_GRAPHICS_API)
//   [display] vsync = off | on                   (PS2X_VSYNC)
//
// raylib makes the window, and makes it with an OpenGL context: with
// OpenGL the game is drawn by raylib as it always was. Direct3D 12 and
// Vulkan cannot present into a window OpenGL has taken, so they draw into
// a window of their own laid over raylib's: a child that takes neither
// the keyboard nor the mouse, so everything raylib does with its window
// (keys, pads, the mouse as a stick, borderless and full screen) is as it
// was. The GS renderer draws through the same device (gs_gpu_renderer.h).
//
// Everything here is for the thread that owns the window.

#include <cstdint>
#include <vector>

namespace ps2x::video
{
    enum class Api : uint8_t
    {
        OpenGL,
        Direct3D12,
        Vulkan,
    };

    // Whether this build can draw with it (OpenGL always).
    bool available(Api api);
    // What the settings ask for, if this build has it; else OpenGL.
    Api wanted();
    // What is drawing: OpenGL until start() has brought up another.
    Api api();
    const char *apiName(Api api);

    // After raylib's window is made: the device, the child window and its
    // swap chain for wanted(). False, with a line said, if that could not
    // be had, and the game is drawn with OpenGL.
    bool start();
    void shutdown();

    // [display] vsync: whether a frame waits for the screen's refresh
    // before it is shown. Off is what each API has always done here:
    // raylib's OpenGL context swaps at once (a swap interval of 0),
    // Direct3D 12 presents at once (a sync interval of 0), and Vulkan
    // shows the newest picture at once (mailbox, else immediate; first in,
    // first out only where the card offers neither). On: a swap interval
    // of 1, a sync interval of 1, and first in, first out. The window's
    // loop waits out what is left of a sixtieth of a second either way.
    // Before start(), the API that starts begins with it; after, the
    // change is in force from the next frame.
    void setVSync(bool on);
    bool vsync();

    // One frame of the window, where raylib has BeginDrawing ... EndDrawing.
    // endFrame presents, takes the window's events and waits out what is
    // left of a sixtieth of a second, as raylib does.
    void beginFrame();
    // The picture uploaded by setFrame, or (`card`) the one the GS
    // renderer showed last: `sourceWidth` by `sourceHeight` of its texels,
    // from its first corner, into a rectangle of the window.
    void setFrame(const uint8_t *rgba, int width, int height);
    void drawPicture(bool card, float sourceWidth, float sourceHeight, float x, float y, float width, float height, bool smooth);
    void endFrame();

    // The picture the GS renderer showed last, as RGBA with the first row
    // first, opaque.
    bool readCardPicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height);
    // The window as drawn so far in this frame (between beginFrame and
    // endFrame).
    bool grabWindow(std::vector<uint8_t> &rgba, int &width, int &height);

    // How long the last frame took, as raylib's GetFrameTime says of its own.
    float frameSeconds();

    // Dear ImGui's frame, whichever API draws it (ps2_video_ui.cpp, in
    // builds with the debug UI): in place of rlImGuiBegin and rlImGuiEnd,
    // and before rlImGuiShutdown.
    void uiBegin();
    void uiEnd();
    void uiShutdown();
}
