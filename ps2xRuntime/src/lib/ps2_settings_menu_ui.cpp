#include "runtime/ps2_lang.h"
#include "runtime/ps2_settings_menu.h"
#include "runtime/ps2_video.h"

// The settings menu drawn (runtime/ps2_settings_menu.h): a panel over the
// game's picture, laid out in units of the window's height so that it is the
// same at any size. Built with the debug windows, whose library it uses; it
// draws on that library's foreground list and has no window of its own, so
// it takes no input and nothing of the debug windows' state.
//
// Its words come in the player's language (runtime/ps2_lang.h), and other
// languages' are longer than the English the panel was laid out for: a line
// that would run out of its room is drawn smaller, down to about three
// quarters of its size.

#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)

#include "imgui.h"
#include "raylib.h"
#include "rlgl.h"

#include "ps2_achievements_popup_ui.h" // the pop-up of an unlocked achievement, drawn

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
    ImFont *g_font = nullptr; // a face of the system's; the library's own when there is none

    // PS2X_UI_FONT, else the first of the system's that is there.
    std::string fontFile()
    {
        if (const char *named = std::getenv("PS2X_UI_FONT"); named && *named)
            return named;
        std::vector<std::string> candidates;
#if defined(_WIN32)
        const char *windows = std::getenv("WINDIR");
        const std::string fonts = std::string(windows && *windows ? windows : "C:\\Windows") + "\\Fonts\\";
        candidates = {fonts + "segoeui.ttf", fonts + "arial.ttf", fonts + "tahoma.ttf"};
#elif defined(__APPLE__)
        candidates = {"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/HelveticaNeue.ttc",
                      "/System/Library/Fonts/Supplemental/Arial.ttf"};
#else
        candidates = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                      "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                      "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                      "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                      "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                      "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                      "/usr/share/fonts/google-noto/NotoSans-Regular.ttf"};
#endif
        for (const std::string &candidate : candidates)
            if (FileExists(candidate.c_str()))
                return candidate;
        return {};
    }

    constexpr ImU32 kPanel = IM_COL32(17, 17, 21, 240);
    constexpr ImU32 kEdge = IM_COL32(255, 255, 255, 34);
    constexpr ImU32 kRule = IM_COL32(255, 255, 255, 26);
    constexpr ImU32 kTitle = IM_COL32(255, 255, 255, 255);
    constexpr ImU32 kText = IM_COL32(226, 226, 232, 255);
    constexpr ImU32 kDim = IM_COL32(150, 150, 162, 255);
    constexpr ImU32 kFaint = IM_COL32(96, 96, 108, 255);
    constexpr ImU32 kKeys = IM_COL32(128, 128, 140, 255);
    constexpr ImU32 kAccent = IM_COL32(222, 176, 92, 255);
    constexpr ImU32 kPicked = IM_COL32(222, 176, 92, 44);
    constexpr ImU32 kWaits = IM_COL32(236, 190, 110, 255);

    struct Pen
    {
        ImDrawList *list;
        ImFont *font;

        ImVec2 size(float height, const std::string &text, float wrap = 0.0f) const
        {
            return font->CalcTextSizeA(height, FLT_MAX, wrap, text.c_str(), text.c_str() + text.size());
        }

        void text(float height, ImVec2 at, ImU32 colour, const std::string &text, float wrap = 0.0f) const
        {
            list->AddText(font, height, at, colour, text.c_str(), text.c_str() + text.size(), wrap);
        }

        // The height to draw `text` at for it to be no wider than `room`:
        // `height`, or less for a line too long, down to 0.72 of it.
        float fitted(float height, const std::string &text, float room) const
        {
            const float width = size(height, text).x;
            return width <= room || width <= 0.0f ? height : std::max(height * 0.72f, height * room / width);
        }

        // And for a paragraph wrapped at `wrap` to be no taller than `room`.
        float fittedWrapped(float height, const std::string &text, float wrap, float room) const
        {
            float fits = height;
            while (fits > height * 0.72f && size(fits, text, wrap).y > room)
                fits -= height * 0.04f;
            return fits;
        }

        // A small arrow-head pointing left (-1) or right (1), its middle at `at`.
        void arrow(ImVec2 at, float reach, int towards, ImU32 colour) const
        {
            const float tip = at.x + reach * 0.5f * static_cast<float>(towards);
            const float back = at.x - reach * 0.5f * static_cast<float>(towards);
            list->AddTriangleFilled(ImVec2(tip, at.y), ImVec2(back, at.y - reach * 0.7f), ImVec2(back, at.y + reach * 0.7f),
                                    colour);
        }
    };

    void drawNotice(const Pen &pen, const ps2x::SettingsMenuState &menu, ImVec2 screen, float unit)
    {
        const float height = 17.0f * unit;
        const ImVec2 size = pen.size(height, menu.notice);
        const ImVec2 at(22.0f * unit, screen.y - 22.0f * unit - size.y);
        const float strength = std::clamp(menu.noticeStrength, 0.0f, 1.0f);
        const ImVec2 pad(10.0f * unit, 6.0f * unit);
        pen.list->AddRectFilled(ImVec2(at.x - pad.x, at.y - pad.y), ImVec2(at.x + size.x + pad.x, at.y + size.y + pad.y),
                                IM_COL32(0, 0, 0, static_cast<int>(150.0f * strength)), 6.0f * unit);
        pen.text(height, at, IM_COL32(240, 240, 244, static_cast<int>(235.0f * strength)), menu.notice);
    }

    // The performance read-out: one small line in the top left corner. Its
    // plate is as wide as the widest it usually says, so that it does not
    // twitch as the digits change.
    void drawOverlay(const Pen &pen, const std::string &text, float unit)
    {
        const float height = 15.0f * unit;
        const ImVec2 usual = pen.size(height, ps2x::trf("{1} fps   {2}% speed", "000", "000"));
        const float width = std::max(usual.x, pen.size(height, text).x);
        const ImVec2 at(14.0f * unit, 12.0f * unit);
        const ImVec2 pad(8.0f * unit, 4.0f * unit);
        pen.list->AddRectFilled(ImVec2(at.x - pad.x, at.y - pad.y), ImVec2(at.x + width + pad.x, at.y + usual.y + pad.y),
                                IM_COL32(0, 0, 0, 120), 5.0f * unit);
        pen.text(height, at, IM_COL32(236, 236, 240, 220), text);
    }
}

