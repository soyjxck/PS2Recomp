#ifndef PS2_ACHIEVEMENTS_H
#define PS2_ACHIEVEMENTS_H

// Achievements: things to do in a game, each with a rule on the game's
// memory that says when it has been done, checked once a vertical blank. A
// game that has a list hands it over when it starts and calls frame() from
// its vertical blank; a game that has none calls nothing here, and nothing
// here does anything.
//
// The list is a JSON text the game ships:
//
//   { "game": "Drakengard 2 (USA, SLUS-21373)",
//     "groups": [ { "id": "story", "title": "The Story" }, ... ],
//     "achievements": [
//       { "id": 100, "title": "...", "description": "...", "points": 5,
//         "type": "progression", "group": "story",
//         "trigger": "0x 0057919c=200_d0x 0057919c=2_...",
//         "enabled": true, "reason": "" }, ... ] }
//
// "trigger" is a rule in RetroAchievements' syntax, checked by rcheevos
// (third_party/rcheevos, its runtime part). An address in a rule is the
// PlayStation 2's as that syntax numbers it: main memory at its own guest
// address (0x00000000 to 0x01FFFFFF), the scratchpad after it (0x02000000 to
// 0x02003FFF). An entry with "enabled": false stays in the list, and is
// neither checked nor shown, with "reason" saying why: a rule nobody has seen
// fire in the game yet. PS2X_ACHIEVEMENTS_ALL=1 turns every entry on, to try
// those.
//
// What is unlocked is kept in a file of the player's, beside the settings
// file: achievements.json (unlockFile() says where exactly). It is JSON too,
// one line an unlock, written anew at each unlock by way of a second file
// put in its place, and it is read when the game starts: an entry that is in
// it is not checked again.
//
// Loading a save must unlock nothing, whatever the save holds. Three things
// see to that, and a list should not lean on the last two alone:
//   - a rule is written as a change ("was 2 and is now 200"), with a guard
//     that the game's clock did not jump in the same vertical blank;
//   - the game says when a save goes into memory (saveLoading(), then
//     saveLoaded()): nothing is checked meanwhile, and afterwards every rule
//     starts over, which with rcheevos means that it must be seen false once
//     before it can fire;
//   - more than three rules that fire in one vertical blank are taken for a
//     load nobody announced: none of them is unlocked, and the rules start
//     over.
//
// Casual: an unlock made while a cheat or a test's switch was on is kept as
// such (casual(reason)), apart from the others, and stays one for the rest
// of the run. It is earned again, as a plain one, the first time its rule
// fires in a run without.
//
// An unlock shows a pop-up in the window's top right corner, one at a time,
// drawn with the settings menu's library and by the same path
// (ps2xDrawAchievementPopup), so under every graphics API; a build without
// PS2X_ENABLE_DEBUG_UI has none. [achievements] popups (PS2X_ACHIEVEMENT_POPUPS)
// turns them off; the line for it is in the menu of a game that asks for it
// (addSettingRow()). Unlocks are kept all the same.
//
// Tests: PS2X_ACHIEVEMENT_PREVIEW=<id>[c][@<seconds>][,...] shows the pop-up of
// an entry at that emulated time (at once without one; with a c after the id,
// as a casual one) and unlocks nothing;
// PS2X_ACHIEVEMENTS_FILE=<file> is the unlock file; PS2X_ACHIEVEMENT_LIST=<file>
// is read in the place of the game's list. Every unlock is a line of the log,
// "[achievements] ...".

#include <cstdint>
#include <string>
#include <vector>

namespace ps2x::achievements
{
    // One entry of a list, and what the player's unlock file has for it.
    struct Entry
    {
        uint32_t id = 0;
        std::string title, description;
        std::string group;   // the id of the heading it is listed under, or ""
        std::string type;    // "progression", "win_condition" or "": as RetroAchievements has it
        std::string trigger; // the rule
        int points = 0;
        bool enabled = true; // false: listed, but neither checked nor shown
        std::string reason;  // why it is off
        bool unlocked = false;
        int64_t when = 0;    // seconds since 1970; 0 where the file does not say
        std::string casual;  // why the unlock is a casual one ("cheats"), or ""
    };

    struct Group
    {
        std::string id, title;
    };

