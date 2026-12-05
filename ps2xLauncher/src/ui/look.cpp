// The look the launcher and the setup share: see ui/look.h.
#include "ui/look.h"
#include "game.h"
#include "launcher_fonts.h" // generated: kFont_*
#include "runtime/ps2_lang.h"

#include "imgui_internal.h" // ImLerp

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace ps2x::launcher::look
{
    namespace
    {
        ImU32 packed(const Colour &colour, int a = 255)
        {
            return IM_COL32(colour.red, colour.green, colour.blue, a);
        }

        // The accent darkened to `part` of itself, for the plain background.
        ImU32 shadeOf(const Colour &colour, float part, int floor)
        {
            const auto channel = [&](uint8_t value)
            { return std::clamp(static_cast<int>(static_cast<float>(value) * part) + floor, 0, 255); };
            return IM_COL32(channel(colour.red), channel(colour.green), channel(colour.blue), 255);
        }

        std::string utf8(const std::filesystem::path &path)
        {
            const auto text = path.u8string();
            return std::string(text.begin(), text.end());
        }
    }

    ImU32 alpha(ImU32 colour, float a)
    {
        const int scaled = static_cast<int>(static_cast<float>((colour >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f));
        return (colour & ~IM_COL32_A_MASK) | (static_cast<ImU32>(scaled) << IM_COL32_A_SHIFT);
    }

    ImU32 mix(ImU32 a, ImU32 b, float t)
    {
        const ImVec4 from = ImGui::ColorConvertU32ToFloat4(a), to = ImGui::ColorConvertU32ToFloat4(b);
        return ImGui::ColorConvertFloat4ToU32(ImLerp(from, to, std::clamp(t, 0.0f, 1.0f)));
    }

    float easeOut(float t)
    {
        t = std::clamp(t, 0.0f, 1.0f);
        return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
    }

    std::string sizeText(uint64_t bytes)
    {
        char number[32];
        if (bytes >= (1ull << 30))
        {
            std::snprintf(number, sizeof(number), "%.1f", static_cast<double>(bytes) / 1073741824.0);
            return ps2x::trf("{1} GB", number);
        }
        std::snprintf(number, sizeof(number), "%.0f", static_cast<double>(bytes) / 1048576.0);
        return ps2x::trf("{1} MB", number);
    }

    Picture outlinePicture(const float *xy, const int *counts, int contours, int size)
    {
        // Each row of samples (4 by 4 a pixel): where the outline crosses it
        // and which way, then the spans the winding number is not zero in.
        const int samples = 4, rows = size * samples;
        std::vector<uint8_t> covered(static_cast<size_t>(size) * static_cast<size_t>(size));
        std::vector<std::pair<float, int>> crossings;
        for (int row = 0; row < rows; ++row)
        {
            const float y = (static_cast<float>(row) + 0.5f) / static_cast<float>(rows);
            crossings.clear();
            const float *points = xy;
            for (int contour = 0; contour < contours; points += 2 * counts[contour], ++contour)
                for (int i = 0; i < counts[contour]; ++i)
                {
                    const int next = (i + 1) % counts[contour];
                    const float x0 = points[2 * i], y0 = points[2 * i + 1];
                    const float x1 = points[2 * next], y1 = points[2 * next + 1];
                    if ((y0 <= y) != (y1 <= y))
                        crossings.push_back({x0 + (y - y0) / (y1 - y0) * (x1 - x0), y1 > y0 ? 1 : -1});
                }
            std::sort(crossings.begin(), crossings.end());
            int winding = 0;
            for (size_t k = 0; k + 1 < crossings.size(); ++k)
            {
                winding += crossings[k].second;
                if (winding == 0)
                    continue;
                const float scale = static_cast<float>(rows);
                const int from = std::max(0, static_cast<int>(std::ceil(crossings[k].first * scale - 0.5f)));
                const int to = std::min(rows - 1, static_cast<int>(std::ceil(crossings[k + 1].first * scale - 0.5f)) - 1);
                for (int column = from; column <= to; ++column)
                    ++covered[static_cast<size_t>(row / samples) * static_cast<size_t>(size) +
                              static_cast<size_t>(column / samples)];
            }
        }
        Picture picture;
        picture.width = picture.height = size;
        picture.rgba.assign(covered.size() * 4u, 255);
        for (size_t i = 0; i < covered.size(); ++i)
            picture.rgba[i * 4u + 3u] = static_cast<uint8_t>(covered[i] * 255 / (samples * samples));
        return picture;
    }

    // Inter has Latin, Cyrillic and Greek, and the faces are drawn from as
    // their letters are asked for, at the size they are asked for in (the
    // window's renderer takes the atlas as it grows): a language in one of
    // those scripts needs no list of letters here. One in another script
    // needs a face added for it.
    void loadFonts(Fonts &fonts)
    {
        ImGuiIO &io = ImGui::GetIO();
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false; // the arrays are the program's own
        const auto face = [&](const unsigned char *data, size_t size)
        { return io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(data), static_cast<int>(size), 17, &config); };
        fonts.regular = face(kFont_Inter_Regular, sizeof(kFont_Inter_Regular));
        fonts.medium = face(kFont_Inter_Medium, sizeof(kFont_Inter_Medium));
        fonts.semibold = face(kFont_Inter_SemiBold, sizeof(kFont_Inter_SemiBold));
        fonts.display = face(kFont_InterDisplay_Bold, sizeof(kFont_InterDisplay_Bold));
        io.FontDefault = fonts.regular;
        ImGui::GetStyle().FontSizeBase = 17;
    }

    void style()
    {
        ImGuiStyle &s = ImGui::GetStyle();
        ImGui::StyleColorsDark(&s);
        s.WindowPadding = ImVec2(0, 0);
        s.WindowBorderSize = 0;
        s.ChildBorderSize = 0;
        s.FrameBorderSize = 1;
        s.ScrollbarSize = 8;
        s.ScrollbarRounding = 8;
        ImVec4 *c = s.Colors;
        c[ImGuiCol_WindowBg] = ImVec4(0.035f, 0.035f, 0.043f, 1);
        c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(kText);
        c[ImGuiCol_FrameBg] = ImVec4(1, 1, 1, 0.05f);
        c[ImGuiCol_FrameBgHovered] = ImVec4(1, 1, 1, 0.08f);
        c[ImGuiCol_FrameBgActive] = ImVec4(1, 1, 1, 0.10f);
        c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.10f);
        c[ImGuiCol_TextSelectedBg] = ImGui::ColorConvertU32ToFloat4(alpha(packed(game().accent), 0.45f));
        c[ImGuiCol_InputTextCursor] = ImGui::ColorConvertU32ToFloat4(kText);
        c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
        c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.22f);
        c[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.30f);
        c[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0); // the items show their own focus
    }

    // ---- the kit ----------------------------------------------------------

    Kit::Kit() : accent(packed(game().accent)), accentBright(packed(game().accentBright)) {}

    void Kit::beginFrame()
    {
        ++frames;
        const ImGuiIO &io = ImGui::GetIO();
        W = io.DisplaySize.x;
        H = io.DisplaySize.y;
        s = H / 720.0f;
        dt = io.DeltaTime > 0 ? io.DeltaTime : 1.0f / 60;
        now = ImGui::GetTime();
        ImGuiStyle &st = ImGui::GetStyle();
        // ImGui's own text (PushFont sizes, as in para) is scaled here, so
        // its sizes are design units too; draw-list text takes px(). The
        // display's scale is divided out: the window's height in pixels has
        // it already.
        st.FontScaleMain = s / (st.FontScaleDpi > 0 ? st.FontScaleDpi : 1.0f);
        st.FrameRounding = px(10);
        st.FramePadding = ImVec2(px(14), px(10));
        st.ItemSpacing = ImVec2(px(8), px(6));
        if (cooldown > 0)
            --cooldown;
    }

    bool Kit::hit(const char *id, const ImVec2 &size)
    {
        return ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
    }

    bool Kit::hotItem()
    {
        return ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
    }

    void Kit::approach(float &value, float target, float speed) const
    {
        value += (target - value) * (1.0f - std::exp(-speed * dt));
    }

    ImVec2 Kit::textSize(ImFont *font, float size, const char *text, float wrap) const
    {
        return font->CalcTextSizeA(px(size), FLT_MAX, wrap, text);
    }

    float Kit::trackedWidth(ImFont *font, float size, const char *text, float track) const
    {
        float width = 0;
        for (const char *c = text; *c; ++c)
            width += font->CalcTextSizeA(px(size), FLT_MAX, 0, c, c + 1).x + (c[1] ? px(track) : 0);
        return width;
    }

    void Kit::tracked(ImDrawList *draw, ImFont *font, float size, ImVec2 at, ImU32 colour, const char *text,
                      float track) const
    {
        for (const char *c = text; *c; ++c)
        {
            draw->AddText(font, px(size), at, colour, c, c + 1);
            at.x += font->CalcTextSizeA(px(size), FLT_MAX, 0, c, c + 1).x + px(track);
        }
    }

    void Kit::para(ImFont *font, float size, ImU32 colour, const char *text)
    {
        ImGui::PushFont(font, size);
        ImGui::PushStyleColor(ImGuiCol_Text, colour);
        ImGui::PushTextWrapPos(wrapRight > 0 ? wrapRight - ImGui::GetWindowPos().x : 0.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }

    void Kit::pathLine(ImFont *font, float size, ImU32 colour, const char *prefix, const std::filesystem::path &path)
    {
        const std::string whole = utf8(path), before = prefix;
        const float available =
            wrapRight > 0 ? wrapRight - ImGui::GetCursorScreenPos().x : ImGui::GetContentRegionAvail().x;
        const auto width = [&](const std::string &text) { return textSize(font, size, text.c_str()).x; };
        std::string out = before + whole;
        if (width(out) > available)
        {
            // not inside a character of several bytes
            const auto lead = [&](size_t i)
            {
                while (i > 0 && i < whole.size() && (static_cast<unsigned char>(whole[i]) & 0xC0) == 0x80)
                    --i;
                return i;
            };
            // keep [0, head) and [tail, end), taking from the longer side
            size_t head = whole.size() / 2, tail = whole.size() / 2;
            for (;;)
            {
                out = before + whole.substr(0, lead(head)) + "..." + whole.substr(lead(tail));
                if (width(out) <= available || (head == 0 && tail == whole.size()))
                    break;
                if (head > 0 && head >= whole.size() - tail)
                    --head;
                else
                    ++tail;
            }
        }
        label(font, size, colour, out.c_str());
    }

    std::string Kit::fitLine(ImFont *font, float size, const std::string &text, float width) const
    {
        if (textSize(font, size, text.c_str()).x <= width)
            return text;
        std::string cut = text;
        while (!cut.empty())
        {
            // a whole character off the end, however many bytes it has
            while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80)
                cut.pop_back();
            if (!cut.empty())
                cut.pop_back();
            while (!cut.empty() && cut.back() == ' ')
                cut.pop_back();
            if (textSize(font, size, (cut + "...").c_str()).x <= width)
                break;
        }
        return cut + "...";
    }

    void Kit::say(const std::string &text)
    {
        toast = text;
        toastAt = now;
    }

    float Kit::buttonWidth(const char *label, float width) const
    {
        return width > 0 ? px(width) : textSize(F.semibold, 15, label).x + px(36);
    }

    bool Kit::button(const char *label, float width, ButtonKind kind, bool enabled)
    {
        ImGui::PushID(label);
        const ImVec2 text = textSize(F.semibold, 15, label);
        const ImVec2 size(buttonWidth(label, width), px(40));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::BeginDisabled(!enabled);
        const bool pressed = hit("##b", size) && cooldown == 0;
        const bool hot = hotItem();
        const bool held = ImGui::IsItemActive();
        ImGui::EndDisabled();
        float &a = animOf(ImGui::GetItemID());
        approach(a, hot && enabled ? 1.0f : 0.0f);
        ImDrawList *draw = ImGui::GetWindowDrawList();
        const float strength = enabled ? 1.0f : 0.4f;
        ImU32 back, front = alpha(kText, strength);
        if (kind == ButtonKind::Main)
            back = alpha(mix(accent, accentBright, a + (held ? 0.4f : 0.0f)), strength);
        else if (kind == ButtonKind::Danger)
            back = alpha(kErr, 0.10f + 0.18f * a);
        else
            back = IM_COL32(255, 255, 255, static_cast<int>((14 + 18 * a + (held ? 10 : 0)) * strength));
        draw->AddRectFilled(at, at + size, back, px(10));
        if (kind == ButtonKind::Danger)
        {
            draw->AddRect(at, at + size, alpha(kErr, 0.55f + 0.45f * a), px(10), 0, px(1.2f));
            front = alpha(mix(kErr, kText, a), strength);
        }
        draw->AddText(F.semibold, px(15), ImVec2(at.x + (size.x - text.x) / 2, at.y + (size.y - text.y) / 2), front,
                      label);
        ImGui::PopID();
        return pressed && enabled;
    }

    void Kit::dot(ImDrawList *draw, ImVec2 centre, ImU32 colour) const
    {
        draw->AddCircleFilled(centre, px(4.5f), colour);
    }

    void Kit::ring(ImDrawList *draw, ImVec2 centre, ImU32 colour) const
    {
        draw->AddCircle(centre, px(4.5f), colour, 0, px(1.4f));
    }

    void Kit::tick(ImDrawList *draw, ImVec2 centre, ImU32 colour) const
    {
        const float r = px(5.5f);
        const ImVec2 points[3] = {ImVec2(centre.x - r, centre.y), ImVec2(centre.x - r * 0.3f, centre.y + r * 0.7f),
                                  ImVec2(centre.x + r, centre.y - r * 0.8f)};
        draw->AddPolyline(points, 3, colour, 0, px(2.0f));
    }

    void Kit::listRow(Mark mark, ImU32 markColour, const char *name, ImU32 nameColour, const char *after,
                      ImU32 afterColour, ImFont *font, float size)
    {
        ImDrawList *draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::PushFont(font ? font : F.regular, size);
        const ImVec2 centre(at.x + px(6), at.y + ImGui::GetTextLineHeight() / 2);
        if (mark == kTickMark)
            tick(draw, centre, markColour);
        else if (mark == kDotMark)
            dot(draw, centre, markColour);
        else if (mark == kRingMark)
            ring(draw, centre, markColour);
        ImGui::SetCursorScreenPos(ImVec2(at.x + px(22), at.y));
        ImGui::PushStyleColor(ImGuiCol_Text, nameColour);
        ImGui::TextUnformatted(name);
        ImGui::PopStyleColor();
        if (after && *after)
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, afterColour);
            ImGui::TextUnformatted(after);
            ImGui::PopStyleColor();
        }
        ImGui::PopFont();
    }

    void Kit::label(ImFont *font, float size, ImU32 colour, const char *text)
    {
        ImGui::PushFont(font, size);
        ImGui::PushStyleColor(ImGuiCol_Text, colour);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }

    void Kit::pill(ImDrawList *draw, ImVec2 rightTop, const char *text, ImU32 colour) const
    {
        const ImVec2 size = textSize(F.semibold, 12, text);
        const ImVec2 from(rightTop.x - size.x - px(22), rightTop.y), to(rightTop.x, rightTop.y + size.y + px(8));
        draw->AddRectFilled(from, to, alpha(colour, 0.16f), px(20));
        draw->AddText(F.semibold, px(12), ImVec2(from.x + px(11), from.y + px(4)), colour, text);
    }

    void Kit::cardBegin()
    {
        cardX0 = ImGui::GetCursorScreenPos().x;
        cardX1 = cardX0 + ImGui::GetContentRegionAvail().x - px(4);
        wrapRight = cardX1 - px(18);
        // The card's back is drawn once its height is known, under its content.
        ImGui::GetWindowDrawList()->ChannelsSplit(2);
        ImGui::GetWindowDrawList()->ChannelsSetCurrent(1);
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0, px(14)));
        ImGui::Indent(px(18));
    }

    void Kit::cardEnd()
    {
        ImGui::Unindent(px(18));
        ImGui::Dummy(ImVec2(0, px(10)));
        ImGui::EndGroup();
        wrapRight = 0;
        ImDrawList *draw = ImGui::GetWindowDrawList();
        const ImVec2 from(cardX0, ImGui::GetItemRectMin().y), to(cardX1, ImGui::GetItemRectMax().y);
        draw->ChannelsSetCurrent(0);
        draw->AddRectFilled(from, to, kCard, px(14));
        draw->AddRect(from, to, IM_COL32(255, 255, 255, 14), px(14));
        draw->ChannelsMerge();
        ImGui::Dummy(ImVec2(0, px(12)));
    }

    void Kit::progress(float filled)
    {
        ImDrawList *draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, px(8));
        ImGui::Dummy(size);
        draw->AddRectFilled(at, at + size, IM_COL32(255, 255, 255, 18), px(4));
        draw->AddRectFilled(at, ImVec2(at.x + size.x * std::clamp(filled, 0.0f, 1.0f), at.y + size.y), accentBright,
                            px(4));
    }

    void Kit::installProgress(const std::string &what, uint64_t done, uint64_t total, const std::string &more)
    {
        label(F.semibold, 19, kText, what.empty() ? ps2x::tr("Starting...") : what.c_str());
        ImGui::Dummy(ImVec2(0, px(14)));
        progress(total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.0f);
        ImGui::Dummy(ImVec2(0, px(8)));
        if (!what.empty())
            para(F.regular, 13, kDim, (ps2x::trf("{1} of {2}", sizeText(done), sizeText(total)) + more).c_str());
    }

    bool Kit::confirmPressed()
    {
        return ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
               ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
    }

    bool Kit::backPressed()
    {
        return ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    }

    void Kit::beginWindow(const char *id)
    {
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin(id, nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoScrollWithMouse);
    }

    void Kit::toastDraw()
    {
        const float age = static_cast<float>(now - toastAt);
        if (toast.empty() || age > 2.2f)
            return;
        const float a = std::min(1.0f, age / 0.15f) * std::min(1.0f, (2.2f - age) / 0.4f);
        ImDrawList *draw = ImGui::GetForegroundDrawList();
        const ImVec2 size = textSize(F.semibold, 14, toast.c_str());
        const ImVec2 centre(W / 2, H - px(40) - px(6) * (1 - a));
        const ImVec2 from(centre.x - size.x / 2 - px(18), centre.y - size.y / 2 - px(9));
        const ImVec2 to(centre.x + size.x / 2 + px(18), centre.y + size.y / 2 + px(9));
        draw->AddRectFilled(from, to, IM_COL32(24, 24, 30, static_cast<int>(240 * a)), px(30));
        draw->AddRect(from, to, IM_COL32(255, 255, 255, static_cast<int>(26 * a)), px(30));
        draw->AddText(F.semibold, px(14), ImVec2(from.x + px(18), from.y + px(9)), alpha(kText, a), toast.c_str());
    }

    void Kit::backdrop(const Art &art, float artAlpha, float shade)
    {
        ImDrawList *draw = ImGui::GetBackgroundDrawList();
        draw->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(9, 9, 11, 255));
        if (!art.set() || artAlpha < 1)
        {
            const Colour &tone = game().accent;
            draw->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W, H), shadeOf(tone, 0.10f, 8), shadeOf(tone, 0.02f, 10),
                                          IM_COL32(9, 9, 11, 255), shadeOf(tone, 0.04f, 9));
            // a glow in the accent, drifting
            const ImVec2 centre(W * (0.74f + 0.02f * static_cast<float>(std::sin(now * 0.07))),
                                H * (0.32f + 0.02f * static_cast<float>(std::cos(now * 0.05))));
            for (int i = 0; i < 18; ++i)
                draw->AddCircleFilled(centre, H * (0.95f - 0.045f * static_cast<float>(i)), packed(tone, 4), 96);
        }
        if (art.set() && artAlpha > 0)
        {
            // cover the window, drifting slowly
            const float scale =
                std::max(W / art.width, H / art.height) * (1.05f + 0.02f * static_cast<float>(std::sin(now * 0.05)));
            const float width = art.width * scale, height = art.height * scale;
            const float x = (W - width) / 2 + static_cast<float>(std::sin(now * 0.031)) * px(10), y = (H - height) / 2;
            // a little under its own brightness: it is a background
            draw->AddImage(art.texture, ImVec2(x, y), ImVec2(x + width, y + height), ImVec2(0, 0), ImVec2(1, 1),
                           IM_COL32(208, 208, 208, static_cast<int>(255 * std::clamp(artAlpha, 0.0f, 1.0f))));
        }
        // the left darkened for the menu, the bottom for the footer
        const ImU32 dark = IM_COL32(8, 8, 10, 236), clear = IM_COL32(8, 8, 10, 0);
        draw->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W * 0.62f, H), dark, clear, clear, dark);
        draw->AddRectFilledMultiColor(ImVec2(0, H * 0.62f), ImVec2(W, H), clear, clear, IM_COL32(8, 8, 10, 210),
                                      IM_COL32(8, 8, 10, 210));
        draw->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W, H * 0.18f), IM_COL32(8, 8, 10, 120),
                                      IM_COL32(8, 8, 10, 120), clear, clear);
        if (shade > 0)
            draw->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(6, 6, 8, static_cast<int>(110 * shade)));
    }

    void Kit::title()
    {
        ImDrawList *draw = ImGui::GetWindowDrawList();
        const ImVec2 at(px(72), px(70));
        const char *word = game().titleWord, *mark = game().titleMark;
        tracked(draw, F.display, 50, at, kText, word, 2.5f);
        if (*mark)
            tracked(draw, F.display, 50, ImVec2(at.x + trackedWidth(F.display, 50, word, 2.5f) + px(16), at.y),
                    accentBright, mark, 0);
        const float y = at.y + px(66);
        draw->AddRectFilled(ImVec2(at.x, y + px(7)), ImVec2(at.x + px(34), y + px(9)), accent);
        tracked(draw, F.semibold, 13, ImVec2(at.x + px(48), y), kDim, "RECOMPILED", 4.0f);
    }

    bool Kit::panelFrame(const char *heading, const char *sub, float shown, bool closable, ImVec2 *body,
                         ImVec2 *bodySize)
    {
        const float x0 = W * 0.385f + px(36) * (1 - shown), x1 = W - px(56) + px(36) * (1 - shown);
        const float y0 = px(56), y1 = H - px(56);
        ImDrawList *draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(ImVec2(x0 + px(2), y0 + px(10)), ImVec2(x1 + px(2), y1 + px(14)),
                            IM_COL32(0, 0, 0, static_cast<int>(90 * shown)), px(20));
        draw->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), alpha(kPanel, shown), px(18));
        draw->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), alpha(kLine, shown), px(18));
        draw->AddText(F.display, px(30), ImVec2(x0 + px(36), y0 + px(28)), alpha(kText, shown), heading);
        if (sub)
            draw->AddText(F.regular, px(14), ImVec2(x0 + px(36), y0 + px(68)), alpha(kDim, shown), sub);
        bool close = false;
        if (closable)
        {
            const float size = px(34);
            const ImVec2 at(x1 - px(24) - size, y0 + px(26));
            ImGui::SetCursorScreenPos(at);
            close = hit("##close", ImVec2(size, size)) && cooldown == 0;
            float &a = animOf(ImGui::GetItemID());
            approach(a, hotItem() ? 1.0f : 0.0f);
            const ImVec2 centre = at + ImVec2(size / 2, size / 2);
            draw->AddCircleFilled(centre, size / 2, IM_COL32(255, 255, 255, static_cast<int>(10 + 22 * a)));
            const float r = px(6);
            draw->AddLine(centre - ImVec2(r, r), centre + ImVec2(r, r), alpha(kText, 0.6f + 0.4f * a), px(1.6f));
            draw->AddLine(centre + ImVec2(-r, r), centre + ImVec2(r, -r), alpha(kText, 0.6f + 0.4f * a), px(1.6f));
        }
        *body = ImVec2(x0 + px(36), y0 + (sub ? px(104) : px(84)));
        *bodySize = ImVec2(x1 - x0 - px(72), y1 - body->y - px(28));
        return close;
    }
}
