// The program around the runtime: see ps2x_launcher.h. What is started, in
// order: the setup while the game is not installed (ui/setup.cpp), else the
// launcher unless the settings say not (ui/launcher.cpp), and then the game,
// in a process of its own so that the runtime opens the first window of its
// process, as it always has.
#include "ps2x_launcher.h"
#include "game.h"
#include "install/install.h"
#include "install/vcdiff.h"
#include "saves/saves.h"
#include "ui/ui.h"
#include "runtime/ps2_settings.h"
#include "runtime/ps2_settings_menu.h"
#include "runtime/ps2_settings_store.h"
#include "ps2_crash_report.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace ps2x::launcher
{
    namespace
    {
        const Game *g_game = nullptr;

        // The arguments after the program's name, as UTF-8 whatever the code page.
        std::vector<std::string> arguments(int argc, char *argv[])
        {
            std::vector<std::string> out;
#if defined(_WIN32)
            (void)argc;
            (void)argv;
            int count = 0;
            if (wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &count))
            {
                for (int i = 1; i < count; ++i)
                    out.push_back(utf8(fs::path(wide[i])));
                LocalFree(wide);
            }
#else
            for (int i = 1; i < argc; ++i)
                out.emplace_back(argv[i]);
#endif
            return out;
        }

        // A variable given a value unless it has one: an empty one has none.
        void setDefault(const char *name, const char *value)
        {
            if (const char *set = std::getenv(name); set && *set)
                return;
#if defined(_WIN32)
            _putenv_s(name, value);
#else
            setenv(name, value, 1);
#endif
        }

#if defined(_WIN32)
        DWORD WINAPI flushOutput(LPVOID)
        {
            for (;;)
            {
                Sleep(200);
                std::fflush(stdout);
            }
        }

        // What is printed into a file is written out five times a second: a
        // line at a time would be a write each, and under an antivirus's scan
        // a slow one, on whichever thread printed it. Errors are not held
        // back, so that the file ends where a crash did.
        void flushNowAndThen()
        {
            if (const HANDLE thread = CreateThread(nullptr, 0, flushOutput, nullptr, 0, nullptr))
                CloseHandle(thread);
        }

        // Make `handle` the process's standard output and error, as a
        // parent's redirection would: the Win32 handles and the C runtime's
        // descriptors 1 and 2, which the streams already use. (Not freopen:
        // it moves the streams onto new descriptors and leaves 1 and 2
        // without a handle.)
        void outputTo(HANDLE handle)
        {
            SetStdHandle(STD_OUTPUT_HANDLE, handle);
            SetStdHandle(STD_ERROR_HANDLE, handle);
            // Started with no standard handles at all (a double click), the
            // streams have no descriptor yet: give them one first.
            FILE *ignored = nullptr;
            if (_fileno(stdout) < 0)
                freopen_s(&ignored, "NUL", "w", stdout);
            if (_fileno(stderr) < 0)
                freopen_s(&ignored, "NUL", "w", stderr);
            const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_TEXT | _O_APPEND);
            if (fd < 0)
                return;
            _dup2(fd, 1);
            _dup2(fd, 2);
            if (_fileno(stdout) > 2)
                _dup2(fd, _fileno(stdout));
            if (_fileno(stderr) > 2)
                _dup2(fd, _fileno(stderr));
            if (fd > 2 && fd != _fileno(stdout) && fd != _fileno(stderr))
                _close(fd);
            std::setvbuf(stdout, nullptr, _IONBF, 0);
            std::setvbuf(stderr, nullptr, _IONBF, 0);
        }

        std::wstring wide(const std::string &text)
        {
            std::wstring out(text.size() + 1u, L'\0');
            out.resize(static_cast<size_t>(
                std::max(0, MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), static_cast<int>(out.size())) - 1)));
            return out;
        }
