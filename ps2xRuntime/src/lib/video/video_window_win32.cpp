// The window Direct3D and Vulkan present into: see ps2_video.h. (Apart from
// video.cpp, which includes raylib: its names and Windows' collide.)

#include "video_internal.h"

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace ps2x::video
{
    namespace
    {
        const wchar_t *const kClass = L"ps2x_video";

        // Nothing of the mouse stops here: the window under it, raylib's,
        // is the one asked. Nor is it ever made the active window.
        LRESULT CALLBACK childProc(HWND window, UINT message, WPARAM wide, LPARAM lengthy)
        {
            switch (message)
            {
            case WM_NCHITTEST:
                return HTTRANSPARENT;
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
                ValidateRect(window, nullptr);
                return 0;
            default:
                return DefWindowProcW(window, message, wide, lengthy);
            }
        }
    }

    void *makeChildWindow(void *parent)
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        static const ATOM registered = [instance]
        {
            WNDCLASSEXW info{};
            info.cbSize = sizeof(info);
            info.lpfnWndProc = childProc;
            info.hInstance = instance;
            info.lpszClassName = kClass;
            return RegisterClassExW(&info);
        }();
        if (!registered || !parent)
            return nullptr;
        RECT area{};
        GetClientRect(static_cast<HWND>(parent), &area);
        const HWND child = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, kClass, L"", WS_CHILD | WS_VISIBLE | WS_DISABLED, 0, 0,
                                           area.right > 0 ? area.right : 1, area.bottom > 0 ? area.bottom : 1, static_cast<HWND>(parent),
                                           nullptr, instance, nullptr);
        // Black until the first frame is presented into it: a window nothing
        // has drawn in shows white, for as long as the API takes to start.
        if (child)
            if (const HDC surface = GetDC(child))
            {
                RECT all{};
                GetClientRect(child, &all);
                FillRect(surface, &all, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                ReleaseDC(child, surface);
            }
        return child;
    }

    void fitChildWindow(void *parent, void *child, int &width, int &height)
    {
        const HWND outer = static_cast<HWND>(parent), inner = static_cast<HWND>(child);
        RECT area{}, has{};
        GetClientRect(outer, &area);
        GetClientRect(inner, &has);
        if (IsIconic(outer) || area.right <= 0 || area.bottom <= 0)
        {
            width = height = 0;
            return;
        }
        if (has.right != area.right || has.bottom != area.bottom)
            SetWindowPos(inner, nullptr, 0, 0, area.right, area.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
        width = area.right;
        height = area.bottom;
    }

    void destroyChildWindow(void *child)
    {
        if (child)
            DestroyWindow(static_cast<HWND>(child));
    }
}

#else

namespace ps2x::video
{
    void *makeChildWindow(void *) { return nullptr; }
    void fitChildWindow(void *, void *, int &width, int &height) { width = height = 0; }
    void destroyChildWindow(void *) {}
}

#endif
