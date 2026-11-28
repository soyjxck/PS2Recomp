// The setup's and the launcher's window: see ui/window.h.
#include "ui/window.h"
#include "game.h"
#include "runtime/ps2_input_bindings.h"

#include "raylib.h"
#include "rlImGui.h"
#include "rlgl.h"

#include <algorithm>
#include <cstdlib>

namespace ps2x::launcher
{
    namespace
    {
        constexpr int kWidth = 1280, kHeight = 720;
        constexpr int kMouseBase = kMouseKeys; // as the key bindings number the mouse's buttons

        std::string g_saveTo; // the file this frame is to be saved to

        fs::path pathFromUtf8(const char *text)
        {
            const std::string bytes(text);
            return fs::path(std::u8string(bytes.begin(), bytes.end()));
        }

        // What ImGui has drawn is still queued: out with it, then the pixels.
        void saveFrame(const std::string &file)
        {
            rlDrawRenderBatchActive();
            Image shot{};
            shot.width = GetRenderWidth();
            shot.height = GetRenderHeight();
            shot.mipmaps = 1;
            shot.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
            shot.data = rlReadScreenPixels(shot.width, shot.height);
            ExportImage(shot, file.c_str());
            UnloadImage(shot);
        }
    }

    bool openWindow(const std::string &title, look::Fonts *fonts)
    {
        // raylib's own log goes to stdout; these windows have nothing to say there.
        SetTraceLogLevel(LOG_WARNING);
        unsigned int flags = FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT;
        if (environment("WINDOW_UNFOCUSED"))
            flags |= FLAG_WINDOW_UNFOCUSED;
        if (environment("WINDOW_HIDDEN"))
            flags |= FLAG_WINDOW_HIDDEN;
        SetConfigFlags(flags);
        InitWindow(kWidth, kHeight, title.c_str());
        if (!IsWindowReady())
        {
            SetTraceLogLevel(LOG_INFO);
            return false;
        }
        // A window in pixels: make it the same size on every display, and no
        // larger than the screen has room for. On a Mac the window is in
        // points already.
        const int monitor = GetCurrentMonitor();
        float scale = 1.0f;
#if !defined(__APPLE__)
        scale = std::clamp(GetWindowScaleDPI().y, 1.0f, 4.0f);
#endif
        const float room = std::min(static_cast<float>(GetMonitorWidth(monitor)) * 0.92f / (kWidth * scale),
                                    static_cast<float>(GetMonitorHeight(monitor)) * 0.88f / (kHeight * scale));
        if (room > 0.0f && room < 1.0f)
            scale *= room;
        if (scale != 1.0f)
        {
            const int width = static_cast<int>(kWidth * scale), height = static_cast<int>(kHeight * scale);
            SetWindowSize(width, height);
            const Vector2 origin = GetMonitorPosition(monitor);
            SetWindowPosition(static_cast<int>(origin.x) + std::max(0, (GetMonitorWidth(monitor) - width) / 2),
                              static_cast<int>(origin.y) + std::max(0, (GetMonitorHeight(monitor) - height) / 2));
        }
        SetWindowMinSize(kWidth / 2, kHeight / 2);
        SetExitKey(KEY_NULL);
        SetTargetFPS(60);

        rlImGuiBeginInitImGui();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        look::loadFonts(*fonts);
        rlImGuiEndInitImGui();
        look::style();
        return true;
    }

    void closeWindow()
    {
        rlImGuiShutdown();
        // Leave raylib as the runtime expects to find it: it keeps a window's
        // flags for the next one it opens, which is the game's where the game
        // has to start in this process.
        ClearWindowState(FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_UNFOCUSED);
        SetTargetFPS(0);
        CloseWindow();
        SetTraceLogLevel(LOG_INFO);
    }

    bool beginFrame()
    {
        if (WindowShouldClose())
            return false;
        BeginDrawing();
        ClearBackground(Color{9, 9, 11, 255});
        rlImGuiBegin();
        return true;
    }

    void endFrame()
    {
        rlImGuiEnd();
        if (!g_saveTo.empty())
        {
            saveFrame(g_saveTo);
            g_saveTo.clear();
        }
        EndDrawing();
    }

    void *windowHandle()
    {
        return GetWindowHandle();
    }

    std::vector<fs::path> droppedFiles()
    {
        std::vector<fs::path> paths;
        if (!IsFileDropped())
            return paths;
        const FilePathList dropped = LoadDroppedFiles();
        for (unsigned int i = 0; i < dropped.count; ++i)
            paths.push_back(pathFromUtf8(dropped.paths[i]));
        UnloadDroppedFiles(dropped);
        return paths;
    }

    void forgetInput()
    {
        ImGui::GetIO().ClearInputKeys();
        ImGui::GetIO().ClearInputMouse();
    }

    look::Art makeArt(const Picture &picture)
    {
        look::Art art;
        if (picture.width <= 0 || picture.height <= 0 ||
            picture.rgba.size() != static_cast<size_t>(picture.width) * static_cast<size_t>(picture.height) * 4u)
            return art;
        const unsigned int texture =
            rlLoadTexture(picture.rgba.data(), picture.width, picture.height, RL_PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, 1);
        if (texture == 0)
            return art;
        rlTextureParameters(texture, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_LINEAR);
        rlTextureParameters(texture, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_LINEAR);
        rlTextureParameters(texture, RL_TEXTURE_WRAP_S, RL_TEXTURE_WRAP_CLAMP);
        rlTextureParameters(texture, RL_TEXTURE_WRAP_T, RL_TEXTURE_WRAP_CLAMP);
        art.texture = static_cast<ImTextureID>(texture);
        art.width = static_cast<float>(picture.width);
        art.height = static_cast<float>(picture.height);
        return art;
    }

    void dropArt(look::Art &art)
    {
        if (art.set())
            rlUnloadTexture(static_cast<unsigned int>(art.texture));
        art = look::Art();
    }

    int keyPressedNow()
    {
        for (int button = MOUSE_BUTTON_LEFT; button <= MOUSE_BUTTON_EXTRA; ++button)
            if (IsMouseButtonPressed(button) && *ps2xInputKeyWord(kMouseBase + button))
                return kMouseBase + button;
        for (int key = KEY_SPACE; key <= KEY_KP_EQUAL; ++key)
            if (IsKeyPressed(key) && *ps2xInputKeyWord(key))
                return key;
        return 0;
    }

    bool padBackPressedNow()
    {
        for (int pad = 0; pad < 4; ++pad)
            if (IsGamepadAvailable(pad) && IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
                return true;
        return false;
    }

    void saveThisFrame(const std::string &file)
    {
        g_saveTo = file;
    }
}
