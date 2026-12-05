// The launcher's Achievements panel (ui/launcher.cpp opens it from its menu,
// for a game that gives a list: Game::achievements): every entry of the list
// that is on, under the list's headings, with its points and whether and
// when the player unlocked it, and how far along they are at the top.
//
// It reads the game's list and the player's unlock file itself, with the
// runtime's own readers (runtime/ps2_achievements.h), and writes nothing.
//
// Tests: <ENVIRONMENT>_LAUNCHER_OPEN=achievements[:<n>] opens it at start (n:
// 0 all, 1 the unlocked, 2 the locked), and
// <ENVIRONMENT>_ACHIEVEMENTS_SCROLL=<design units> starts its list that far
// down.
#pragma once

#include "ui/look.h"
#include "runtime/ps2_achievements.h"

#include <string>

namespace ps2x::launcher
{
    struct AchievementsPanel
    {
        ps2x::achievements::List list;
        ps2x::achievements::Totals totals;
        bool listed = false; // the game has a list, with entries to show
        int filter = 0;      // all, the unlocked, the locked
        int scrolled = 0;    // frames the test's scroll has been asked for

        // The game's list and the player's unlock file, read: as the
        // launcher opens, and each time the panel does.
        void read();
        // A line for under the menu's entry: "3 of 28 · 15 of 250 points".
        std::string summary() const;
        // The panel's content. With `focus` its first item takes the
        // keyboard's or a controller's focus.
        void draw(look::Kit &kit, ImVec2 body, ImVec2 size, bool focus);
    };
}