    struct List
    {
        std::string game; // whose list it is, as the list says it
        std::vector<Group> groups;
        std::vector<Entry> entries; // in the list's order
    };

    // Of the entries that are on.
    struct Totals
    {
        int entries = 0, unlocked = 0, casual = 0;
        int points = 0, unlockedPoints = 0;
    };

    // ---- for a launcher: the list and the file, without a game running ----

    // The list a game ships, or the file PS2X_ACHIEVEMENT_LIST names in its
    // place: its text.
    std::string listText(const char *shipped);

    // A list's text as its entries. False, with why in *error, for a text
    // that is no list; an entry without an id or a rule is left out.
    bool readList(const std::string &json, List &list, std::string *error = nullptr);

    // The player's unlock file: PS2X_ACHIEVEMENTS_FILE, else achievements.json
    // beside the settings file (where the game was started, unless
    // PS2X_SETTINGS names another file: then beside that one). "" for a run
    // whose settings file is no file at all (a test's, on the null device):
    // such a run keeps its unlocks until it ends and writes nothing.
    std::string unlockFile();

    // What an unlock file holds, put into the entries of `list`. False where
    // there is no such file, or it cannot be read.
    bool readUnlocks(const std::string &file, List &list);

    Totals totals(const List &list);

    // ---- for a game ------------------------------------------------------

    // Somewhere else that is told what happens: another launcher's
    // achievements, where a build has them. Each may be nullptr.
    struct Reporter
    {
        void (*unlocked)(uint32_t id) = nullptr;        // as it happens
        void (*unlockedEarlier)(uint32_t id) = nullptr; // had before this start; once each, at the start
        void (*saveLoaded)() = nullptr;
        void (*casual)(const char *reason) = nullptr;
        void (*frame)() = nullptr; // once a vertical blank
        bool (*quiet)() = nullptr; // it shows unlocks itself: no pop-up of ours
    };

    // Who the game is to such a place.
    struct Identity
    {
        const char *game = "";    // "dod2-recomp"
        const char *version = ""; // "0.1.0"
    };

    // The game's list (listText() is applied to it), once, as the game
    // starts. False when there is no rule to check: nothing else here then
    // does anything.
    bool start(const char *listJson, const Identity &identity = {});

    // Once a vertical blank, on the thread that runs the game: `rdram` is
    // main memory (32 MB), `scratchpad` the 16 KB at guest 0x70000000 or
    // nullptr, `tick` the count of vertical blanks since the game started.
    void frame(const uint8_t *rdram, uint64_t tick, const uint8_t *scratchpad = nullptr);

    // A save is about to be put into the game's memory: nothing is checked
    // from here until saveLoaded(), which says whether it went in.
    void saveLoading();
    void saveLoaded(bool loaded = true);

    // From now to the end of the run unlocks are casual ones: a cheat is on,
    // or a test's switch. The first reason given is the one kept.
    void casual(const char *reason);

    // The list with what is unlocked by now. Any thread.
    List listed();

    void setReporter(const Reporter &reporter);

    // The line of the settings menu that turns the pop-ups off
    // ([achievements] popups), for a game that has a list: beside its own
    // lines, before the menu is first opened (runtime/ps2_settings_menu.h).
    void addSettingRow();
    void setPopups(bool on);

    // ---- the pop-up, for what draws it -----------------------------------

    struct Popup
    {
        std::string title, description;
        int points = 0;
        bool casual = false;
        float in = 0.0f; // 0 outside the window, 1 in its place
    };

    // Is there one to draw, showing or waiting? Any thread; costs a load.
    bool popupDue();

    // Once a frame of the window, on its thread: the pop-up as it is to be
    // drawn now. False when there is none.
    bool popupFrame(Popup &popup);
}

// The pop-up drawn, with the settings menu's library (ps2_settings_menu_ui.cpp):
// inside a frame of it, which the host opens while popupDue().
void ps2xDrawAchievementPopup();

// Another launcher's achievements (ps2_achievements_recomplauncher.cpp, in a
// build given PS2X_RL_ACHIEVEMENTS_SDK): connects when that launcher started
// the game, and then sets the reporter. False otherwise, and always in a
// build without.
bool ps2xAchievementsConnectLauncher(const ps2x::achievements::Identity &identity);

#endif // PS2_ACHIEVEMENTS_H
