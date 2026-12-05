// Updates from a port's GitHub releases: see update/update.h. What the
// launcher shows of an update, its steps and why one failed, is said in the
// player's language (runtime/ps2_lang.h); the lines for the log, which begin
// with "[update]", are not, but for a reason they repeat.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "update/update.h"
#include "update/file.h"
#include "update/sha256.h"
#include "update/zip.h"
#include "runtime/ps2_lang.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#endif

namespace ps2x::launcher
{
    using updatefile::File;
    using updatefile::pathFromUtf8;
    using updatefile::utf8;

    namespace
    {
        const char kWorkDir[] = ".update";
        const char kFromFile[] = "updated-from.txt"; // in the work folder: the version an update came from

        // A test switch of the game's: <PREFIX>_<name>, when it is set to something.
        const char *testSwitch(const UpdateTarget &target, const char *name)
        {
            const char *value = std::getenv((target.envPrefix + "_" + name).c_str());
            return value != nullptr && *value != '\0' ? value : nullptr;
        }

        std::string lower(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        }

        // ---- JSON, as much as GitHub's release list needs ----

        struct Json
        {
            enum Kind
            {
                Null,
                Bool,
                Num,
                Str,
                Arr,
                Obj
            } kind = Null;
            bool b = false;
            double n = 0;
            std::string s;
            std::vector<Json> a;         // an array's values, or an object's
            std::vector<std::string> keys; // an object's, one for each value

            const Json *get(const char *key) const
            {
                for (size_t i = 0; i < keys.size(); ++i)
                    if (keys[i] == key)
                        return &a[i];
                return nullptr;
            }
            std::string str(const char *key) const
            {
                const Json *value = get(key);
                return value != nullptr && value->kind == Str ? value->s : std::string();
            }
        };

        struct JsonReader
        {
            const char *p;
            const char *end; // the text ends in a NUL (std::string), so strtod stops there too
            int depth = 0;

