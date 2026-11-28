// A file opened by its path whatever characters are in it, closed when it
// goes out of scope; and paths as UTF-8 text. For the updater's own sources
// only, which is why they have a namespace of their own.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

namespace ps2x::launcher::updatefile
{
    namespace fs = std::filesystem;

    struct File
    {
        FILE *f = nullptr;

        File(const fs::path &path, const char *mode)
        {
#ifdef _WIN32
            wchar_t wide[8] = {};
            for (int i = 0; i < 7 && mode[i] != '\0'; ++i)
                wide[i] = static_cast<wchar_t>(mode[i]);
            f = _wfopen(path.c_str(), wide);
#else
            f = std::fopen(path.c_str(), mode);
#endif
        }
        ~File()
        {
            if (f != nullptr)
                std::fclose(f);
        }
        File(const File &) = delete;
        File &operator=(const File &) = delete;

        bool read(void *to, size_t size) { return std::fread(to, 1, size, f) == size; }
        bool seek(uint64_t at)
        {
#ifdef _WIN32
            return _fseeki64(f, static_cast<long long>(at), SEEK_SET) == 0;
#else
            return fseeko(f, static_cast<off_t>(at), SEEK_SET) == 0;
#endif
        }
    };

    inline std::string utf8(const fs::path &path)
    {
        const std::u8string text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    inline fs::path pathFromUtf8(const std::string &text)
    {
        return fs::path(std::u8string(text.begin(), text.end()));
    }
}
