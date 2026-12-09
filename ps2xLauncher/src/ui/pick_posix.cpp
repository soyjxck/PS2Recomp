// The file and folder pickers on macOS and Linux, through the
// system's own helpers (osascript; zenity or kdialog), so that nothing but
// C++ is built. Where there is none, files are dropped on the window. And
// the browser a link is opened in, by the desktop's own opener.
#if !defined(_WIN32)
#include "ui/ui.h"

#include <cstdio>
#include <cstdlib>

#include <spawn.h>
#include <sys/types.h>

extern char **environ;

namespace ps2x::launcher
{
    namespace
    {
        // The first line a command prints; "" if it fails or prints nothing.
        std::string firstLine(const std::string &command)
        {
            std::string line;
            if (FILE *pipe = popen(command.c_str(), "r"))
            {
                char buffer[4096];
                while (fgets(buffer, sizeof(buffer), pipe))
                    line += buffer;
                if (pclose(pipe) != 0)
                    line.clear();
            }
            const size_t end = line.find_first_of("\r\n");
            if (end != std::string::npos)
                line.resize(end);
            return line;
        }

        bool have(const char *program)
        {
            return std::system((std::string("command -v ") + program + " >/dev/null 2>&1").c_str()) == 0;
        }

        // The titles are ours, or a translation's, but keep them out of the
        // shell's way all the same. An apostrophe, which a title in French
        // is seldom without, stays as the typographic one.
        std::string plain(const char *text)
        {
            std::string out;
            for (const char *p = text; *p; ++p)
                if (*p == '\'')
                    out += "\xE2\x80\x99";
                else if (*p != '"' && *p != '\\' && *p != '`' && *p != '$')
                    out += *p;
            return out;
        }

#if !defined(__APPLE__)
        const char *linuxPicker()
        {
            static const char *const picker = have("zenity") ? "zenity" : have("kdialog") ? "kdialog" : "";
            return picker;
        }
#endif

        std::string pick(const char *title, bool folder)
        {
            const std::string prompt = plain(title);
#if defined(__APPLE__)
            return firstLine(std::string("osascript -e 'POSIX path of (choose ") + (folder ? "folder" : "file") +
                             " with prompt \"" + prompt + "\")' 2>/dev/null");
#else
            const std::string picker = linuxPicker();
            if (picker == "zenity")
                return firstLine("zenity --file-selection " + std::string(folder ? "--directory " : "") + "--title='" +
                                 prompt + "' 2>/dev/null");
            if (picker == "kdialog")
                return firstLine(std::string("kdialog ") + (folder ? "--getexistingdirectory" : "--getopenfilename") +
                                 " . --title '" + prompt + "' 2>/dev/null");
            return std::string();
#endif
        }
    }

    bool pickersAvailable()
    {
#if defined(__APPLE__)
        static const bool found = have("osascript"); // asked for every frame of a page: looked up once
        return found;
#else
        return *linuxPicker() != '\0';
#endif
    }

    std::vector<std::filesystem::path> pickFiles(void *, const char *title)
    {
        const std::string path = pick(title, false);
        return path.empty() ? std::vector<std::filesystem::path>() : std::vector<std::filesystem::path>{path};
    }

    std::filesystem::path pickFolder(void *, const char *title)
    {
        return pick(title, true);
    }

    void openLink(const std::string &url)
    {
        if (url.compare(0, 8, "https://") != 0)
            return;
        // Started with its arguments as they are (no shell reads the
        // address), and not waited for.
#if defined(__APPLE__)
        const char *opener = "/usr/bin/open";
#else
        const char *opener = "xdg-open";
#endif
        char *const arguments[] = {const_cast<char *>(opener), const_cast<char *>(url.c_str()), nullptr};
        pid_t child = 0;
        posix_spawnp(&child, opener, nullptr, nullptr, arguments, environ);
    }

    void handOverFront() {}
}
#endif