            void space()
            {
                while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
                    ++p;
            }
            bool literal(const char *text)
            {
                const size_t size = std::strlen(text);
                if (static_cast<size_t>(end - p) < size || std::memcmp(p, text, size) != 0)
                    return false;
                p += size;
                return true;
            }
            bool hex4(uint32_t *value)
            {
                if (end - p < 4)
                    return false;
                *value = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char c = *p++;
                    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                    if (digit < 0)
                        return false;
                    *value = *value << 4 | static_cast<uint32_t>(digit);
                }
                return true;
            }
            static void putUtf8(std::string &text, uint32_t c)
            {
                if (c < 0x80u)
                {
                    text += static_cast<char>(c);
                }
                else if (c < 0x800u)
                {
                    text += static_cast<char>(0xC0u | c >> 6);
                    text += static_cast<char>(0x80u | (c & 0x3Fu));
                }
                else if (c < 0x10000u)
                {
                    text += static_cast<char>(0xE0u | c >> 12);
                    text += static_cast<char>(0x80u | (c >> 6 & 0x3Fu));
                    text += static_cast<char>(0x80u | (c & 0x3Fu));
                }
                else
                {
                    text += static_cast<char>(0xF0u | c >> 18);
                    text += static_cast<char>(0x80u | (c >> 12 & 0x3Fu));
                    text += static_cast<char>(0x80u | (c >> 6 & 0x3Fu));
                    text += static_cast<char>(0x80u | (c & 0x3Fu));
                }
            }
            bool string(std::string *out)
            {
                if (p >= end || *p != '"')
                    return false;
                ++p;
                while (p < end && *p != '"')
                {
                    const char c = *p++;
                    if (static_cast<unsigned char>(c) < 0x20u)
                        return false;
                    if (c != '\\')
                    {
                        *out += c;
                        continue;
                    }
                    if (p >= end)
                        return false;
                    switch (*p++)
                    {
                    case '"': *out += '"'; break;
                    case '\\': *out += '\\'; break;
                    case '/': *out += '/'; break;
                    case 'b': *out += '\b'; break;
                    case 'f': *out += '\f'; break;
                    case 'n': *out += '\n'; break;
                    case 'r': *out += '\r'; break;
                    case 't': *out += '\t'; break;
                    case 'u':
                    {
                        uint32_t unit = 0, low = 0;
                        if (!hex4(&unit))
                            return false;
                        if (unit >= 0xD800u && unit < 0xDC00u) // a surrogate pair
                        {
                            if (!literal("\\u") || !hex4(&low) || low < 0xDC00u || low >= 0xE000u)
                                return false;
                            unit = 0x10000u + ((unit - 0xD800u) << 10) + (low - 0xDC00u);
                        }
                        putUtf8(*out, unit);
                        break;
                    }
                    default: return false;
                    }
                }
                if (p >= end)
                    return false;
                ++p;
                return true;
            }
            bool value(Json *v)
            {
                if (++depth > 64)
                    return false;
                space();
                if (p >= end)
                    return false;
                bool ok = true;
                if (*p == '{' || *p == '[')
                {
                    const bool object = *p == '{';
                    const char close = object ? '}' : ']';
                    v->kind = object ? Json::Obj : Json::Arr;
                    ++p;
                    space();
                    if (p < end && *p == close)
                    {
                        ++p;
                    }
                    else
                    {
                        for (;;)
                        {
                            Json item;
                            std::string key;
                            if (object)
                            {
                                space();
                                if (!string(&key))
                                    return false;
                                space();
                                if (p >= end || *p != ':')
                                    return false;
                                ++p;
                            }
                            if (!value(&item))
                                return false;
                            if (object)
                                v->keys.push_back(std::move(key));
                            v->a.push_back(std::move(item));
                            space();
                            if (p < end && *p == ',')
                            {
                                ++p;
                                continue;
                            }
                            if (p < end && *p == close)
                            {
                                ++p;
                                break;
                            }
                            return false;
                        }
                    }
                }
                else if (*p == '"')
                {
                    v->kind = Json::Str;
                    ok = string(&v->s);
                }
                else if (literal("true"))
                {
                    v->kind = Json::Bool;
                    v->b = true;
                }
                else if (literal("false"))
                {
                    v->kind = Json::Bool;
                }
                else if (literal("null"))
                {
                    v->kind = Json::Null;
                }
                else
                {
                    char *after = nullptr;
                    v->n = std::strtod(p, &after);
                    if (after == p || after > end)
                        return false;
                    v->kind = Json::Num;
                    p = after;
                }
                --depth;
                return ok;
            }
        };

        bool jsonParse(const std::string &text, Json *out)
        {
            JsonReader reader{text.data(), text.data() + text.size()};
            if (!reader.value(out))
                return false;
            reader.space();
            return reader.p == reader.end;
        }

        // ---- versions ----

        struct Version
        {
            std::vector<unsigned> numbers;
            int rank = 3;       // alpha 0, beta 1, rc 2, a final release 3
            unsigned extra = 0; // "beta.2": 2
        };

