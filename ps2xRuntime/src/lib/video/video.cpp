// Which graphics API shows the game: see ps2_video.h.

#include "video_internal.h"

#include "runtime/ps2_settings.h"

#include <algorithm>
#include <cstdio>
#include <string>

#if defined(PLATFORM_VITA) || defined(__ANDROID__)

namespace ps2x::video
{
    bool available(Api api) { return api == Api::OpenGL; }
    Api wanted() { return Api::OpenGL; }
    Api api() { return Api::OpenGL; }
    const char *apiName(Api) { return "OpenGL"; }
    bool start() { return false; }
    void shutdown() {}
    void setVSync(bool) {}
    bool vsync() { return false; }
    void beginFrame() {}
    void setFrame(const uint8_t *, int, int) {}
    void drawPicture(bool, float, float, float, float, float, float, bool) {}
    void endFrame() {}
    bool readCardPicture(std::vector<uint8_t> &, uint32_t &, uint32_t &) { return false; }
    bool grabWindow(std::vector<uint8_t> &, int &, int &) { return false; }
    float frameSeconds() { return 1.0f / 60.0f; }
    Backend *backend() { return nullptr; }
}

#else

#include "raylib.h"

namespace ps2x::video
{
    namespace
    {
        Backend *g_backend = nullptr; // never destroyed: the GS renderer's thread draws with its device until the process ends
        Api g_api = Api::OpenGL;
        void *g_child = nullptr;
        int g_width = 0, g_height = 0;
        bool g_visible = false;
        bool g_vsync = false; // [display] vsync
        double g_frameStart = 0.0;
        float g_frameSeconds = 1.0f / 60.0f;
    }

    bool available(Api which)
    {
        switch (which)
        {
        case Api::Direct3D12:
#if defined(_WIN32)
            return true;
#else
            return false;
#endif
        case Api::Vulkan:
#if defined(PS2X_VIDEO_VULKAN)
            return true;
#else
            return false;
#endif
        default:
            return true;
        }
    }

    Api wanted()
    {
        const char *value = ps2x::setting("PS2X_GRAPHICS_API", "display.api");
        if (!value)
            return Api::OpenGL;
        const std::string name = ps2x::settings_detail::lowered(value);
#if defined(_WIN32)
        if (name == "d3d12" || name == "dx12" || name == "direct3d12" || name == "directx12" || name == "directx" || name == "direct3d")
            return Api::Direct3D12;
#endif
#if defined(PS2X_VIDEO_VULKAN)
        if (name == "vulkan" || name == "vk")
            return Api::Vulkan;
#endif
        if (name != "opengl" && name != "gl")
            std::fprintf(stderr, "[video] display.api = %s is not one this build has: OpenGL\n", value);
        return Api::OpenGL;
    }

    Api api()
    {
        return g_api;
    }

    const char *apiName(Api which)
    {
        return which == Api::Direct3D12 ? "Direct3D 12" : which == Api::Vulkan ? "Vulkan" : "OpenGL";
    }

    Backend *backend()
    {
        return g_backend;
    }

    bool start()
    {
        const Api want = wanted();
        if (want == Api::OpenGL || g_backend)
            return g_backend != nullptr;
        void *const parent = GetWindowHandle();
        g_child = makeChildWindow(parent);
        std::string error = "no window to draw into";
        if (g_child)
        {
            fitChildWindow(parent, g_child, g_width, g_height);
            std::unique_ptr<Backend> made = want == Api::Direct3D12 ? makeDirect3D12() : makeVulkan();
            error = "not in this build";
            if (made)
                made->setVSync(g_vsync); // its swap chain is made for it
            if (made && made->start(g_child, std::max(g_width, 1), std::max(g_height, 1), error))
                g_backend = made.release();
        }
        if (!g_backend)
        {
            std::fprintf(stderr, "[video] %s could not start (%s): drawing with OpenGL\n", apiName(want), error.c_str());
            destroyChildWindow(g_child);
            g_child = nullptr;
            return false;
        }
        g_api = want;
        g_frameStart = GetTime();
        std::fprintf(stderr, "[video] %s\n", apiName(want));
        return true;
    }

    void shutdown()
    {
        // Nothing to undo that the end of the process does not: see g_backend.
    }

    void setVSync(bool on)
    {
        g_vsync = on;
        if (g_backend)
        {
            g_backend->setVSync(on);
            return;
        }
        // raylib's window: the swap interval of its OpenGL context, which
        // is the one this thread has. Asked before start() as well, where
        // another API may yet take the window: raylib then swaps nothing,
        // and has it right if that API cannot start.
        if (!IsWindowReady())
            return;
        if (on)
            SetWindowState(FLAG_VSYNC_HINT);
        else
            ClearWindowState(FLAG_VSYNC_HINT);
    }

    bool vsync()
    {
        return g_vsync;
    }

    void beginFrame()
    {
        if (!g_backend)
            return;
        int width = 0, height = 0;
        fitChildWindow(GetWindowHandle(), g_child, width, height);
        g_visible = width > 0 && height > 0;
        if (g_visible && (width != g_width || height != g_height))
        {
            g_backend->resize(width, height);
            g_width = width;
            g_height = height;
        }
        g_backend->begin(g_visible);
    }

    void setFrame(const uint8_t *rgba, int width, int height)
    {
        if (g_backend && rgba && width > 0 && height > 0)
            g_backend->setFrame(rgba, width, height);
    }

    void drawPicture(bool card, float sourceWidth, float sourceHeight, float x, float y, float width, float height, bool smooth)
    {
        if (g_backend && g_visible)
            g_backend->drawPicture(card, sourceWidth, sourceHeight, x, y, width, height, smooth);
    }

    void endFrame()
    {
        if (!g_backend)
            return;
        g_backend->end();
        // What raylib's EndDrawing does besides showing the picture: the
        // window's events, and the rest of a sixtieth of a second.
        PollInputEvents();
        constexpr double kFrame = 1.0 / 60.0;
        double now = GetTime();
        if (now - g_frameStart < kFrame)
        {
            WaitTime(kFrame - (now - g_frameStart));
            now = GetTime();
        }
        g_frameSeconds = static_cast<float>(now - g_frameStart);
        g_frameStart = now;
    }

    bool readCardPicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height)
    {
        return g_backend != nullptr && g_backend->readCardPicture(rgba, width, height);
    }

    bool grabWindow(std::vector<uint8_t> &rgba, int &width, int &height)
    {
        return g_backend != nullptr && g_visible && g_backend->grab(rgba, width, height);
    }

    float frameSeconds()
    {
        return g_backend ? g_frameSeconds : GetFrameTime();
    }
}

#endif

#if !defined(PS2X_VIDEO_VULKAN)

namespace ps2x::video
{
    std::unique_ptr<Backend> makeVulkan() { return nullptr; }
}

#endif
