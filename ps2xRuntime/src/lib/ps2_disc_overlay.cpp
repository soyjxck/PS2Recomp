// The disc overlay: see runtime/ps2_disc_overlay.h.
#include "runtime/ps2_disc_overlay.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace ps2x::disc
{
    namespace
    {
        std::mutex g_mutex;
        std::filesystem::path g_folder;
        // The overlay's files by their path inside it, in lower case with '/'.
        std::unordered_map<std::string, std::filesystem::path> g_files;
        std::set<std::string> g_said; // what the log has had: "<path> <way>"

        std::string lowered(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        // A path on the disc as a game names it, in the overlay's terms:
        // without the device, the leading separators and the ISO version,
        // '/' between folders, in lower case.
        std::string key(std::string_view discPath)
        {
            std::string path(discPath);
            const std::string lower = lowered(path);
            if (lower.rfind("cdrom0:", 0) == 0)
                path.erase(0, 7);
            else if (lower.rfind("cdrom:", 0) == 0)
                path.erase(0, 6);
            std::replace(path.begin(), path.end(), '\\', '/');
            while (!path.empty() && (path.front() == '/' || path.front() == ' '))
                path.erase(path.begin());
            while (!path.empty() && path.back() == ' ')
                path.pop_back();
            const size_t version = path.rfind(';');
            if (version != std::string::npos && version + 1 < path.size() &&
                std::all_of(path.begin() + static_cast<std::ptrdiff_t>(version + 1), path.end(),
                            [](unsigned char c) { return std::isdigit(c) != 0; }))
                path.resize(version);
            return lowered(path);
        }
    }

    bool setOverlay(const std::filesystem::path &folder)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_folder.clear();
        g_files.clear();
        g_said.clear();
        if (folder.empty())
            return true;
        std::error_code ec;
        if (!std::filesystem::is_directory(folder, ec))
        {
            std::cerr << "[disc] overlay " << folder.string() << ": no such folder; the disc is read as it is" << std::endl;
            return false;
        }
        for (std::filesystem::recursive_directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied,
                                                               ec),
             end;
             it != end && !ec; it.increment(ec))
        {
            if (!it->is_regular_file(ec))
                continue;
            const std::filesystem::path relative = std::filesystem::relative(it->path(), folder, ec);
            if (!ec)
                g_files.emplace(key(relative.generic_string()), it->path());
        }
        if (ec)
        {
            g_files.clear();
            std::cerr << "[disc] overlay " << folder.string() << ": could not be read (" << ec.message()
                      << "); the disc is read as it is" << std::endl;
            return false;
        }
        g_folder = folder;
        std::cerr << "[disc] overlay " << folder.string() << ": " << g_files.size()
                  << " files stand in for the disc's of the same names" << std::endl;
        return true;
    }

    std::filesystem::path overlay()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_folder;
    }

    bool overlayFile(std::string_view discPath, std::filesystem::path *file, const char *way)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_files.empty())
            return false;
        const std::string wanted = key(discPath);
        const auto found = g_files.find(wanted);
        if (found == g_files.end())
            return false;
        *file = found->second;
        if (g_said.insert(wanted + " " + (way ? way : "")).second)
            std::cerr << "[disc] " << wanted << ": the overlay's " << found->second.string() << " ("
                      << (way ? way : "") << ")" << std::endl;
        return true;
    }
}
