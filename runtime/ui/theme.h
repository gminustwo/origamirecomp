// The recomp's own UI colors - start screen (launcher.mm), in-game menu (menu.mm, option_rows.mm, controls_ui.mm):
// Paper Mario: The Origami King's festival: the night-blue of its menus' backing for panels, Olivia's gold for what's
// selected and for frames, the logo's red-orange for headings, white paper for text. (TTYDRecomp's were its stage:
// curtain red and gold.)
#pragma once
#include <math.h>

#include "imgui.h"

namespace theme {
static const ImVec4 accent(1.00f, 0.84f, 0.26f, 1);       // Olivia's gold: selection, focus, progress
static const ImVec4 accent_dim(0.76f, 0.58f, 0.17f, 1);
static const ImVec4 heading(1.00f, 0.50f, 0.22f, 1);      // the logo's red-orange: titles, section headings
static const ImVec4 text(1.00f, 0.99f, 0.96f, 1);         // white paper
static const ImVec4 text_dim(0.76f, 0.82f, 0.90f, 1);
static const ImVec4 panel(0.055f, 0.085f, 0.165f, 0.95f); // windows: night-blue backing
static const ImVec4 panel_inner(0.085f, 0.125f, 0.23f, 0.88f);
static const ImVec4 frame(0.13f, 0.20f, 0.36f, 1);        // buttons, fields, tabs
static const ImVec4 frame_hot(0.19f, 0.31f, 0.54f, 1);
static const ImVec4 frame_on(0.25f, 0.42f, 0.70f, 1);
static const ImVec4 line(0.62f, 0.50f, 0.24f, 1);         // separators: gold
static const ImVec4 good(0.56f, 0.92f, 0.45f, 1);         // "ready", done
static const ImVec4 bad(1.00f, 0.46f, 0.40f, 1);          // failures
static const ImVec4 warn(1.00f, 0.78f, 0.36f, 1);

inline ImU32 u32(const ImVec4 &c, float alpha = -1) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, alpha < 0 ? c.w : alpha));
}

// The in-game menu (menu.mm, option_rows.mm, controls_ui.mm) in the game's colors: gold-trimmed cards with rounded
// corners over night blue; buttons a deeper blue, the selected one lit with a bright gold outline; text white paper.
static const ImVec4 mp_line(0.96f, 0.72f, 0.26f, 1);        // frames
static const ImVec4 mp_bright(1.00f, 0.90f, 0.52f, 1);      // the selected button's outline, the title
static const ImVec4 mp_fill(0.11f, 0.18f, 0.33f, 0.84f);    // a button
static const ImVec4 mp_fill_hot(0.19f, 0.31f, 0.56f, 0.92f);
static const ImVec4 mp_bg(0.04f, 0.065f, 0.13f, 0.94f);     // panels
static const ImVec4 mp_text(1.00f, 0.99f, 0.96f, 1);
static const ImVec4 mp_text_dim(0.98f, 0.78f, 0.45f, 1);    // section headings, hints