#endif

        // The Windows build is a windowed program, so that a double click
        // opens no console. What it prints goes where a parent redirects it
        // (the logs of the tools, and the launcher's own for the game it
        // starts), else to the console of the terminal that started it, else
        // to <program>.log in `folder`, the run before it kept as
        // <program>.prev.log.
        void routeOutput(const fs::path &folder)
        {
#if defined(_WIN32)
            const auto usable = [](HANDLE handle)
            { return handle != nullptr && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN; };
            const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE), errors = GetStdHandle(STD_ERROR_HANDLE);
            if (usable(output) || usable(errors))
            {
                // Only one of the two redirected (`program --install x > log`
                // from a prompt: the other is the prompt's console, which a
                // windowed program does not have): both go where the one does.
                if (!usable(output) || !usable(errors))
                {
                    HANDLE both = nullptr;
                    if (DuplicateHandle(GetCurrentProcess(), usable(output) ? output : errors, GetCurrentProcess(), &both,
                                        0, FALSE, DUPLICATE_SAME_ACCESS))
                        outputTo(both);
                }
                if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_DISK)
                    flushNowAndThen();
                return;
            }
            // (Linked as a console program it has the console already, which is "access denied" here.)
            if (AttachConsole(ATTACH_PARENT_PROCESS) || GetLastError() == ERROR_ACCESS_DENIED)
            {
                const HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (console != INVALID_HANDLE_VALUE)
                    outputTo(console);
                return;
            }
            std::error_code ec;
            fs::create_directories(folder, ec);
            const fs::path log = folder / (std::string(game().program) + ".log");
            fs::rename(log, folder / (std::string(game().program) + ".prev.log"), ec);
            // Append-only, so that the two streams never overwrite each other.
            const HANDLE file = CreateFileW(log.c_str(), FILE_APPEND_DATA | SYNCHRONIZE,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return;
            outputTo(file);
            static char buffer[1u << 16];
            std::setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));
            flushNowAndThen();
#else
            (void)folder;
#endif
        }

        // The game in a process of its own (this program again, with --play),
        // waited for: *code is what it returned. False if it could not be
        // started.
        bool playInOwnProcess(int *code)
        {
            const fs::path self = executablePath();
            std::fflush(nullptr);
#if defined(_WIN32)
            std::wstring command = L"\"" + self.wstring() + L"\" --play";
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            // What this process prints into a file or a pipe, the game prints
            // into as well. A console is not handed down: the game finds the
            // terminal's by itself (routeOutput), through this process.
            startup.dwFlags = STARTF_USESTDHANDLES;
            const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE), errors = GetStdHandle(STD_ERROR_HANDLE);
            const auto handedDown = [](HANDLE handle) -> HANDLE
            {
                if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
                    return nullptr;
                const DWORD type = GetFileType(handle);
                if (type != FILE_TYPE_DISK && type != FILE_TYPE_PIPE)
                    return nullptr;
                return SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ? handle : nullptr;
            };
            startup.hStdOutput = handedDown(output);
            startup.hStdError = handedDown(errors);
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
                                &process))
                return false;
            CloseHandle(process.hThread);
            // This process only waits from here on: it gives its memory back.
            SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            WaitForSingleObject(process.hProcess, INFINITE);
            DWORD returned = 0;
            GetExitCodeProcess(process.hProcess, &returned);
            CloseHandle(process.hProcess);
            *code = static_cast<int>(returned);
            return true;
#else
            const std::string path = self.string();
            char play[] = "--play";
            char *const arguments[] = {const_cast<char *>(path.c_str()), play, nullptr};
            execv(path.c_str(), arguments); // in the place of this process: it returns only if it could not
            (void)code;
            return false;
#endif
        }

#if defined(_WIN32)
        UINT g_consolePage = 0; // the console's code page as it was found

        void consoleAsItWas()
        {
            SetConsoleOutputCP(g_consolePage);
        }