namespace
{
    // Has the face every letter of `text`? The system's faces listed above
    // have Latin, Cyrillic and Greek; the library's own, which stands in
    // where none of them is found, has Latin only.
    bool canDraw(ImFont *font, const char *text)
    {
        for (const unsigned char *at = reinterpret_cast<const unsigned char *>(text); *at;)
        {
            unsigned int letter = *at++;
            int more = letter >= 0xF0u ? 3 : letter >= 0xE0u ? 2 : letter >= 0xC0u ? 1 : 0;
            if (more)
                letter &= 0x3Fu >> more;
            for (; more > 0 && (*at & 0xC0u) == 0x80u; --more)
                letter = (letter << 6) | (*at++ & 0x3Fu);
            if (letter >= 0x80u && letter <= 0xFFFFu && !font->IsGlyphInFont(static_cast<ImWchar>(letter)))
                return false;
        }
        return true;
    }

    // The menu's heading in the language in use; in English, and the
    // language put back to English for this run, where the face cannot draw
    // that language. Looked at again only when the language has changed.
    const char *headingFor(ImFont *font)
    {
        static const char *checked = nullptr;
        const char *heading = ps2x::tr("Settings");
        if (heading == checked)
            return heading;
        if (!canDraw(font, heading) || !canDraw(font, ps2x::tr("Restore Defaults")))
        {
            std::fprintf(stderr,
                         "[lang] the settings menu's font has no letters for the language in use (%s): the menu is in "
                         "English. PS2X_UI_FONT names a font file that has them.\n",
                         ps2x::uiLanguage().c_str());
            ps2x::setUiLanguage("en");
            heading = ps2x::tr("Settings");
        }
        checked = heading;
        return heading;
    }
}

void ps2xSetupSettingsMenuUi()
{
    // The face is drawn from as its letters are asked for, at the size they
    // are asked for in: Cyrillic and accented letters need no list here.
    const std::string file = fontFile();
    if (!file.empty())
        g_font = ImGui::GetIO().Fonts->AddFontFromFileTTF(file.c_str(), 20.0f);
}

