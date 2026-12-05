// The look the launcher and the setup share (ui/launcher.cpp, ui/setup.cpp):
// the type (Inter, built in from fonts/inter), the colours, a picture of the
// game's own behind everything, and the widgets drawn over it - buttons,
// cards, lights, pills, a panel - each one reachable by the mouse, the
// keyboard and a controller.
//
// Every size is in design units, 1/720 of the window's height (px()), so a
// page is the same at any size and on any display scale.
//
// The words are the pages': they hand them over in the player's language
// (runtime/ps2_lang.h), which may be longer than the English a place was
// measured for. Buttons, cards and wrapped text grow with their words;
// fitLine is for a line that has only so much room.
#pragma once

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include "imgui.h"
#include "ps2x_launcher.h" // Picture

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace ps2x::launcher::look
{
    const ImU32 kText = IM_COL32(242, 240, 236, 255);
    const ImU32 kDim = IM_COL32(170, 166, 172, 255);
    const ImU32 kFaint = IM_COL32(118, 116, 124, 255);
    const ImU32 kOk = IM_COL32(104, 200, 128, 255);
    const ImU32 kWarn = IM_COL32(236, 176, 78, 255);
    const ImU32 kErr = IM_COL32(236, 92, 96, 255);
    const ImU32 kPanel = IM_COL32(13, 13, 17, 232);
    const ImU32 kCard = IM_COL32(255, 255, 255, 9);
    const ImU32 kLine = IM_COL32(255, 255, 255, 20);

    const double kLongAgo = -10; // a time (ImGui's clock) for "never": an animation long finished

    ImU32 alpha(ImU32 colour, float a);
    ImU32 mix(ImU32 a, ImU32 b, float t);
    float easeOut(float t);
    std::string sizeText(uint64_t bytes); // "1.4 GB", "31 MB"

    // A button's look: quiet, the page's main one (in the accent), or one that removes.
    enum class ButtonKind { Quiet, Main, Danger };

    // The mark at the start of a list's line.
    enum Mark { kNoMark, kTickMark, kDotMark, kRingMark };

    struct Fonts
    {
        ImFont *regular = nullptr, *medium = nullptr, *semibold = nullptr, *display = nullptr;
    };
    // The four Inter faces, Regular the default. While ImGui's fonts are
    // being set up (ui/window.h does it).
    void loadFonts(Fonts &fonts);
    // ImGui's own style, for what the widgets below do not draw themselves.
    void style();

    // The picture behind a window: a texture (ui/window.h makes it) and its size.
    struct Art
    {
        ImTextureID texture = ImTextureID_Invalid;
        float width = 0, height = 0;
        bool set() const { return texture != ImTextureID_Invalid && width > 0 && height > 0; }
    };

    // An outline as a picture `size` pixels square: white, its alpha how
    // much of each pixel the outline covers. The outline is closed polylines
    // in a unit square (`xy`: x, y, ...; `counts`: the points of each of the
    // `contours`), filled where the winding number is not zero. The footer's
    // link icons (ui/link_icons.h) are made with it at the size they are
    // drawn, so they are sharp in a window of any size.
    Picture outlinePicture(const float *xy, const int *counts, int contours, int size);

    // The widgets' state and the frame's measures; a page derives from it.
    struct Kit
    {
        Fonts F;
        ImU32 accent, accentBright; // the game's (Game::accent)
        float s = 1.0f, W = 0, H = 0, dt = 0;
        double now = 0;
        int frames = 0;
        int cooldown = 0; // frames during which activations are ignored
        std::map<ImGuiID, float> anim;
        std::string toast;
        double toastAt = kLongAgo;
        float wrapRight = 0; // inside a card: its padding's edge (screen x)
        float cardX0 = 0, cardX1 = 0;

        Kit();

        // At the start of each frame: the measures, the type's scale.
        void beginFrame();

        float px(float design) const { return design * s; }
        // An item the mouse, the keyboard and a pad all reach: ImGui leaves
        // an invisible button out of its navigation unless asked.
        static bool hit(const char *id, const ImVec2 &size);
        // The last item under the mouse, or focused while the keyboard or a pad is in use.
        static bool hotItem();
        float &animOf(ImGuiID id) { return anim[id]; }
        void approach(float &value, float target, float speed = 14.0f) const;

        ImVec2 textSize(ImFont *font, float size, const char *text, float wrap = 0.0f) const;
        // Letter-spaced, for the title (ASCII).
        float trackedWidth(ImFont *font, float size, const char *text, float track) const;
        void tracked(ImDrawList *draw, ImFont *font, float size, ImVec2 at, ImU32 colour, const char *text,
                     float track) const;
        // ImGui text in a font and size, wrapped to the region (or the card).
        void para(ImFont *font, float size, ImU32 colour, const char *text);
        // A path on one line, after `prefix`: if it does not fit, its middle gives way to "...".
        void pathLine(ImFont *font, float size, ImU32 colour, const char *prefix, const std::filesystem::path &path);
        // `text` on one line no wider than `width` pixels: as it is, or cut
        // between two characters with "..." after it.
        std::string fitLine(ImFont *font, float size, const std::string &text, float width) const;
        void say(const std::string &text);

        // A button `width` design units wide (0: as wide as its label needs).
        bool button(const char *label, float width, ButtonKind kind = ButtonKind::Quiet, bool enabled = true);
        float buttonWidth(const char *label, float width = 0) const; // in pixels
        void dot(ImDrawList *draw, ImVec2 centre, ImU32 colour) const;  // a filled light
        void ring(ImDrawList *draw, ImVec2 centre, ImU32 colour) const; // an empty one
        void tick(ImDrawList *draw, ImVec2 centre, ImU32 colour) const;
        // A line of a list: a mark, a name, a note after it.
        void listRow(Mark mark, ImU32 markColour, const char *name, ImU32 nameColour, const char *after = nullptr,
                     ImU32 afterColour = kFaint, ImFont *font = nullptr, float size = 14);
        // ImGui text in a font, a size and a colour, on one line.
        void label(ImFont *font, float size, ImU32 colour, const char *text);
        // A rounded label ending at `rightTop`.
        void pill(ImDrawList *draw, ImVec2 rightTop, const char *text, ImU32 colour) const;
        // A card around what is drawn between the two.
        void cardBegin();
        void cardEnd();
        // A bar, `filled` of it filled, as wide as the region.
        void progress(float filled);
        // An install's progress: the step, the bar, "x of y" and `more` after it.
        void installProgress(const std::string &what, uint64_t done, uint64_t total, const std::string &more = "");
        void toastDraw();

        // Enter, or a pad's confirm button; Esc, or a pad's back button: pressed this frame.
        static bool confirmPressed();
        static bool backPressed();

        // The window-sized ImGui window a page is drawn in.
        void beginWindow(const char *id);

        // The window's background: the picture (faded in by `artAlpha`; a
        // dark gradient in the accent without it), darkened on the left and
        // at the foot for the text, and by `shade` for a panel over it.
        void backdrop(const Art &art, float artAlpha, float shade);
        // The game's title and RECOMPILED under it, at the top left.
        void title();
        // The panel on the right, `shown` (0..1) of the way in, with its
        // heading; the content's top-left and size come back. With
        // `closable`, a close button at its top right: true when pressed.
        bool panelFrame(const char *heading, const char *sub, float shown, bool closable, ImVec2 *body,
                        ImVec2 *bodySize);
    };
}
