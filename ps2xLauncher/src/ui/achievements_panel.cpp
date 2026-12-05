// The launcher's Achievements panel: see ui/achievements_panel.h. What the
// panel says itself is in the player's language (runtime/ps2_lang.h); an
// entry's title and description, and the headings of the list, are the
// list's own, as the game wrote them.
#include "ui/achievements_panel.h"
#include "game.h"
#include "runtime/ps2_lang.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace ps2x::launcher
{
    namespace
    {
        using namespace look;
        using ps2x::achievements::Entry;

        const char kSeparator[] = " \xC2\xB7 "; // " · "
        const ImU32 kGold = IM_COL32(222, 176, 92, 255);

        // "5 Dec 2026"; "" where the file does not say when.
        std::string dateText(int64_t when)
        {
            if (when <= 0)
                return {};
            const std::time_t time = static_cast<std::time_t>(when);
            std::tm parts{};
#if defined(_WIN32)
            localtime_s(&parts, &time);
#else
            localtime_r(&time, &parts);
#endif
            static const char *const months[12] = {TR_NOOP("Jan"), TR_NOOP("Feb"), TR_NOOP("Mar"), TR_NOOP("Apr"),
                                                   TR_NOOP("May"), TR_NOOP("Jun"), TR_NOOP("Jul"), TR_NOOP("Aug"),
                                                   TR_NOOP("Sep"), TR_NOOP("Oct"), TR_NOOP("Nov"), TR_NOOP("Dec")};
            // TRANSLATORS: a date: {1} the day, {2} the month's short name, {3} the year ("4 Oct 2026")
            return trf("{1} {2} {3}", parts.tm_mday, tr(months[parts.tm_mon % 12]), parts.tm_year + 1900);
        }

        // "15 of 250 points", in the form the language has for that many in all.
        std::string pointsOf(int have, int all)
        {
            // TRANSLATORS: Points of achievements: {1} the player's, {2} all there are, which the form goes by.
            return trnf(static_cast<uint64_t>(std::max(all, 0)), "{1} of {2} point", "{1} of {2} points", have, all);
        }

        // A cup `size` high, its middle at `centre`: a bowl, two handles, a
        // stem and a foot. (The game's pop-up draws the same one.)
        void cup(ImDrawList *draw, ImVec2 centre, float size, ImU32 colour)
        {
            const float pi = 3.14159265f;
            const float bowl = size * 0.30f, top = centre.y - size * 0.45f;
            draw->PathArcTo(ImVec2(centre.x, top), bowl, 0.0f, pi, 16);
            draw->PathFillConvex(colour);
            const float handle = size * 0.12f, stroke = size * 0.07f;
            draw->PathArcTo(ImVec2(centre.x - bowl, top + size * 0.11f), handle, pi * 0.5f, pi * 1.5f, 8);
            draw->PathStroke(colour, 0, stroke);
            draw->PathArcTo(ImVec2(centre.x + bowl, top + size * 0.11f), handle, -pi * 0.5f, pi * 0.5f, 8);
            draw->PathStroke(colour, 0, stroke);
            draw->AddRectFilled(ImVec2(centre.x - size * 0.05f, top + bowl - 1.0f),
                                ImVec2(centre.x + size * 0.05f, centre.y + size * 0.27f), colour);
            draw->AddRectFilled(ImVec2(centre.x - size * 0.24f, centre.y + size * 0.27f),
                                ImVec2(centre.x + size * 0.24f, centre.y + size * 0.45f), colour, size * 0.05f);
        }

        // `text` on one line of `width` pixels, with an ellipsis where it was cut.
        std::string fitLine(ImFont *font, float size, const std::string &text, float width)
        {
            if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x <= width)
                return text;
            std::string cut = text;
            while (!cut.empty() && font->CalcTextSizeA(size, FLT_MAX, 0.0f, (cut + "\xE2\x80\xA6").c_str()).x > width)
            {
                // A whole character of UTF-8 at a time.
                do
                    cut.pop_back();
                while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0u) == 0x80u);
            }
            while (!cut.empty() && cut.back() == ' ')
                cut.pop_back();
            return cut + "\xE2\x80\xA6";
        }

        void row(Kit &kit, const Entry &entry)
        {
            ImDrawList *draw = ImGui::GetWindowDrawList();
            const bool casual = entry.unlocked && !entry.casual.empty();
            const ImU32 mark = !entry.unlocked ? alpha(kDim, 0.45f) : casual ? kDim : kGold;
            const float width = ImGui::GetContentRegionAvail().x, height = kit.px(68);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::PushID(static_cast<int>(entry.id));
            Kit::hit("##entry", ImVec2(width, height));
            const bool hot = Kit::hotItem();
            ImGui::PopID();
            draw->AddRectFilled(at, at + ImVec2(width, height), IM_COL32(255, 255, 255, hot ? 16 : entry.unlocked ? 8 : 3),
                                kit.px(12));

            // The cup on its square, dim until the entry is unlocked.
            const float side = kit.px(48);
            const ImVec2 icon0(at.x + kit.px(10), at.y + (height - side) / 2), icon1 = icon0 + ImVec2(side, side);
            draw->AddRectFilled(icon0, icon1, IM_COL32(255, 255, 255, 12), kit.px(8));
            draw->AddRect(icon0, icon1, IM_COL32(255, 255, 255, 20), kit.px(8));
            cup(draw, (icon0 + icon1) * 0.5f, side * 0.55f, mark);

            // At the right: the points, and when.
            const float rightWidth = kit.px(132), rightX = at.x + width - rightWidth - kit.px(12);
            // TRANSLATORS: What an achievement is worth, at the right of its line in the launcher.
            const std::string points =
                trnf(static_cast<uint64_t>(std::max(entry.points, 0)), "{1} point", "{1} points", entry.points);
            draw->AddText(kit.F.semibold, kit.px(12.5f), ImVec2(rightX, at.y + kit.px(14)), entry.unlocked ? mark : kDim,
                          points.c_str());
            // TRANSLATORS: Under an achievement's points: it has not been unlocked. An unlocked one has its date
            // there, or "Unlocked" where the date is not known.
            std::string when = tr("Locked");
            if (entry.unlocked)
            {
                when = dateText(entry.when);
                if (when.empty())
                    when = tr("Unlocked");
                // TRANSLATORS: After the date of an achievement that was unlocked with a cheat on: "5 Dec 2026 ·
                // casual". The note that slides in says CASUAL for the same.
                if (casual)
                    when += std::string(kSeparator) + tr("casual");
            }
            draw->AddText(kit.F.regular, kit.px(12.5f), ImVec2(rightX, at.y + kit.px(36)), entry.unlocked ? kDim : kFaint,
                          when.c_str());

            // The title, and what it is for.
            const float textX = icon1.x + kit.px(14), textWidth = rightX - textX - kit.px(12);
            const std::string title = fitLine(kit.F.semibold, kit.px(15.5f), entry.title, textWidth);
            const std::string words = fitLine(kit.F.regular, kit.px(13), entry.description, textWidth);
            draw->AddText(kit.F.semibold, kit.px(15.5f), ImVec2(textX, at.y + kit.px(15)),
                          entry.unlocked ? kText : alpha(kText, 0.72f), title.c_str());
            draw->AddText(kit.F.regular, kit.px(13), ImVec2(textX, at.y + kit.px(37)), entry.unlocked ? kDim : alpha(kDim, 0.75f),
                          words.c_str());
        }
    }

    void AchievementsPanel::read()
    {
        const std::string text = ps2x::achievements::listText(game().achievements);
        listed = false;
        if (text.empty() || !ps2x::achievements::readList(text, list))
            return;
        ps2x::achievements::readUnlocks(ps2x::achievements::unlockFile(), list);
        totals = ps2x::achievements::totals(list);
        listed = totals.entries > 0;
    }

    std::string AchievementsPanel::summary() const
    {
        if (!listed)
            return {};
        return trf("{1} of {2}", totals.unlocked, totals.entries) + kSeparator + pointsOf(totals.unlockedPoints, totals.points);
    }

    void AchievementsPanel::draw(Kit &kit, ImVec2 body, ImVec2 size, bool focus)
    {
        ImGui::SetCursorScreenPos(body);
        if (const char *asked = environment("ACHIEVEMENTS_SCROLL"); asked && scrolled < 10)
        {
            // A few frames: the first ones' scroll is clamped to a list not yet measured.
            ImGui::SetNextWindowScroll(ImVec2(0, kit.px(static_cast<float>(std::atof(asked)))));
            ++scrolled;
        }
        ImGui::BeginChild("##achievements", size, ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
        ImDrawList *draw = ImGui::GetWindowDrawList();

        // How far along: the share, the counts, the bar.
        const int share = totals.entries ? (totals.unlocked * 100 + totals.entries / 2) / totals.entries : 0;
        const std::string big = std::to_string(share) + "%";
        // TRANSLATORS: At the top of the launcher's Achievements panel: {1} unlocked of {2} in all, which the
        // form goes by.
        const std::string line = trnf(static_cast<uint64_t>(std::max(totals.entries, 0)), "{1} of {2} achievement unlocked",
                                      "{1} of {2} achievements unlocked", totals.unlocked, totals.entries);
        std::string under = pointsOf(totals.unlockedPoints, totals.points);
        // TRANSLATORS: After the points: how many of the unlocked ones were unlocked with a cheat on.
        if (totals.casual > 0)
            under += std::string(kSeparator) + trf("{1} casual (with a cheat on)", totals.casual);
        const ImVec2 top = ImGui::GetCursorScreenPos();
        draw->AddText(kit.F.display, kit.px(38), top, kText, big.c_str());
        const float beside = top.x + kit.textSize(kit.F.display, 38, big.c_str()).x + kit.px(16);
        draw->AddText(kit.F.semibold, kit.px(15), ImVec2(beside, top.y + kit.px(6)), kText, line.c_str());
        draw->AddText(kit.F.regular, kit.px(13), ImVec2(beside, top.y + kit.px(26)), kDim, under.c_str());
        ImGui::Dummy(ImVec2(0, kit.px(50)));
        kit.progress(totals.entries ? static_cast<float>(totals.unlocked) / static_cast<float>(totals.entries) : 0.0f);
        ImGui::Dummy(ImVec2(0, kit.px(12)));

        // All, Unlocked, Locked: L1 and R1 move between them too. (As tabs
        // they are not the words of an entry's state in every language: the
        // context tells them apart.)
        const char *const filters[3] = {trc("filter", "All"), trc("filter", "Unlocked"), trc("filter", "Locked")};
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1))
            filter = (filter + 2) % 3;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1))
            filter = (filter + 1) % 3;
        const float left = ImGui::GetCursorScreenPos().x, tabsY = ImGui::GetCursorScreenPos().y;
        float x = left;
        for (int i = 0; i < 3; ++i)
        {
            const ImVec2 nameSize = kit.textSize(kit.F.semibold, 14, filters[i]);
            const ImVec2 at(x, tabsY), tab(nameSize.x + kit.px(32), kit.px(36));
            ImGui::SetCursorScreenPos(at);
            ImGui::PushID(i);
            if (i == 0 && focus)
                ImGui::SetKeyboardFocusHere();
            if (Kit::hit("##filter", tab) && kit.cooldown == 0)
                filter = i;
            const bool hot = Kit::hotItem();
            ImGui::PopID();
            if (i == filter)
                draw->AddRectFilled(at, at + tab, IM_COL32(255, 255, 255, 30), kit.px(18));
            else if (hot)
                draw->AddRectFilled(at, at + tab, IM_COL32(255, 255, 255, 12), kit.px(18));
            draw->AddText(kit.F.semibold, kit.px(14), ImVec2(at.x + kit.px(16), at.y + (tab.y - nameSize.y) / 2),
                          i == filter ? kText : kDim, filters[i]);
            x += tab.x + kit.px(6);
        }
        ImGui::SetCursorScreenPos(ImVec2(left, tabsY + kit.px(46)));

        // The entries that are on, under the list's headings, in its order.
        const auto wanted = [this](const Entry &entry)
        { return entry.enabled && (filter == 0 || (filter == 1) == entry.unlocked); };
        const auto section = [&](const std::string &id, const std::string &title)
        {
            int shown = 0, have = 0, all = 0;
            for (const Entry &entry : list.entries)
            {
                if (!entry.enabled || entry.group != id)
                    continue;
                ++all;
                have += entry.unlocked ? 1 : 0;
                shown += wanted(entry) ? 1 : 0;
            }
            if (shown == 0)
                return;
            ImGui::Dummy(ImVec2(0, kit.px(6)));
            if (!title.empty())
            {
                const std::string heading = title + kSeparator + std::to_string(have) + " / " + std::to_string(all);
                kit.label(kit.F.semibold, 13, kDim, heading.c_str());
                ImGui::Dummy(ImVec2(0, kit.px(4)));
            }
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, kit.px(6)));
            for (const Entry &entry : list.entries)
                if (entry.group == id && wanted(entry))
                    row(kit, entry);
            ImGui::PopStyleVar();
        };
        section("", "");
        for (const ps2x::achievements::Group &group : list.groups)
            if (!group.id.empty())
                section(group.id, group.title);
        ImGui::Dummy(ImVec2(0, kit.px(10)));
        ImGui::EndChild();
    }
}