        Version parseVersion(const std::string &v)
        {
            Version version;
            size_t i = 0;
            while (i < v.size() && (v[i] == 'v' || v[i] == 'V' || v[i] == ' '))
                ++i;
            while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i])))
            {
                unsigned number = 0;
                while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i])))
                    number = number * 10u + static_cast<unsigned>(v[i++] - '0');
                version.numbers.push_back(number);
                if (i + 1 < v.size() && v[i] == '.' && std::isdigit(static_cast<unsigned char>(v[i + 1])))
                    ++i;
                else
                    break;
            }
            const std::string rest = lower(v.substr(i));
            if (rest.find("alpha") != std::string::npos || rest.find("preview") != std::string::npos)
                version.rank = 0;
            else if (rest.find("beta") != std::string::npos)
                version.rank = 1;
            else if (rest.find("rc") != std::string::npos)
                version.rank = 2;
            size_t digits = rest.size();
            while (digits > 0 && std::isdigit(static_cast<unsigned char>(rest[digits - 1])))
                --digits;
            if (digits < rest.size())
                version.extra = static_cast<unsigned>(std::strtoul(rest.c_str() + digits, nullptr, 10));
            return version;
        }

        // "v0.4.2-alpha" -> "0.4.2 alpha"
        std::string labelOf(const std::string &tag)
        {
            std::string label = tag;
            if (!label.empty() && (label[0] == 'v' || label[0] == 'V'))
                label.erase(0, 1);
            std::replace(label.begin(), label.end(), '-', ' ');
            return label;
        }

        bool endsWith(const std::string &text, const std::string &end)
        {
            return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
        }

        bool isHex64(const std::string &text)
        {
            if (text.size() != 64)
                return false;
            for (const char c : text)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
                    return false;
            return true;
        }

        // A path a release may name inside the program folder: relative, '/'
        // separated, no "." or ".." part, no drive, no control characters.
        bool safePath(const std::string &path)
        {
            if (path.empty() || path[0] == '/' || path.find('\\') != std::string::npos || path.find(':') != std::string::npos)
                return false;
            size_t at = 0;
            for (;;)
            {
                const size_t slash = path.find('/', at);
                const std::string part = path.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
                if (part.empty() || part == "." || part == "..")
                    return false;
                for (const char c : part)
                    if (static_cast<unsigned char>(c) < 0x20u)
                        return false;
                if (slash == std::string::npos)
                    return true;
                at = slash + 1;
            }
        }

        // Is `path` (lower case, '/' separated) what `kept` names: that file,
        // or under that folder when it ends in '/'?
        bool names(const std::string &kept, const std::string &path)
        {
            const std::string name = lower(kept);
            if (name.empty())
                return false;
            return name.back() == '/' ? path.compare(0, name.size(), name) == 0 : path == name;
        }

        // Paths an update never writes: its own work folder, what the game
        // keeps for good, and what the player already has of the rest.
        [[maybe_unused]] bool kept(const UpdateTarget &target, const std::string &relative, const fs::path &dir)
        {
            const std::string path = lower(relative);
            if (names(std::string(kWorkDir) + "/", path))
                return true;
            for (const std::string &name : target.keep)
                if (names(name, path))
                    return true;
            std::error_code ec;
            for (const std::string &name : target.keepIfPresent)
                if (names(name, path) && fs::exists(dir / pathFromUtf8(relative), ec))
                    return true;
            return false;
        }

        // A folder of the program's (lower case, '/' separated and ended)
        // that an update leaves alone as a whole.
        bool keptFolder(const UpdateTarget &target, const std::string &folder)
        {
            if (folder == std::string(kWorkDir) + "/")
                return true;
            for (const std::string &name : target.keep)
                if (!name.empty() && name.back() == '/' && lower(name) == folder)
                    return true;
            return false;
        }

