#ifndef PS2_ACHIEVEMENTS_POPUP_UI_H
#define PS2_ACHIEVEMENTS_POPUP_UI_H

// The pop-up of an unlocked achievement, drawn (runtime/ps2_achievements.h):
// a plate that slides in at the window's top right corner, with a cup, the
// entry's title, what it was for and its points. For the source that draws
// the settings menu, which has the library, a list to draw on and a typeface:
// it is laid out in the same units, 1/720 of the window's height, and takes
// no input.
//
// Its own words (the line at its top, the points) are in the player's
// language (runtime/ps2_lang.h), so the text here is taken a character of
// UTF-8 at a time, not a byte. The entry's title and what it was for are the
// list's, as the game wrote them.

#include "runtime/ps2_achievements.h"
#include "runtime/ps2_lang.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <string>

namespace ps2x::achievements::ui
{
    inline ImU32 faded(ImU32 colour, float alpha)
    {
        const ImU32 a = static_cast<ImU32>(static_cast<float>((colour >> IM_COL32_A_SHIFT) & 0xFFu) * std::clamp(alpha, 0.0f, 1.0f));
        return (colour & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
    }

    // A cup `size` high, its middle at `centre`: a bowl, two handles, a stem
    // and a foot.
    inline void cup(ImDrawList *list, ImVec2 centre, float size, ImU32 colour)
    {
        const float pi = 3.14159265f;
        const float bowl = size * 0.30f, top = centre.y - size * 0.45f;
        list->PathArcTo(ImVec2(centre.x, top), bowl, 0.0f, pi, 16);
        list->PathFillConvex(colour);
        const float handle = size * 0.12f, stroke = size * 0.07f;
        list->PathArcTo(ImVec2(centre.x - bowl, top + size * 0.11f), handle, pi * 0.5f, pi * 1.5f, 8);
        list->PathStroke(colour, 0, stroke);
        list->PathArcTo(ImVec2(centre.x + bowl, top + size * 0.11f), handle, -pi * 0.5f, pi * 0.5f, 8);
        list->PathStroke(colour, 0, stroke);
        list->AddRectFilled(ImVec2(centre.x - size * 0.05f, top + bowl - 1.0f), ImVec2(centre.x + size * 0.05f, centre.y + size * 0.27f),
                            colour);
        list->AddRectFilled(ImVec2(centre.x - size * 0.24f, centre.y + size * 0.27f),
                            ImVec2(centre.x + size * 0.24f, centre.y + size * 0.45f), colour, size * 0.05f);
    }

    // Where the character of UTF-8 that begins at `at` ends.
    inline const char *characterEnd(const char *at)
    {
        if (*at == '\0')
            return at;
        ++at;
        while ((static_cast<unsigned char>(*at) & 0xC0u) == 0x80u)
            ++at;
        return at;
    }

    // `text` cut to at most `lines` lines of `wrap` pixels, with an ellipsis
    // where it was cut.
    inline std::string fitted(ImFont *font, float size, const std::string &text, float wrap, int lines)
    {
        const char *begin = text.c_str(), *end = begin + text.size(), *at = begin;
        for (int line = 0; line < lines && at < end; ++line)
        {
            const char *stop = font->CalcWordWrapPosition(size, at, end, wrap);
            if (stop == at)
                stop = at + 1;
            if (line == lines - 1 && stop < end)
            {
                std::string last(at, stop);
                while (!last.empty() && font->CalcTextSizeA(size, FLT_MAX, 0.0f, (last + "\xE2\x80\xA6").c_str()).x > wrap)
                {
                    // A whole character at a time.
                    while (!last.empty() && (static_cast<unsigned char>(last.back()) & 0xC0u) == 0x80u)
                        last.pop_back();
                    if (!last.empty())
                        last.pop_back();
                }
                while (!last.empty() && last.back() == ' ')
                    last.pop_back();
                return std::string(begin, at) + last + "\xE2\x80\xA6";
            }
            at = stop;
            while (at < end && (*at == ' ' || *at == '\n'))
                ++at;
        }
        return text;
    }

    // Letter-spaced capitals from `at`; the x after them comes back.
    inline float spaced(ImDrawList *list, ImFont *font, float size, ImVec2 at, ImU32 colour, const char *text, float gap)
    {
        for (const char *c = text; *c;)
        {
            const char *end = characterEnd(c);
            list->AddText(font, size, at, colour, c, end);
            at.x += font->CalcTextSizeA(size, FLT_MAX, 0.0f, c, end).x + gap;
            c = end;
        }
        return at.x;
    }

    inline float spacedWidth(ImFont *font, float size, const char *text, float gap)
    {
        float width = 0.0f;
        for (const char *c = text; *c;)
        {
            const char *end = characterEnd(c);
            width += font->CalcTextSizeA(size, FLT_MAX, 0.0f, c, end).x + gap;
            c = end;
        }
        return width;
    }

    inline void drawPopup(ImDrawList *list, ImFont *font, ImVec2 screen, float unit, const Popup &popup)
    {
        const auto px = [unit](float design) { return design * unit; };
        // Gold for an unlock, grey for a casual one.
        const ImU32 mark = popup.casual ? IM_COL32(168, 168, 180, 255) : IM_COL32(222, 176, 92, 255);
        const ImU32 text = IM_COL32(244, 244, 248, 255), dim = IM_COL32(172, 172, 184, 255);
        const float width = px(392.0f), pad = px(14.0f), icon = px(64.0f);
        const float wrap = width - pad * 3.0f - icon;
        const float headSize = px(11.5f), titleSize = px(18.0f), wordsSize = px(14.0f);
        // TRANSLATORS: The line at the top of the note that slides in when an achievement is unlocked, in
        // capitals. It shares its line with the points: keep it short.
        const char *head = popup.casual ? tr("ACHIEVEMENT UNLOCKED, CASUAL") : tr("ACHIEVEMENT UNLOCKED");
        const std::string title = fitted(font, titleSize, popup.title, wrap, 2);
        const std::string words = fitted(font, wordsSize, popup.description, wrap, 2);
        const ImVec2 titleBox = font->CalcTextSizeA(titleSize, FLT_MAX, wrap, title.c_str());
        const ImVec2 wordsBox = words.empty() ? ImVec2(0.0f, 0.0f) : font->CalcTextSizeA(wordsSize, FLT_MAX, wrap, words.c_str());
        const float textHeight = px(15.0f) + px(4.0f) + titleBox.y + (words.empty() ? 0.0f : px(3.0f) + wordsBox.y);
        const float height = std::max(icon, textHeight) + pad * 2.0f;

        // Slid in from past the right edge.
        const float in = std::clamp(popup.in, 0.0f, 1.0f);
        const float margin = px(26.0f);
        const float x0 = screen.x - margin - width + (1.0f - in) * (width + margin + px(10.0f));
        const float y0 = margin + px(8.0f);
        const float a = std::clamp(in * 1.4f, 0.0f, 1.0f);
        const ImVec2 from(x0, y0), to(x0 + width, y0 + height);
        // A soft shadow, the plate, its edge, the bar at its left.
        for (int n = 3; n >= 1; --n)
        {
            const float grow = px(2.0f) * static_cast<float>(n);
            list->AddRectFilled(ImVec2(from.x - grow, from.y + px(3.0f) - grow), ImVec2(to.x + grow, to.y + px(3.0f) + grow),
                                IM_COL32(0, 0, 0, static_cast<int>(22.0f * a)), px(14.0f) + grow);
        }
        list->AddRectFilled(from, to, faded(IM_COL32(16, 16, 21, 255), 0.94f * a), px(14.0f));
        list->AddRect(from, to, faded(IM_COL32(255, 255, 255, 30), a), px(14.0f), 0, std::max(1.0f, px(1.0f)));
        list->AddRectFilled(ImVec2(x0, y0 + px(14.0f)), ImVec2(x0 + px(3.0f), y0 + height - px(14.0f)), faded(mark, a), px(2.0f));

        // The cup, on a square of its own.
        const ImVec2 icon0(x0 + pad + px(2.0f), y0 + (height - icon) * 0.5f), icon1(icon0.x + icon, icon0.y + icon);
        list->AddRectFilled(icon0, icon1, faded(IM_COL32(255, 255, 255, 14), a), px(9.0f));
        list->AddRect(icon0, icon1, faded(IM_COL32(255, 255, 255, 24), a), px(9.0f));
        cup(list, ImVec2((icon0.x + icon1.x) * 0.5f, (icon0.y + icon1.y) * 0.5f), icon * 0.55f, faded(mark, a));

        // What it is with the points at the line's end, the title, what it was for.
        const float left = icon1.x + pad, right = x0 + width - pad;
        float y = y0 + (height - textHeight) * 0.5f;
        float pointsWidth = 0.0f;
        if (popup.points > 0)
        {
            // TRANSLATORS: An achievement's points, in capitals, at the end of that line.
            const std::string points = trnf(static_cast<uint64_t>(popup.points), "{1} POINT", "{1} POINTS", popup.points);
            pointsWidth = spacedWidth(font, headSize, points.c_str(), px(1.1f));
            spaced(list, font, headSize, ImVec2(right - pointsWidth, y + px(1.5f)), faded(dim, a), points.c_str(), px(1.1f));
        }
        // The line keeps clear of the points: drawn smaller, down to 0.72,
        // where it would run into them, as another language's may.
        const float headRoom = right - left - (pointsWidth > 0.0f ? pointsWidth + px(10.0f) : 0.0f);
        const float headWidth = spacedWidth(font, headSize, head, px(1.1f));
        const float headFit = headWidth > headRoom && headWidth > 0.0f ? std::max(0.72f, headRoom / headWidth) : 1.0f;
        spaced(list, font, headSize * headFit, ImVec2(left, y + px(1.5f) + headSize * (1.0f - headFit) * 0.5f), faded(mark, a),
               head, px(1.1f) * headFit);
        y += px(15.0f) + px(4.0f);
        list->AddText(font, titleSize, ImVec2(left, y), faded(text, a), title.c_str(), nullptr, wrap);
        y += titleBox.y + px(3.0f);
        if (!words.empty())
            list->AddText(font, wordsSize, ImVec2(left, y), faded(dim, a), words.c_str(), nullptr, wrap);
    }
}

#endif // PS2_ACHIEVEMENTS_POPUP_UI_H