void ps2xDrawSettingsMenu(const ps2x::SettingsMenuState &menu)
{
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    if (screen.x < 64.0f || screen.y < 64.0f)
        return;
    const float unit = std::clamp(screen.y / 720.0f, 0.6f, 4.0f);
    const Pen pen{ImGui::GetForegroundDrawList(), g_font ? g_font : ImGui::GetFont()};
    // What `menu` says was put into words before the face was looked at: a
    // language it cannot draw shows from the next frame, in English.
    const char *heading = headingFor(pen.font);
    // Under the menu when that is open, and dimmed with the picture.
    if (!menu.overlay.empty())
        drawOverlay(pen, menu.overlay, unit);
    if (!menu.open)
    {
        if (!menu.notice.empty() && menu.noticeStrength > 0.0f)
            drawNotice(pen, menu, screen, unit);
        return;
    }

    const float body = 20.0f * unit, small = 16.0f * unit, title = 27.0f * unit;
    const float pad = 30.0f * unit, rowHeight = 38.0f * unit;
    const float width = std::min(screen.x - 32.0f * unit, 800.0f * unit);
    const float height = std::min(screen.y - 32.0f * unit, 560.0f * unit);
    const ImVec2 corner((screen.x - width) * 0.5f, (screen.y - height) * 0.5f);
    const float left = corner.x + pad, right = corner.x + width - pad, bottom = corner.y + height - pad;

    // The picture dimmed, and the panel.
    pen.list->AddRectFilled(ImVec2(0.0f, 0.0f), screen, IM_COL32(0, 0, 0, 120));
    pen.list->AddRectFilled(corner, ImVec2(corner.x + width, corner.y + height), kPanel, 10.0f * unit);
    pen.list->AddRect(corner, ImVec2(corner.x + width, corner.y + height), kEdge, 10.0f * unit, 0, 1.0f * unit);

    // The heading, and the pages beside it.
    float y = corner.y + pad * 0.85f;
    pen.text(title, ImVec2(left, y), kTitle, heading);
    {
        // The pages' names, drawn smaller and closer where they would run
        // into the heading.
        float across = 0.0f;
        for (const std::string &page : menu.pages)
            across += pen.size(body, page).x + 26.0f * unit;
        const float room = right - left - pen.size(title, heading).x - 4.0f * unit;
        const float scale = across <= room || across <= 0.0f ? 1.0f : std::max(0.72f, room / across);
        const float name = body * scale;
        float x = right;
        for (size_t n = menu.pages.size(); n-- > 0;)
        {
            const ImVec2 size = pen.size(name, menu.pages[n]);
            x -= size.x;
            const float top = y + title - name - 2.0f * unit;
            pen.text(name, ImVec2(x, top), n == menu.page ? kTitle : kDim, menu.pages[n]);
            if (n == menu.page)
                pen.list->AddRectFilled(ImVec2(x, top + size.y + 4.0f * unit), ImVec2(x + size.x, top + size.y + 6.5f * unit),
                                        kAccent, 1.0f * unit);
            x -= 26.0f * unit * scale;
        }
    }
    y += title + 16.0f * unit;
    pen.list->AddLine(ImVec2(left, y), ImVec2(right, y), kRule, 1.0f * unit);
    y += 12.0f * unit;

    // From the bottom: which buttons do what, and the picked line's words.
    const float keysTop = bottom - small;
    const float keysHeight = pen.fitted(small, menu.keys, right - left);
    pen.text(keysHeight, ImVec2(left, keysTop + (small - keysHeight) * 0.5f), kKeys, menu.keys);
    const float wordsHeight = body * 1.3f * 2.0f;
    const float wordsTop = keysTop - 14.0f * unit - wordsHeight;
    // Three lines of the words still clear the line of keys below them.
    pen.text(pen.fittedWrapped(body * 0.92f, menu.description, right - left, body * 0.92f * 3.0f + 1.0f),
             ImVec2(left, wordsTop), kDim, menu.description, right - left);
    const float ruleY = wordsTop - 12.0f * unit;
    pen.list->AddLine(ImVec2(left, ruleY), ImVec2(right, ruleY), kRule, 1.0f * unit);

    // The lines, as many as there is room for, the picked one among them.
    const float room = ruleY - 8.0f * unit - y;
    const size_t fit = std::max<size_t>(1u, static_cast<size_t>(room / rowHeight));
    static size_t first = 0;
    static size_t shownPage = 0;
    if (shownPage != menu.page)
        shownPage = menu.page, first = 0;
    if (menu.line < first)
        first = menu.line;
    if (menu.line >= first + fit)
        first = menu.line + 1u - fit;
    first = std::min(first, menu.lines.size() > fit ? menu.lines.size() - fit : 0u);

    const float valuesLeft = corner.x + width * 0.50f, valuesRight = right - 6.0f * unit;
    for (size_t n = first; n < menu.lines.size() && n < first + fit; ++n)
    {
        const ps2x::SettingsMenuLine &line = menu.lines[n];
        const float top = y + static_cast<float>(n - first) * rowHeight;
        const float middle = top + rowHeight * 0.5f;
        const bool picked = n == menu.line;
        if (picked)
        {
            pen.list->AddRectFilled(ImVec2(left - 12.0f * unit, top + 2.0f * unit),
                                    ImVec2(right + 12.0f * unit, top + rowHeight - 2.0f * unit), kPicked, 6.0f * unit);
            pen.list->AddRectFilled(ImVec2(left - 12.0f * unit, top + 7.0f * unit),
                                    ImVec2(left - 9.0f * unit, top + rowHeight - 7.0f * unit), kAccent, 1.5f * unit);
        }
        const bool does = line.value.empty();
        const float labelHeight =
            pen.fitted(body, line.label, (does ? right : valuesLeft - 8.0f * unit) - (left + 4.0f * unit));
        pen.text(labelHeight, ImVec2(left + 4.0f * unit, middle - labelHeight * 0.5f),
                 does && !picked ? kDim : picked ? kTitle : kText, line.label);
        if (does)
            continue;
        const float reach = 8.0f * unit;
        // TRANSLATORS: After a value of the settings menu in the game that is in force only from the next
        // start: {1} is the value. Keep it short.
        const std::string value = line.waits ? ps2x::trf("{1}  (next start)", line.value) : line.value;
        const float valueHeight = pen.fitted(body, value, valuesRight - valuesLeft - 4.0f * reach);
        const ImVec2 size = pen.size(valueHeight, value);
        pen.text(valueHeight, ImVec2((valuesLeft + valuesRight - size.x) * 0.5f, middle - valueHeight * 0.5f),
                 line.waits ? kWaits : picked ? kTitle : kText, value);
        pen.arrow(ImVec2(valuesLeft + reach, middle), reach, -1, line.before ? (picked ? kAccent : kDim) : kFaint & 0x60FFFFFFu);
        pen.arrow(ImVec2(valuesRight - reach, middle), reach, 1, line.after ? (picked ? kAccent : kDim) : kFaint & 0x60FFFFFFu);
    }
    // More above or below than there is room for.
    if (first > 0u)
        pen.list->AddTriangleFilled(ImVec2(right + 2.0f * unit, y + 2.0f * unit), ImVec2(right + 10.0f * unit, y + 10.0f * unit),
                                    ImVec2(right - 6.0f * unit, y + 10.0f * unit), kDim);
    if (first + fit < menu.lines.size())
        pen.list->AddTriangleFilled(ImVec2(right + 2.0f * unit, ruleY - 4.0f * unit),
                                    ImVec2(right - 6.0f * unit, ruleY - 12.0f * unit),
                                    ImVec2(right + 10.0f * unit, ruleY - 12.0f * unit), kDim);
}

