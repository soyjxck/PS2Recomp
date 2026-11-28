// The game this program is (ps2x_launcher.h, Game), for the library's own
// files: run() keeps what the game's main() handed it.
#pragma once

#include "ps2x_launcher.h"

#include <filesystem>
#include <string>

namespace ps2x::launcher
{
    namespace fs = std::filesystem;

    const Game &game();

    // "Drakengard 2 Recompiled": the windows' title, the folder on a Mac.
    std::string productName();

    // The game's environment variable <ENVIRONMENT>_<name>: its name, and its
    // value, nullptr when it is not set or empty.
    std::string environmentName(const char *name);
    const char *environment(const char *name);
    // Sets it, for this process and those it starts.
    void setEnvironment(const char *name, const char *value);
}
