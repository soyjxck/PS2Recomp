#pragma once

// Inside ps2_video.h: what each graphics API gives the window, and the
// window they draw into.

#include "runtime/ps2_video.h"

#include <memory>
#include <string>

namespace ps2x::video
{
    class Backend
    {
    public:
        virtual ~Backend() = default;

        // The device and a swap chain for the window (an HWND on Windows),
        // `width` by `height`.
        virtual bool start(void *window, int width, int height, std::string &error) = 0;
        virtual void resize(int width, int height) = 0;
        // Whether a frame waits for the screen's refresh (ps2x::video::setVSync):
        // before start() or at any time after it.
        virtual void setVSync(bool on) = 0;

        virtual void setFrame(const uint8_t *rgba, int width, int height) = 0;
        // A frame: black, then the picture, then whatever Dear ImGui draws
        // into uiCommands(), then shown. Not `visible`: nothing is drawn
        // or shown, and what was uploaded still goes to the card.
        virtual void begin(bool visible) = 0;
        virtual void drawPicture(bool card, float sourceWidth, float sourceHeight, float x, float y, float width, float height, bool smooth) = 0;
        virtual void end() = 0;

        virtual bool readCardPicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height) = 0;
        virtual bool grab(std::vector<uint8_t> &rgba, int &width, int &height) = 0;

        // For Dear ImGui's renderer of this API (ps2_video_ui.cpp): what
        // its Init is given (d3d12::UiDevice, vulkan::UiDevice), and the
        // frame's command list or buffer.
        virtual void *uiDevice() = 0;
        virtual void *uiCommands() = 0;
    };

    std::unique_ptr<Backend> makeDirect3D12();
    std::unique_ptr<Backend> makeVulkan();
    // What start() brought up; null with OpenGL.
    Backend *backend();

    // The window laid over raylib's (video_window_win32.cpp): it covers
    // the parent's client area and is never given the keyboard or the mouse.
    void *makeChildWindow(void *parent);
    // Keeps it the size of the parent's client area, and says that size
    // (0 by 0 while the parent is minimised).
    void fitChildWindow(void *parent, void *child, int &width, int &height);
    void destroyChildWindow(void *child);
}
