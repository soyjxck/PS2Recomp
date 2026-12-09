#ifndef PS2_SETTINGS_MENU_H
#define PS2_SETTINGS_MENU_H

// The settings menu: pages of settings over the game's picture, worked with
// the pad or the keyboard, for what the settings file holds.
//
// F2 opens and closes it, and so do L3 and R3 pressed together (the two
// sticks pressed in), which the game hears of as well but few games mind. While it
// is open the game stands still and its pad is at rest. Up and down pick a
// line, left and right change its value, L1 and R1 turn the page, circle or
// START closes. A change is put into the settings file when the menu
// closes, and into effect at once where the line knows how (`apply`); the
// others say that they wait for the next start.
//
// Every page ends with two lines that do something, with cross: Restore
// Defaults, and Quit to Desktop, which asks first (No is what it shows; right
// for Yes, cross to confirm, circle to take the question back) and then ends
// the program as closing its window does.
//
// The runtime puts in the lines for the picture; a game adds its own, or
// its own in the place of one of those, with addSettingRow() before the
// window opens (a game override's apply function is a good place). The menu
// is drawn with the debug windows' library, so a build without
// PS2X_ENABLE_DEBUG_UI has none, and a run driven by PS2X_PAD_SCRIPT has
// none either.
//
// A line's words - its page, its label, its description and its choices'
// texts - are given in English, and pages are told apart by their English
// names. The menu, and a launcher that lists the same lines, show them in
// the player's language where a catalogue has them (runtime/ps2_lang.h; a
// game marks its own with TR_NOOP("...") for the translators' list) and as
// they are given where none has. Where there is a translation to choose,
// the System page has a line for the language, [launcher] language
// (PS2X_UI_LANGUAGE).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2x
{
    struct SettingChoice
    {
        std::string value; // as the settings file has it
        std::string text;  // as the menu shows it, in English
    };

    // One line of the menu: a setting and the values to choose from.
    struct SettingRow
    {
        std::string page;        // the page it is on: "Graphics", "Game"...
        std::string key;         // "section.key" in the settings file
        std::string environment; // the variable that overrides the file, or ""
        std::string label;
        std::string description; // a line or two, shown under the lines
        std::string after;       // the key of the line this one goes under, or "" for the page's end
        std::vector<SettingChoice> choices;
        size_t otherwise = 0; // the choice in force when nothing is set
        // Puts a value into effect while the game runs; called on the
        // thread with the window, between two frames. Without one the
        // setting is read when the game starts, and the menu says that a
        // change waits for that.
        std::function<void(const std::string &value)> apply;
        // The value in force now, for a setting that something besides the
        // menu changes (a key that switches the full screen). Asked each
        // time the menu opens.
        std::function<std::string()> current;
    };

    // Lines appear in the order they are added, pages in the order their
    // first lines are; a line with the key of one already there takes its
    // place. On the thread with the window, before the menu is first opened.
    void addSettingRow(SettingRow row);

    // Every line the menu has, the runtime's and the game's, in the menu's
    // order: for a launcher that shows the same settings before the game
    // starts. The game's are those added by now.
    std::vector<SettingRow> settingRows();

    // The choice of `row` that a value written in the settings file or the
    // environment means: the same word, the same number written another
    // way, or on and off however they are written. -1 when it is none of
    // them.
    int settingChoice(const SettingRow &row, const std::string &written);

    // What a game ships in its settings file, as that file's text: Restore
    // Defaults then puts a line back to the value the file has for it, and
    // to its `otherwise` only where the file has none. Before the menu is
    // first opened.
    void setSettingDefaults(const std::string &settingsFile);

    // The choice Restore Defaults puts a line back to.
    size_t settingDefault(const SettingRow &row);

    // What that shipped file has for a key ("section.key"); "" where it has
    // nothing, or no file was given. For a setting that is not a line of the
    // menu (a key binding).
    std::string settingShipped(const std::string &key);

    // The menu as it is to be drawn: its words in the player's language.
    struct SettingsMenuLine
    {
        std::string label;
        std::string value;   // empty for a line that does something
        bool before = false; // there is a value to the left
        bool after = false;  // and to the right
        bool waits = false;  // changed, and in force from the next start
    };

    struct SettingsMenuState
    {
        bool open = false;
        std::vector<std::string> pages;
        size_t page = 0;
        std::vector<SettingsMenuLine> lines; // of the page that is open
        size_t line = 0;
        std::string description; // of the line picked
        std::string keys;        // which buttons do what, on the device in use
        std::string notice;      // a line for the corner of the picture while the menu is shut
        float noticeStrength = 0.0f; // 0..1
        std::string overlay;         // the performance read-out for the top left corner; "" while it is off
    };

    // Once for every pass of the host's loop, on the thread with the window
    // and between two frames: reads the pad and the keys, moves about,
    // changes and applies.
    void settingsMenuFrame();

    // What there is to draw. Until this has been asked for once the menu
    // does not open: nothing would show it.
    const SettingsMenuState &settingsMenuState();

    // Is it open? Any thread.
    bool settingsMenuOpen();

    // Quit to Desktop has been confirmed: the host's loop asks after each
    // frame, beside whether the window was closed, and ends the same way.
    // Any thread.
    bool settingsMenuQuits();

    // [system] unfocused (PS2X_UNFOCUSED): what the game does while its
    // window is not the one in front, another over it or minimised.
    //   run    plays on, as it always has (the default);
    //   mute   plays on without sound;
    //   pause  stands still as it does under the open menu, without sound,
    //          until the window is in front again; the pad is then at rest
    //          until every button has been let go, so that the click or the
    //          key that brought the window back is not the game's.
    // The silence is ps2x::audio::setMuted (ps2_audio_output.h). Once for
    // every pass of the host's loop, on the thread with the window, with
    // whether the window has the focus. A run driven by PS2X_PAD_SCRIPT
    // plays on whatever is set: a test's window is seldom in front.
    void windowFocusFrame(bool focused);

    // [display] perf_overlay (PS2X_PERF_OVERLAY): a small read-out in the
    // window's top left corner, off unless set. It has the frames the
    // window shows each second, and the game's speed in percent of full
    // speed: the vblanks the EE got through against the clock, which is
    // what PS2X_PERF_LOG prints. It is drawn with the menu and by the same
    // library, so under every graphics API, and a build without
    // PS2X_ENABLE_DEBUG_UI has none.
    //
    // The host's loop asks performanceOverlayOn() each pass, which costs a
    // load, and only while it is on calls performanceOverlayFrame, once a
    // pass, with the EE's count of vblanks and how many of them make a
    // second at full speed. Twice a second that makes the read-out's text
    // anew (SettingsMenuState::overlay). On the thread with the window.
    bool performanceOverlayOn();
    void setPerformanceOverlay(bool on);
    void performanceOverlayFrame(uint64_t vblanks, double vblanksPerSecond);
}

// The drawing, with the debug windows' library (ps2_settings_menu_ui.cpp):
// once after that library is set up, and inside each of its frames.
void ps2xSetupSettingsMenuUi();
void ps2xDrawSettingsMenu(const ps2x::SettingsMenuState &menu);
// PS2X_SETTINGS_MENU_GRAB=<prefix>: the window as a PNG each time what the
// menu shows has changed, for tests. After the library's frame has ended.
void ps2xGrabSettingsMenu(const ps2x::SettingsMenuState &menu);

#endif // PS2_SETTINGS_MENU_H