#ifdef _WIN32
        // ---- HTTPS ----

        std::wstring wide(const std::string &text)
        {
            std::wstring out(text.size(), L'\0');
            const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                                                 static_cast<int>(out.size()));
            out.resize(size > 0 ? static_cast<size_t>(size) : 0);
            return out;
        }

        struct Handle
        {
            HINTERNET h = nullptr;
            ~Handle()
            {
                if (h != nullptr)
                    WinHttpCloseHandle(h);
            }
        };

        // GET `url` (https only; GitHub's redirects to its download host
        // followed); the body to `sink` as it arrives, its length to *total
        // when the answer gives one. `api`: GitHub's API headers.
        bool httpGet(const std::string &url, const std::string &agent, bool api,
                     const std::function<bool(const uint8_t *, size_t)> &sink, std::atomic<uint64_t> *got,
                     std::atomic<uint64_t> *total, const std::atomic<bool> *cancel, std::string *err)
        {
            const std::wstring address = wide(url);
            URL_COMPONENTS parts = {};
            parts.dwStructSize = sizeof(parts);
            parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
            if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS)
            {
                *err = trf("not an https address: {1}", url);
                return false;
            }
            const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
            const std::wstring object = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
                                        std::wstring(parts.lpszExtraInfo, parts.dwExtraInfoLength);
            Handle session, connection, request;
            session.h = WinHttpOpen(wide(agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
            if (session.h != nullptr)
                WinHttpSetTimeouts(session.h, 15000, 15000, 15000, 30000);
            if (session.h != nullptr)
                connection.h = WinHttpConnect(session.h, host.c_str(), parts.nPort, 0);
            if (connection.h != nullptr)
                request.h = WinHttpOpenRequest(connection.h, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
            const wchar_t *headers = api ? L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n" : nullptr;
            if (request.h == nullptr ||
                !WinHttpSendRequest(request.h, headers != nullptr ? headers : WINHTTP_NO_ADDITIONAL_HEADERS,
                                    headers != nullptr ? static_cast<DWORD>(-1L) : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(request.h, nullptr))
            {
                *err = trf("GitHub could not be reached (error {1})", GetLastError());
                return false;
            }
            DWORD code = 0, size = sizeof(code);
            WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &code, &size, WINHTTP_NO_HEADER_INDEX);
            if (code != 200)
            {
                *err = trf("GitHub answered {1}", code);
                return false;
            }
            DWORD length = 0;
            size = sizeof(length);
            if (total != nullptr &&
                WinHttpQueryHeaders(request.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &length, &size, WINHTTP_NO_HEADER_INDEX) &&
                length != 0)
                *total = length;
            std::vector<uint8_t> buffer(1u << 16);
            for (;;)
            {
                if (cancel != nullptr && *cancel)
                {
                    *err = tr("Cancelled");
                    return false;
                }
                DWORD available = 0, read = 0;
                if (!WinHttpQueryDataAvailable(request.h, &available))
                {
                    *err = trf("the download stopped (error {1})", GetLastError());
                    return false;
                }
                if (available == 0)
                    return true;
                if (!WinHttpReadData(request.h, buffer.data(), std::min<DWORD>(available, static_cast<DWORD>(buffer.size())), &read))
                {
                    *err = trf("the download stopped (error {1})", GetLastError());
                    return false;
                }
                if (!sink(buffer.data(), read))
                {
                    *err = tr("could not write the download");
                    return false;
                }
                if (got != nullptr)
                    *got += read;
            }
        }

        bool moveFile(const fs::path &from, const fs::path &to, bool replace)
        {
            return MoveFileExW(from.c_str(), to.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0) != 0;
        }

        fs::path oldOf(const fs::path &target)
        {
            return fs::path(target.native() + L".old");
        }

        // What GitHub sees asking: the repository's name and this build's version.
        std::string agentOf(const UpdateTarget &target)
        {
            const size_t slash = target.repository.find('/');
            std::string agent = target.repository.substr(slash == std::string::npos ? 0 : slash + 1) + "/" + target.version;
            std::replace(agent.begin(), agent.end(), ' ', '-');
            return agent;
        }
#endif
    }

    bool updatesSupported()
    {
#ifdef _WIN32
        return true;
#else
        return false;
#endif
    }

    bool updatesByOtherLauncher()
    {
        const char *set = std::getenv("RECOMPLAUNCHER");
        return set && *set && std::strcmp(set, "0") != 0;
    }

    // ---- the release list ----

    bool versionNewer(const std::string &a, const std::string &b)
    {
        const Version x = parseVersion(a), y = parseVersion(b);
        for (size_t i = 0; i < std::max(x.numbers.size(), y.numbers.size()); ++i)
        {
            const unsigned m = i < x.numbers.size() ? x.numbers[i] : 0, n = i < y.numbers.size() ? y.numbers[i] : 0;
            if (m != n)
                return m > n;
        }
        if (x.rank != y.rank)
            return x.rank > y.rank;
        return x.extra > y.extra;
    }

    bool isReleaseVersion(const std::string &version)
    {
        size_t i = 0;
        while (i < version.size() && (version[i] == 'v' || version[i] == 'V' || version[i] == ' '))
            ++i;
        const size_t first = i;
        while (i < version.size() && std::isdigit(static_cast<unsigned char>(version[i])))
            ++i;
        return i > first && i + 1 < version.size() && version[i] == '.' && std::isdigit(static_cast<unsigned char>(version[i + 1]));
    }

    bool pickRelease(const std::string &json, const std::string &current, const std::string &assetSuffix, Release *out,
                     std::string *err)
    {
        Json root;
        if (!jsonParse(json, &root) || root.kind != Json::Arr)
        {
            if (err != nullptr)
                *err = "GitHub's list of releases could not be read";
            return false;
        }
        bool any = false;
        for (const Json &release : root.a)
        {
            if (release.kind != Json::Obj)
                continue;
            const Json *draft = release.get("draft");
            if (draft != nullptr && draft->kind == Json::Bool && draft->b)
                continue;
            const std::string tag = release.str("tag_name");
            if (tag.empty() || !versionNewer(tag, current) || (any && !versionNewer(tag, out->tag)))
                continue;
            const Json *assets = release.get("assets");
            if (assets == nullptr || assets->kind != Json::Arr)
                continue;
            for (const Json &asset : assets->a)
            {
                const std::string name = asset.str("name"), url = asset.str("browser_download_url");
                const std::string digest = lower(asset.str("digest"));
                // GitHub's own download link, a plain file name, and a SHA-256 to check it against
                if (assetSuffix.empty() || !endsWith(name, assetSuffix) || !safePath(name) || name.find('/') != std::string::npos ||
                    url.compare(0, 19, "https://github.com/") != 0 || digest.compare(0, 7, "sha256:") != 0 ||
                    !isHex64(digest.substr(7)))
                    continue;
                const Json *size = asset.get("size");
                Release found;
                found.tag = tag;
                found.label = labelOf(tag);
                found.page = release.str("html_url");
                found.notes = release.str("body");
                found.date = release.str("published_at").substr(0, 10);
                found.url = url;
                found.name = name;
                found.size = size != nullptr && size->kind == Json::Num && size->n > 0 ? static_cast<uint64_t>(size->n) : 0;
                found.sha256 = digest.substr(7);
                *out = found;
                any = true;
                break;
            }
        }
        return any;
    }

    std::string updateCurrentVersion(const UpdateTarget &target)
    {
        const char *as = testSwitch(target, "UPDATE_AS");
        return as != nullptr ? as : target.version;
    }

    // ---- the check ----

    void UpdateCheck::start(const UpdateTarget &target)
    {
        state = std::make_shared<State>();
        std::thread([shared = state, target]
                    {
            std::string json, err;
            bool read = false;
            if (const char *file = testSwitch(target, "UPDATE_API"))
            {
                File in(pathFromUtf8(file), "rb");
                if (in.f != nullptr)
                {
                    char buffer[4096];
                    for (size_t size; (size = std::fread(buffer, 1, sizeof(buffer), in.f)) > 0;)
                        json.append(buffer, size);
                    read = true;
                }
                else
                {
                    err = std::string("cannot read ") + file;
                }
            }
            else
            {
#ifdef _WIN32
                read = httpGet("https://api.github.com/repos/" + target.repository + "/releases?per_page=20", agentOf(target), true,
                               [&](const uint8_t *p, size_t size)
                               {
                                   json.append(reinterpret_cast<const char *>(p), size);
                                   return json.size() < (8u << 20);
                               },
                               nullptr, nullptr, nullptr, &err);
#else
                err = "not on this platform";
#endif
            }
            const std::string current = updateCurrentVersion(target);
            if (read && !isReleaseVersion(current))
            {
                read = false;
                err = "a build from a source tree (" + current + ")";
            }
            if (read)
                shared->found = pickRelease(json, current, target.assetSuffix, &shared->release, &err);
            if (shared->found)
                std::fprintf(stderr, "[update] %s is out (this is %s)\n", shared->release.label.c_str(), current.c_str());
            else
                std::fprintf(stderr, "[update] no newer release%s%s\n", err.empty() ? "" : ": ", err.c_str());
            shared->error = err;
            shared->finished = true; })
            .detach();
    }

    bool UpdateCheck::collect()
    {
        if (!state || !state->finished)
            return false;
        found = state->found;
        release = state->release;
        error = state->error;
        state.reset();
        return true;
    }

    // ---- the install ----

    UpdateJob::~UpdateJob()
    {
        cancel = true;
        if (thread.joinable())
            thread.join();
    }

    std::string UpdateJob::what() const
    {
        switch (step.load())
        {
        case kDownloading: return tr("Downloading");
        case kChecking: return tr("Checking the download");
        case kUnpacking: return tr("Unpacking");
        case kInstalling: return tr("Installing");
        default: return tr("Done");
        }
    }

    bool UpdateJob::collect()
    {
        if (!thread.joinable() || !finished)
            return false;
        thread.join();
        return true;
    }

    void UpdateJob::start(const UpdateTarget &target, const fs::path &dir, const Release &release)
    {
        step = kDownloading;
        done = 0;
        total = release.size != 0 ? release.size : 1;
        cancel = false;
        finished = false;
        ok = false;
        changed = false;
        error.clear();
        thread = std::thread([this, target, dir, release]
                             {
            const auto fail = [&](const std::string &why)
            {
                std::error_code ec;
                fs::remove_all(dir / kWorkDir, ec); // nothing of a failed try is kept: the download, the unpacked files
                error = why;
                std::fprintf(stderr, "[update] failed: %s\n", why.c_str());
                finished = true;
            };
#ifndef _WIN32
            fail(tr("Updates are installed this way on Windows only."));
#else
            std::error_code ec;
            const fs::path work = dir / kWorkDir, files = work / "files";
            fs::remove_all(files, ec); // a cancelled or failed attempt's
            fs::create_directories(files, ec);
            if (ec)
                return fail(trf("Could not make the folder {1}.", utf8(files)));
            const fs::space_info space = fs::space(dir, ec);
            if (!ec && release.size != 0 && space.available < release.size * 4u)
                return fail(trf("Not enough space on the drive: the update needs about {1} MB while it is installed.",
                                release.size * 4u >> 20));

            // 1. the download, hashed as it is written
            const fs::path zip = work / pathFromUtf8(release.name);
            Sha256 sha;
            uint64_t got = 0;
            {
                File out(zip, "wb");
                if (out.f == nullptr)
                    return fail(trf("Could not write {1}.", utf8(zip)));
                const auto sink = [&](const uint8_t *p, size_t size)
                {
                    sha.update(p, size);
                    got += size;
                    return std::fwrite(p, 1, size, out.f) == size;
                };
                std::string err;
                bool whole;
                if (const char *test = testSwitch(target, "UPDATE_ZIP")) // tests: a local file
                {
                    File in(pathFromUtf8(test), "rb");
                    whole = in.f != nullptr;
                    std::vector<uint8_t> buffer(1u << 16);
                    for (size_t size; whole && (size = std::fread(buffer.data(), 1, buffer.size(), in.f)) > 0;)
                    {
                        whole = sink(buffer.data(), size) && !cancel;
                        done += size;
                    }
                    if (!whole && !cancel)
                        err = std::string("cannot read ") + test;
                }
                else
                {
                    whole = httpGet(release.url, agentOf(target), false, sink, &done, &total, &cancel, &err);
                }
                if (whole && std::fflush(out.f) != 0)
                {
                    whole = false;
                    err = tr("could not write the download");
                }
                // A download that was cancelled says only that, whatever it stopped on.
                if (!whole)
                    return fail(cancel ? std::string(tr("Cancelled")) : trf("The download failed: {1}.", err));
            }

            // 2. its size and hash, as GitHub lists them
            step = kChecking;
            if (release.size != 0 && got != release.size)
                return fail(tr("The download is not the size GitHub lists for it. Nothing was installed."));
            if (sha.hex() != release.sha256)
                return fail(tr("The download does not match the SHA-256 GitHub lists for it. Nothing was installed."));

            // 3. unpacked, every entry checked against its CRC-32
            step = kUnpacking;
            std::vector<ZipEntry> entries;
            std::string err;
            if (!zipList(zip, &entries, &err))
                return fail(trf("The download could not be unpacked: {1}.", err));
            // Names as Windows PowerShell's Compress-Archive writes them are
            // '\' separated, so a folder's entry ends in '\'.
            const auto slashed = [](std::string name)
            {
                std::replace(name.begin(), name.end(), '\\', '/');
                return name;
            };
            // A release's files sit in one folder named after it: its name is left off.
            std::string top;
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const std::string name = slashed(entries[i].name);
                const size_t slash = name.find('/');
                const std::string first = slash == std::string::npos ? "" : name.substr(0, slash + 1);
                if (i == 0)
                    top = first;
                else if (first != top)
                    top.clear();
            }
            struct Item
            {
                const ZipEntry *entry;
                std::string relative;
            };
            std::vector<Item> items;
            uint64_t packed = 0;
            bool hasProgram = false;
            for (const ZipEntry &entry : entries)
            {
                const std::string name = slashed(entry.name);
                if (entry.dir || name.empty() || name.back() == '/')
                    continue;
                if (name.compare(0, top.size(), top) != 0)
                    continue;
                const std::string relative = name.substr(top.size());
                if (!safePath(relative))
                    return fail(trf("The download names a file outside its folder ({1}). Nothing was installed.", name));
                if (kept(target, relative, dir))
                    continue;
                hasProgram |= lower(relative) == lower(target.program);
                items.push_back({&entry, relative});
                packed += entry.csize;
            }
            if (!hasProgram)
                return fail(trf("The download has no {1}. Nothing was installed.", target.program));
            done = 0;
            total = packed != 0 ? packed : 1;
            uint64_t before = 0;
            for (const Item &item : items)
            {
                if (!zipExtract(zip, *item.entry, files / pathFromUtf8(item.relative),
                                [&](uint64_t size)
                                {
                                    done = before + size;
                                    return !cancel;
                                },
                                &err))
                    return fail(cancel ? std::string(tr("Cancelled"))
                                       : trf("The download could not be unpacked ({1}): {2}.", item.relative, err));
                before += item.entry->csize;
            }
            if (cancel)
                return fail(tr("Cancelled"));
            fs::remove(zip, ec);

            // 4. swapped in: the old file aside as <name>.old, the new one in
            // its place; any failure puts back every file swapped so far
            step = kInstalling;
            done = 0;
            total = items.empty() ? 1 : items.size();
            struct Swap
            {
                fs::path target;
                bool had;
            };
            std::vector<Swap> swapped;
            std::string failed;
            for (const Item &item : items)
            {
                const fs::path to = dir / pathFromUtf8(item.relative), old = oldOf(to);
                fs::create_directories(to.parent_path(), ec);
                const bool had = fs::exists(to, ec);
                if (had && !moveFile(to, old, true))
                {
                    failed = item.relative;
                    break;
                }
                if (!moveFile(files / pathFromUtf8(item.relative), to, false))
                {
                    if (had)
                        moveFile(old, to, true);
                    failed = item.relative;
                    break;
                }
                swapped.push_back({to, had});
                ++done;
            }
            if (!failed.empty())
            {
                bool back = true;
                for (auto swap = swapped.rbegin(); swap != swapped.rend(); ++swap)
                {
                    if (!DeleteFileW(swap->target.c_str()) && swap->had)
                        back = false;
                    if (swap->had && !moveFile(oldOf(swap->target), swap->target, true))
                        back = false;
                }
                changed = !back;
                return fail(back ? trf("{1} could not be replaced (is another program using it?). Every file was put back "
                                       "as it was.",
                                       failed)
                                 : trf("{1} could not be replaced (is another program using it?). Some files could not be "
                                       "put back: unzip the release over this folder to finish.",
                                       failed));
            }

            // 5. what is left goes at the new version's first start
            // (updateCleanup): the running program's .old cannot be deleted
            // while it runs
            for (const Swap &swap : swapped)
                if (swap.had)
                    fs::remove(oldOf(swap.target), ec);
            fs::remove_all(files, ec);
            {
                File from(work / kFromFile, "wb");
                if (from.f != nullptr)
                    std::fputs(updateCurrentVersion(target).c_str(), from.f);
            }
            std::fprintf(stderr, "[update] %zu files of %s installed\n", items.size(), release.label.c_str());
            step = kDone;
            ok = true;
            finished = true;
#endif
        });
    }

    // ---- after an update ----

    bool updateCleanup(const UpdateTarget &target, const fs::path &dir, std::string *from)
    {
        std::error_code ec;
        const fs::path work = dir / kWorkDir;
        if (!fs::is_directory(work, ec))
            return false;
        bool updated = false;
        {
            File file(work / kFromFile, "rb");
            if (file.f != nullptr)
            {
                char text[64] = {};
                const size_t size = std::fread(text, 1, sizeof(text) - 1, file.f);
                if (from != nullptr)
                    *from = std::string(text, size);
                updated = true;
            }
        }
        fs::remove(work / kFromFile, ec); // said once
        // <name>.old beside each file of the program's own folders (not the
        // ones an update leaves alone): the files the update set aside.
        // Retried for a few seconds: the program that installed it may still
        // be closing. The work folder goes once none is left, so a later
        // start tries again.
        std::thread([target, dir, work]
                    {
            bool left = true;
            for (int tries = 0; tries < 40 && left; ++tries)
            {
                if (tries != 0)
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                left = false;
                std::error_code walk, ec;
                for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, walk), end;
                     !walk && it != end; it.increment(walk))
                {
                    const fs::path path = it->path();
                    if (it->is_directory(ec))
                    {
                        std::string folder = lower(utf8(path.lexically_relative(dir)));
                        std::replace(folder.begin(), folder.end(), '\\', '/');
                        if (keptFolder(target, folder + "/"))
                            it.disable_recursion_pending();
                        continue;
                    }
                    if (path.extension() != ".old" || !it->is_regular_file(ec))
                        continue;
                    if (!fs::exists(fs::path(path).replace_extension(), ec))
                        continue; // only the copies an update set aside
                    if (!fs::remove(path, ec))
                        left = true;
                }
            }
            std::error_code ec;
            if (!left)
                fs::remove_all(work, ec); })
            .detach();
        return updated;
    }

    fs::path updateProgramDir()
    {
#ifdef _WIN32
        std::wstring path(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (size == 0)
                return fs::path();
            if (size < path.size())
            {
                path.resize(size);
                return fs::path(path).parent_path();
            }
            path.resize(path.size() * 2);
        }
#else
        return fs::path();
#endif
    }

    bool updateRestart(const UpdateTarget &target, const fs::path &dir)
    {
#ifdef _WIN32
        const fs::path program = dir / pathFromUtf8(target.program);
        std::wstring command = L"\"" + program.native() + L"\"";
        STARTUPINFOW startup = {};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process = {};
        if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
            return false;
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return true;
#else
        (void)target;
        (void)dir;
        return false;
#endif
    }

    void openInBrowser(const std::string &url)
    {
        if (url.compare(0, 8, "https://") != 0)
            return;
#ifdef _WIN32
        ShellExecuteW(nullptr, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
    }
}