#endif

        // What the command line's commands say has paths in it, and words in
        // the player's language: UTF-8, which a Windows console takes for
        // its own code page unless told. It is told, and at the program's end
        // put back as it was. Nothing to do where the output is not a
        // console, or the console is not this program's.
        void consoleInUtf8()
        {
#if defined(_WIN32)
            const UINT page = GetConsoleOutputCP(); // 0 without a console
            if (page != 0 && page != CP_UTF8 && SetConsoleOutputCP(CP_UTF8))
            {
                g_consolePage = page;
                std::atexit(consoleAsItWas);
            }
#endif
        }

        void noWindow(const fs::path &base)
        {
            const std::string text = trf("Setup could not open its window.\n\n"
                                         "The game can be installed from a command prompt instead:\n\n"
                                         "{1} --install <the disc's .iso, or the folder holding its files>\n\n"
                                         "It is installed in {2}",
                                         game().program, utf8(base));
#if defined(_WIN32)
            MessageBoxW(nullptr, wide(text).c_str(), wide(productName()).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#endif
            std::fprintf(stderr, "%s\n", text.c_str());
        }

        int usage()
        {
            const char *program = game().program;
            const int pad = static_cast<int>(std::strlen(program));
            std::printf("usage: %s                      start the game: the setup first if it is not installed,\n"
                        "       %*s                      else the launcher\n"
                        "       %s --play               start the game at once, without the launcher\n"
                        "       %s --launcher           open the launcher\n"
                        "       %s --setup              open the setup\n"
                        "       %s --install <disc> [<patch>]\n"
                        "       %*s                      install from an .iso or the folder holding the disc's files,\n"
                        "       %*s                      and a patch of it the game knows (an undub's .xdelta)\n"
                        "       %s --prepare [--game=<disc>]   the same install for another launcher: no window,\n"
                        "       %*s                      its progress as lines\n"
                        "       %s --check <disc>       say whether an .iso or a folder is the game's disc\n"
                        "       %s --patch <patch> <file> <result>\n"
                        "       %*s                      apply a patch (.xdelta, VCDIFF) to a file, into a new one\n"
                        "       %s --import-saves <card or save> [--card=2] [--replace] [--all]\n"
                        "       %*s                      put the game's saves from a memory card (.ps2, a folder)\n"
                        "       %*s                      or a save (.psu, .max, .sps, .xps) on the game's card\n"
                        "       %s --export-save <name> <file.psu> [--card=2]\n"
                        "       %*s                      write a save of the game's card as a .psu\n"
                        "       %s --list-saves [<card or save>]\n"
                        "       %*s                      list the saves on the game's cards, or in a file\n"
                        "       %s <guest executable>   run the runtime on that file\n",
                        program, pad, "", program, program, program, program, pad, "", pad, "", program, pad, "", program,
                        program, pad, "", program, pad, "", pad, "", program, pad, "", program, pad, "", program);
            return 1;
        }

        // The settings file the port ships, put where a player's is missing.
        void writeMissingSettings()
        {
            std::error_code ec;
            const char *named = std::getenv("PS2X_SETTINGS");
            if ((named && *named) || !*game().defaultSettings || fs::exists("settings.ini", ec))
                return;
            if (FILE *out = std::fopen("settings.ini", "wb"))
            {
                std::fwrite(game().defaultSettings, 1, std::strlen(game().defaultSettings), out);
                std::fclose(out);
            }
        }

        // --prepare: the setup's work for a launcher that runs it with no
        // window (install/install.h, prepare). A player with no settings yet
        // gets the port's, with the game started at once ([launcher] show =
        // off): the launcher that ran this is the one they use, and Launcher
        // at Start, on this launcher's own System page, turns it back on.
        // Settings a player already has are left as they are.
        int prepareForLauncher(const fs::path &base, const std::vector<std::string> &arguments)
        {
            std::error_code ec;
            fs::create_directories(base, ec);
            fs::current_path(base, ec);
            if (ec)
            {
                std::printf("cannot enter %s: %s\n", utf8(base).c_str(), ec.message().c_str());
                return 1;
            }
            const char *named = std::getenv("PS2X_SETTINGS");
            if (!(named && *named) && *game().defaultSettings && !fs::exists("settings.ini", ec))
            {
                const std::string text = ps2x::settingsFileWith(game().defaultSettings, {{"launcher.show", "off"}});
                if (FILE *out = std::fopen("settings.ini", "wb"))
                {
                    std::fwrite(text.data(), 1, text.size(), out);
                    std::fclose(out);
                }
            }
            return prepareCli(base, arguments);
        }

        // Is the launcher to open at this start: [launcher] show is not off
        // (<ENVIRONMENT>_LAUNCHER wins over the file), or the player holds
        // Shift.
        bool launcherWanted()
        {
#if defined(_WIN32)
            if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)
                return true;
#endif
            return ps2x::settingOn(environmentName("LAUNCHER").c_str(), "launcher.show", true);
        }
    }

    const Game &game()
    {
        return *g_game;
    }

    std::string productName()
    {
        return std::string(game().name) + " Recompiled";
    }

    std::string environmentName(const char *name)
    {
        return std::string(game().environment) + "_" + name;
    }

    const char *environment(const char *name)
    {
        const char *value = std::getenv(environmentName(name).c_str());
        return value && *value ? value : nullptr;
    }

    void setEnvironment(const char *name, const char *value)
    {
#if defined(_WIN32)
        _putenv_s(environmentName(name).c_str(), value);
#else
        setenv(environmentName(name).c_str(), value, 1);
#endif
    }

    int run(int argc, char *argv[], const Game &described)
    {
        g_game = &described;
        // First of all, in the launcher's process and in the game's (this
        // program again): whichever dies says so in the log.
        ps2x::installCrashReport();
        const fs::path base = installBase();
        routeOutput(base);
        ps2x::setSettingDefaults(described.defaultSettings);

        const std::vector<std::string> args = arguments(argc, argv);
        const std::string first = args.empty() ? std::string() : args[0];
        if (first == "--help" || first == "-h")
            return usage();
        // What these three say is for a person to read, or for a launcher
        // to show one: in the player's language (runtime/ps2_lang.h), which
        // is PS2X_UI_LANGUAGE's, else the settings file's where the command
        // is given in the install's folder, else the system's.
        if (first == "--install" || first == "--prepare" || first == "--check" || first == "--patch" ||
            first == "--import-saves" || first == "--export-save" || first == "--list-saves")
            consoleInUtf8();
        if (first == "--install")
            return args.size() == 2 || args.size() == 3
                       ? installCli(base, pathFromUtf8(args[1]), args.size() == 3 ? pathFromUtf8(args[2]) : fs::path())
                       : usage();
        if (first == "--prepare")
            return prepareForLauncher(base, std::vector<std::string>(args.begin() + 1, args.end()));
        if (first == "--check")
            return args.size() == 2 ? checkCli(pathFromUtf8(args[1])) : usage();
        if (first == "--patch")
            return args.size() == 4 ? vcdiff::patchCli(pathFromUtf8(args[1]), pathFromUtf8(args[2]), pathFromUtf8(args[3]))
                                    : usage();
        if (first == "--import-saves" || first == "--export-save" || first == "--list-saves")
        {
            const std::vector<std::string> rest(args.begin() + 1, args.end());
            const int result = first == "--import-saves"  ? importSavesCli(base, rest)
                               : first == "--export-save" ? exportSaveCli(base, rest)
                                                          : listSavesCli(base, rest);
            return result == 2 ? usage() : result;
        }
        const bool ours = first == "--play" || first == "--launcher" || first == "--setup";
        if (ours && args.size() != 1)
            return usage();
        if (!args.empty() && !ours)
            return described.runtimeMain(argc, argv); // a guest executable: the runtime as it is

        // settings.ini, the memory cards and the guest executable are found from here.
        std::error_code ec;
        fs::create_directories(base, ec);
        fs::current_path(base, ec);
        if (ec)
        {
            std::fprintf(stderr, "cannot enter %s: %s\n", utf8(base).c_str(), ec.message().c_str());
            return 1;
        }
        writeMissingSettings();

        const bool ready = installed(base).ready();
        const bool setup = first == "--setup" || !ready;
        if (setup || first == "--launcher" || (first != "--play" && launcherWanted()))
        {
            if (described.addSettingRows)
                described.addSettingRows(); // the launcher's Settings show them
            const int result = runFrontEnd(base, setup ? FirstPage::Setup : FirstPage::Launcher);
            if (result < 0 && !ready)
            {
                noWindow(base);
                return 1;
            }
            if (result == kQuit)
                return 0;
            if (result == kPlay)
            {
                int code = 0;
                if (playInOwnProcess(&code))
                    return code;
                std::fprintf(stderr, "the game could not be started in a process of its own; starting it in this one\n");
            }
            // No window could be opened (or no process started): the game starts here, as it would without a launcher.
        }

        for (const EnvironmentDefault &variable : described.environmentDefaults)
            setDefault(variable.name, variable.value);
        setDefault("PS2X_WINDOW_TITLE", described.name); // the game's window is the game's, not the runtime's
        std::string boot = bootPath();
        char *runtimeArguments[] = {argv[0], boot.data(), nullptr};
        return described.runtimeMain(2, runtimeArguments);
    }
}