// An unlocked achievement's pop-up (runtime/ps2_achievements.h), in the
// menu's typeface and on the same list, over everything else.
void ps2xDrawAchievementPopup()
{
    ps2x::achievements::Popup popup;
    if (!ps2x::achievements::popupFrame(popup))
        return;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    if (screen.x < 64.0f || screen.y < 64.0f)
        return;
    // Its own words are in the player's language, and it may be the first
    // thing drawn in it: the face is looked at here as it is for the menu.
    ImFont *font = g_font ? g_font : ImGui::GetFont();
    headingFor(font);
    ps2x::achievements::ui::drawPopup(ImGui::GetForegroundDrawList(), font, screen,
                                      std::clamp(screen.y / 720.0f, 0.6f, 4.0f), popup);
}

void ps2xGrabSettingsMenu(const ps2x::SettingsMenuState &menu)
{
    static const std::string prefix = []
    {
        const char *named = std::getenv("PS2X_SETTINGS_MENU_GRAB");
        return std::string(named ? named : "");
    }();
    if (prefix.empty())
        return;
    std::string shows = menu.open ? "open" : menu.notice.empty() ? "shut" : "notice";
    if (menu.open)
    {
        shows += " " + std::to_string(menu.page) + " " + std::to_string(menu.line);
        for (const ps2x::SettingsMenuLine &line : menu.lines)
            shows += "|" + line.value + (line.waits ? "*" : "");
    }
    static std::string last;
    static int count = 0;
    static int wait = -1;
    if (shows != last)
    {
        last = shows;
        wait = 3; // a few frames on, when the picture behind has caught up
    }
    if (wait < 0 || wait-- > 0)
        return;
    char name[32];
    std::snprintf(name, sizeof(name), "_%03d.png", count++);
    Image shot{};
    shot.mipmaps = 1;
    shot.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
    if (ps2x::video::api() != ps2x::video::Api::OpenGL)
    {
        // The window is another API's: its picture of this frame so far.
        std::vector<uint8_t> pixels;
        if (ps2x::video::grabWindow(pixels, shot.width, shot.height))
        {
            shot.data = pixels.data();
            ExportImage(shot, (prefix + name).c_str());
        }
        return;
    }
    rlDrawRenderBatchActive(); // what was drawn is still queued
    shot.width = GetRenderWidth();
    shot.height = GetRenderHeight();
    shot.data = rlReadScreenPixels(shot.width, shot.height);
    ExportImage(shot, (prefix + name).c_str());
    UnloadImage(shot);
}

#else

void ps2xSetupSettingsMenuUi() {}
void ps2xDrawSettingsMenu(const ps2x::SettingsMenuState &) {}
void ps2xDrawAchievementPopup() {}
void ps2xGrabSettingsMenu(const ps2x::SettingsMenuState &) {}

#endif
