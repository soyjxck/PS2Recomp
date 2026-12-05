// Another launcher's achievements: RecompLauncher's Recomp Achievements. Only
// in a build that was given that library (PS2X_RL_ACHIEVEMENTS_SDK in
// CMakeLists.txt, empty unless whoever builds sets it): the library has a
// licence of its own, which is not this project's.
//
// Started by RecompLauncher (RL_SESSION in the environment) the game tells it,
// over the pipe that library opens, what runtime/ps2_achievements.h tells a
// Reporter:
//
//   - hello, once, as the game's id there and this build's version, with no
//     memory offered: the rules are checked here, by the runtime's own
//     rcheevos, and the launcher is told the result;
//   - an entry's id as it is unlocked (rl_ach_native), and the ids unlocked
//     before this start (rl_ach_native_earlier), which that launcher keeps
//     as casual ones;
//   - a save's load, and that a cheat or a test's switch is on;
//   - once a vertical blank its messages are read. The one that matters is
//     "quiet": the launcher shows an unlock itself, and the game's own pop-up
//     is then left out.
//
// The ids are the list's own, so the list RecompLauncher has for the game
// must be the game's list with the same ids. Started any other way, nothing
// here does anything.
//
// This has been compiled and has not been run: there was no RecompLauncher
// with a list for a PlayStation 2 game to run it against.

#if defined(PS2X_RL_ACHIEVEMENTS) // CMakeLists.txt says it to this file with the library's folder

#include "runtime/ps2_achievements.h"

#include "rl_achievements.h" // Recomp Achievements' own header

#include <cstdio>
#include <cstdlib>

namespace
{
    void unlocked(uint32_t id)
    {
        rl_ach_native(id);
    }

    void unlockedEarlier(uint32_t id)
    {
        rl_ach_native_earlier(id);
    }

    void saveLoaded()
    {
        rl_ach_save_loaded();
    }

    void casual(const char *reason)
    {
        rl_ach_casual(reason);
    }

    void frame()
    {
        rl_ach_frame();
    }

    bool quiet()
    {
        return rl_ach_quiet_toasts() != 0;
    }
}

bool ps2xAchievementsConnectLauncher(const ps2x::achievements::Identity &identity)
{
    const char *session = std::getenv("RL_SESSION");
    if (session == nullptr || session[0] == '\0')
        return false;
    rl_ach_set_info(identity.game, identity.version);
    if (!rl_ach_init("ps2", nullptr, nullptr))
    {
        std::fprintf(stderr, "[achievements] RL_SESSION is set, but the launcher's pipe did not answer\n");
        return false;
    }
    ps2x::achievements::Reporter reporter;
    reporter.unlocked = &unlocked;
    reporter.unlockedEarlier = &unlockedEarlier;
    reporter.saveLoaded = &saveLoaded;
    reporter.casual = &casual;
    reporter.frame = &frame;
    reporter.quiet = &quiet;
    ps2x::achievements::setReporter(reporter);
    std::fprintf(stderr, "[achievements] connected to RecompLauncher as %s %s\n", identity.game, identity.version);
    return true;
}

#endif // PS2X_RL_ACHIEVEMENTS
