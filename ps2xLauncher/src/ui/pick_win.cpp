// The native file and folder pickers on Windows, and the browser a link is
// opened in. Kept apart from the pages: <windows.h> and raylib.h do not go in
// one file (CloseWindow, Rectangle).
#if defined(_WIN32)
#include "ui/ui.h"
#include "runtime/ps2_lang.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>

namespace ps2x::launcher
{
    namespace
    {
        std::wstring widen(const char *text)
        {
            const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
            if (length <= 1)
                return {};
            std::wstring wide(static_cast<size_t>(length - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
            return wide;
        }

        // COM for the calling thread, for as long as a dialog is open.
        struct Com
        {
            HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            ~Com()
            {
                if (SUCCEEDED(result))
                    CoUninitialize();
            }
        };

        std::vector<std::filesystem::path> pick(void *window, const char *title, bool folder)
        {
            std::vector<std::filesystem::path> picked;
            const Com com;
            IFileOpenDialog *dialog = nullptr;
            if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
                return picked;
            DWORD options = 0;
            dialog->GetOptions(&options);
            dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                               (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
            dialog->SetTitle(widen(title).c_str());
            if (!folder)
            {
                const std::wstring images = widen(tr("Disc images (*.iso)")), all = widen(tr("All files"));
                const COMDLG_FILTERSPEC filters[] = {{images.c_str(), L"*.iso"}, {all.c_str(), L"*.*"}};
                dialog->SetFileTypes(2, filters);
            }
            if (SUCCEEDED(dialog->Show(static_cast<HWND>(window))))
            {
                IShellItem *item = nullptr;
                PWSTR path = nullptr;
                if (SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
                {
                    picked.emplace_back(path);
                    CoTaskMemFree(path);
                }
                if (item)
                    item->Release();
            }
            dialog->Release();
            return picked;
        }
    }

    bool pickersAvailable()
    {
        return true;
    }

    std::vector<std::filesystem::path> pickFiles(void *window, const char *title)
    {
        return pick(window, title, false);
    }

    std::filesystem::path pickFolder(void *window, const char *title)
    {
        const auto picked = pick(window, title, true);
        return picked.empty() ? std::filesystem::path() : picked.front();
    }

    void openLink(const std::string &url)
    {
        if (url.compare(0, 8, "https://") != 0)
            return;
        ShellExecuteW(nullptr, L"open", widen(url.c_str()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void handOverFront()
    {
        AllowSetForegroundWindow(ASFW_ANY);
    }
}
#endif
