// The first start's question, which language: see ui/pages.h.
#include "ui/pages.h"
#include "game.h"
#include "runtime/ps2_settings_store.h"

#include <algorithm>
#include <cstring>

namespace ps2x::launcher
{
    using namespace look;

    void LanguagePage::start()
    {
        open = false;
        list.clear();
        const std::vector<ps2x::UiLanguage> translations = ps2x::uiLanguages();
        if (translations.empty())
            return; // English is all there is
        const char *asked = environment("LAUNCHER_OPEN");
        if (!asked || std::strcmp(asked, "language") != 0)
        {
            if (ps2x::uiLanguageChosen())
                return;
            // A window a test drives, or one nobody sees, has nobody to answer.
            for (const char *test : {"SETUP_AUTO", "SETUP_GRAB", "SETUP_ADD", "LAUNCHER_AUTO", "LAUNCHER_GRAB",
                                     "LAUNCHER_KEYS", "LAUNCHER_OPEN", "WINDOW_HIDDEN"})
                if (environment(test))
                    return;
        }
        list.push_back({"en", "English"});
        list.insert(list.end(), translations.begin(), translations.end());
        const std::string inUse = ps2x::uiLanguage(); // the system's, where there is a translation for it
        picked = 0;
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].code == inUse)
                picked = static_cast<int>(i);
        open = true;
        focus = true;
        openedAt = -1;
    }

    bool LanguagePage::draw(Kit &kit, bool press)
    {
        if (openedAt < 0)
            openedAt = kit.now;
        ImVec2 body, size;
        kit.panelFrame(tr("Language"), tr("Choose the launcher's language. You can change it later in Settings."),
                       easeOut(static_cast<float>(kit.now - openedAt) / 0.3f), false, &body, &size);
        ImDrawList *draw = ImGui::GetWindowDrawList();
        const ImGuiIO &io = ImGui::GetIO();
        bool done = press;
        int pick = picked;
        ImGui::SetCursorScreenPos(body);
        ImGui::BeginChild("##languages", ImVec2(size.x, size.y - kit.px(64)), ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground);
        for (int i = 0; i < static_cast<int>(list.size()); ++i)
        {
            const std::string &name = list[static_cast<size_t>(i)].name; // each under its own name
            const float width = ImGui::GetContentRegionAvail().x - kit.px(4), height = kit.px(54);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const bool on = i == picked;
            ImGui::PushID(i);
            if (focus && on && io.NavVisible)
                ImGui::SetKeyboardFocusHere();
            Kit::hit("##language", ImVec2(width, height));
            if (on)
                ImGui::SetItemDefaultFocus(); // the keyboard or a pad starts from it
            const bool hot = Kit::hotItem();
            if (kit.cooldown == 0)
            {
                // pointed at with the mouse, or reached with the keyboard or a pad: picked
                if (ImGui::IsItemClicked() || (ImGui::IsItemFocused() && io.NavVisible))
                    pick = i;
                if (ImGui::IsItemActivated() && !ImGui::IsMouseClicked(0))
                    done = true; // Enter, Space, a pad's confirm
            }
            float &a = kit.animOf(ImGui::GetItemID());
            kit.approach(a, hot || on ? 1.0f : 0.0f);
            ImGui::PopID();
            draw->AddRectFilled(at, at + ImVec2(width, height),
                                IM_COL32(255, 255, 255, static_cast<int>(on ? 22.0f : 6.0f + 10.0f * a)), kit.px(12));
            if (on)
                draw->AddRect(at, at + ImVec2(width, height), alpha(kit.accentBright, 0.9f), kit.px(12), 0, kit.px(1.5f));
            const ImVec2 centre(at.x + kit.px(26), at.y + height / 2);
            if (on)
                kit.dot(draw, centre, kit.accentBright);
            else
                kit.ring(draw, centre, kFaint);
            const ImVec2 nameSize = kit.textSize(kit.F.medium, 17, name.c_str());
            draw->AddText(kit.F.medium, kit.px(17), ImVec2(at.x + kit.px(48), at.y + (height - nameSize.y) / 2),
                          on ? kText : alpha(kText, 0.72f), name.c_str());
            ImGui::Dummy(ImVec2(0, kit.px(4)));
        }
        ImGui::EndChild();
        focus = false;
        if (pick != picked) // the page in that language at once
        {
            picked = pick;
            ps2x::setUiLanguage(list[static_cast<size_t>(picked)].code);
        }
        // the foot: the way on
        const float y = body.y + size.y - kit.px(44), right = body.x + size.x;
        draw->AddLine(ImVec2(body.x, y - kit.px(16)), ImVec2(right, y - kit.px(16)), kLine);
        const char *go = tr("Continue");
        const float buttonWidth = std::max(kit.px(136), kit.buttonWidth(go));
        ImGui::SetCursorScreenPos(ImVec2(right - buttonWidth, y));
        if (kit.button(go, buttonWidth / kit.s, ButtonKind::Main))
            done = true;
        if (!io.NavVisible && kit.cooldown == 0 && Kit::confirmPressed())
            done = true;
        if (!done)
            return false;
        chosen = list[static_cast<size_t>(picked)].code;
        ps2x::setUiLanguage(chosen);
        ps2x::setSetting("launcher.language", chosen.c_str());
        ps2x::saveSettings();
        open = false;
        kit.cooldown = 6; // the key that answered does not also press what is shown next
        return true;
    }
}
