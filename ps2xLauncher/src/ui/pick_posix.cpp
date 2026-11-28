// The file and folder pickers on macOS and Linux, through the
// system's own helpers (osascript; zenity or kdialog), so that nothing but
// C++ is built. Where there is none, files are dropped on the window.
#if !defined(_WIN32)
#include "ui/ui.h"

#include <cstdio>
#include <cstdlib>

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

        // The titles are ours, but keep them out of the shell's way all the same.
        std::string plain(const char *text)
        {
            std::string out;
            for (const char *p = text; *p; ++p)
                if (*p != '\'' && *p != '"' && *p != '\\' && *p != '`' && *p != '$')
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
}
#endif