// A card's outline: a rectangle with rounded corners (cut: their radius). (PrimeRecomp cut two corners off at 45
// degrees, as Metroid Prime's pause screens do; TTYD's menus are rounded paper.)
inline void chamfer_path(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut) {
    dl->PathRect(a, b, cut, ImDrawFlags_RoundCornersAll);
}
inline void chamfer_fill(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut, ImU32 col) {
    chamfer_path(dl, a, b, cut);
    dl->PathFillConvex(col);
}
inline void chamfer_line(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut, ImU32 col, float thick) {
    chamfer_path(dl, a, b, cut);
    dl->PathStroke(col, ImDrawFlags_Closed, thick);
}
// the outline with a glow: wider, fainter copies of it around (k: the UI's scale)
inline void chamfer_glow(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut, const ImVec4 &c, float thick, float k,
                         float strength = 1) {
    for (int i = 3; i >= 1; i--) {
        float g = i * 1.6f * k;
        chamfer_line(dl, ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), cut + g * 0.6f,
                     u32(c, 0.07f * strength), thick + i * 1.5f * k);
    }
    chamfer_line(dl, a, b, cut, u32(c), thick);
}
// the panels' backdrop: small stars in rows, every other row shifted half a step (TTYD's menus are patterned
// paper; PrimeRecomp drew Metroid Prime's dot grid here)
inline void dot_grid(ImDrawList *dl, ImVec2 a, ImVec2 b, float step, ImU32 col) {
    float ro = step * 0.13f > 1.6f ? step * 0.13f : 1.6f, ri = ro * 0.45f;
    ImVec2 o[5], in[5];
    for (int k = 0; k < 5; k++) {
        float t = -1.5707963f + k * 1.2566371f;
        o[k] = ImVec2(cosf(t) * ro, sinf(t) * ro);
        in[k] = ImVec2(cosf(t + 0.6283185f) * ri, sinf(t + 0.6283185f) * ri);
    }
    int row = 0;
    for (float y = a.y + step * 0.5f; y < b.y; y += step, row++)
        for (float x = a.x + step * (row & 1 ? 1.0f : 0.5f); x < b.x; x += step) {
            ImVec2 c(x, y), p[5];
            for (int k = 0; k < 5; k++) p[k] = ImVec2(c.x + in[k].x, c.y + in[k].y);
            dl->AddConvexPolyFilled(p, 5, col);  // (the middle, then the five points)
            for (int k = 0; k < 5; k++)
                dl->AddTriangleFilled(ImVec2(c.x + o[k].x, c.y + o[k].y), p[k], p[(k + 4) % 5], col);
        }
}
// A word as a paper cut-out, as Paper Mario's sprites and logo are: a soft shadow under the paper, the paper's white
// edge around the letters (edge: its width), a thin dark outline inside it if `outline`, then the letters from `top`
// to `bottom` (a gradient). alpha: the paper's.
inline void paper_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, ImU32 top, ImU32 bottom, const char *t,
                       float edge, int alpha = 255, ImU32 outline = 0) {
    const int n = 16;
    for (int pass = 0; pass < 2; pass++)  // the shadow (the paper's shape, down and to the right), the paper
        for (int i = 0; i < n; i++) {
            float a = i * 6.2831853f / n, dx = pass ? 0 : edge * 0.7f, dy = pass ? 0 : edge * 1.2f;
            dl->AddText(font, size, ImVec2(p.x + cosf(a) * edge + dx, p.y + sinf(a) * edge + dy),
                        pass ? IM_COL32(255, 251, 240, alpha) : IM_COL32(6, 12, 28, alpha * 22 / 255), t);
        }
    if (outline)
        for (int i = 0; i < 8; i++) {
            float a = i * 6.2831853f / 8, r = edge * 0.36f;
            dl->AddText(font, size, ImVec2(p.x + cosf(a) * r, p.y + sinf(a) * r), outline, t);
        }
    int v0 = dl->VtxBuffer.Size;
    dl->AddText(font, size, p, top, t);
    if (top == bottom) return;
    float y0 = p.y + size * 0.2f, y1 = p.y + size * 0.85f;
    ImVec4 ca = ImGui::ColorConvertU32ToFloat4(top), cb = ImGui::ColorConvertU32ToFloat4(bottom);
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        float f = (dl->VtxBuffer[i].pos.y - y0) / (y1 - y0);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        dl->VtxBuffer[i].col = ImGui::ColorConvertFloat4ToU32(ImVec4(ca.x + (cb.x - ca.x) * f, ca.y + (cb.y - ca.y) * f,
                                                                     ca.z + (cb.z - ca.z) * f, ca.w + (cb.w - ca.w) * f));
    }
}
// a check box (s: its side): a cut-corner box, filled and ticked when on; lit: selected; off: grayed out
inline void check_box(ImDrawList *dl, ImVec2 c, float s, bool on, bool lit, bool off, float k) {
    ImVec2 a(c.x - s * 0.5f, c.y - s * 0.5f), b(c.x + s * 0.5f, c.y + s * 0.5f);
    float cut = s * 0.22f;
    chamfer_fill(dl, a, b, cut, IM_COL32(0, 0, 0, 150));
    ImVec4 edge = off ? ImVec4(0.45f, 0.36f, 0.30f, 1) : lit ? mp_bright : mp_line;
    chamfer_line(dl, a, b, cut, u32(edge), (lit ? 2.2f : 1.6f) * k);
    if (!on) return;
    float in = s * 0.17f;
    chamfer_fill(dl, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), cut * 0.6f,
                 off ? IM_COL32(110, 80, 60, 255) : u32(lit ? mp_bright : mp_line));
    ImVec2 t[3] = {ImVec2(c.x - s * 0.22f, c.y + s * 0.01f), ImVec2(c.x - s * 0.05f, c.y + s * 0.17f),
                   ImVec2(c.x + s * 0.24f, c.y - s * 0.18f)};
    dl->AddPolyline(t, 3, IM_COL32(30, 12, 2, 255), ImDrawFlags_None, 2.6f * k);
}

// ImGui's colors in this palette (the in-game menu's style, the start screen's buttons and popups)
inline void apply(ImGuiStyle &s) {
    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg] = panel;
    c[ImGuiCol_ChildBg] = panel_inner;
    c[ImGuiCol_PopupBg] = ImVec4(panel.x, panel.y, panel.z, 0.98f);
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = text_dim;
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = frame_hot;
    c[ImGuiCol_FrameBgActive] = frame_on;
    c[ImGuiCol_Button] = frame;
    c[ImGuiCol_ButtonHovered] = frame_hot;
    c[ImGuiCol_ButtonActive] = frame_on;
    c[ImGuiCol_Header] = frame_hot;
    c[ImGuiCol_HeaderHovered] = frame_on;
    c[ImGuiCol_HeaderActive] = frame_on;
    c[ImGuiCol_Tab] = frame;
    c[ImGuiCol_TabHovered] = frame_hot;
    c[ImGuiCol_TabSelected] = frame_on;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent_dim;
    c[ImGuiCol_SliderGrabActive] = accent;
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_Separator] = line;
    c[ImGuiCol_Border] = ImVec4(line.x, line.y, line.z, 0.6f);
    c[ImGuiCol_TableHeaderBg] = frame;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.03f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.01f, 0.02f, 0.05f, 0.62f);  // (ImGui's own: a light gray veil)
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_WindowBg];
}
}  // namespace theme
