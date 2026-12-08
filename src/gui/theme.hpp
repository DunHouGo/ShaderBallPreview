// One place for the editor's look: a light and a dark palette, the shared
// metrics, and the ImGui style that ties them together. Every hard-coded colour
// in the editor reads from ui_palette() so a theme switch is a single call.
#pragma once

#include <cmath>
#include <cstdarg>

#include "imgui.h"

namespace ui {

enum class ThemeMode { Auto, Light, Dark };

struct Palette {
    ImVec4 window_bg;
    ImVec4 surface;        // side panel / menu bar
    ImVec4 field;          // inputs, combo boxes
    ImVec4 field_hovered;
    ImVec4 field_active;
    ImVec4 button;
    ImVec4 button_hovered;
    ImVec4 button_active;
    ImVec4 header;
    ImVec4 header_hovered;
    ImVec4 header_active;
    ImVec4 border;
    ImVec4 text;
    ImVec4 text_muted;
    ImVec4 text_disabled;
    ImVec4 accent;
    ImVec4 on_accent;      // label colour that stays legible on the accent
    ImVec4 accent_hovered;
    ImVec4 accent_active;
    ImVec4 selection;
    ImVec4 stage;          // behind the shader ball
    ImVec4 checker_a;
    ImVec4 checker_b;
    ImVec4 image_border;
    ImVec4 ok;
    ImVec4 warn;
    ImVec4 danger;
    bool dark = false;
};

inline ImVec4 rgb(int r, int g, int b, float a = 1.0f) {
    return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                  static_cast<float>(b) / 255.0f, a);
}

inline ImVec4 fade(ImVec4 colour, float alpha) {
    colour.w = alpha;
    return colour;
}

inline Palette make_palette(bool dark) {
    Palette p;
    p.dark = dark;
    if (dark) {
        p.window_bg = rgb(20, 21, 25);
        p.surface = rgb(27, 29, 33);
        p.field = rgb(36, 38, 43);
        p.field_hovered = rgb(42, 45, 51);
        p.field_active = rgb(48, 51, 58);
        p.button = rgb(38, 41, 47);
        p.button_hovered = rgb(47, 51, 58);
        p.button_active = rgb(56, 61, 70);
        p.header = rgb(42, 46, 53);
        p.header_hovered = rgb(50, 55, 63);
        p.header_active = rgb(58, 64, 74);
        p.border = rgb(51, 54, 60);
        p.text = rgb(230, 231, 234);
        p.text_muted = rgb(156, 160, 170);
        p.text_disabled = rgb(106, 110, 120);
        p.accent = rgb(110, 155, 242);
        p.on_accent = rgb(14, 17, 23);
        p.accent_hovered = rgb(130, 172, 248);
        p.accent_active = rgb(92, 138, 226);
        p.selection = fade(rgb(110, 155, 242), 0.35f);
        p.stage = rgb(15, 16, 19);
        p.checker_a = rgb(42, 44, 49);
        p.checker_b = rgb(33, 35, 39);
        p.image_border = rgb(255, 255, 255, 0.18f);
        p.ok = rgb(104, 199, 138);
        p.warn = rgb(230, 176, 92);
        p.danger = rgb(236, 122, 112);
    } else {
        p.window_bg = rgb(242, 242, 245);
        p.surface = rgb(249, 249, 251);
        p.field = rgb(255, 255, 255);
        p.field_hovered = rgb(252, 252, 254);
        p.field_active = rgb(246, 248, 253);
        p.button = rgb(236, 236, 241);
        p.button_hovered = rgb(228, 228, 235);
        p.button_active = rgb(218, 218, 227);
        p.header = rgb(228, 228, 235);
        p.header_hovered = rgb(221, 221, 230);
        p.header_active = rgb(212, 213, 224);
        p.border = rgb(214, 214, 222);
        p.text = rgb(28, 28, 31);
        p.text_muted = rgb(110, 110, 120);
        p.text_disabled = rgb(160, 160, 170);
        p.accent = rgb(61, 111, 216);
        p.on_accent = rgb(255, 255, 255);
        p.accent_hovered = rgb(52, 99, 200);
        p.accent_active = rgb(44, 87, 180);
        p.selection = fade(rgb(61, 111, 216), 0.28f);
        p.stage = rgb(233, 233, 238);
        p.checker_a = rgb(255, 255, 255);
        p.checker_b = rgb(230, 231, 236);
        p.image_border = rgb(0, 0, 0, 0.14f);
        p.ok = rgb(31, 138, 76);
        p.warn = rgb(178, 107, 0);
        p.danger = rgb(192, 57, 43);
    }
    return p;
}

/// The palette of the theme currently applied; widgets read status colours and
/// the preview stage from here instead of carrying their own constants.
inline Palette& palette() {
    static Palette current = make_palette(true);
    return current;
}

inline void apply_style(bool dark) {
    ImGuiStyle& style = ImGui::GetStyle();
    const Palette p = make_palette(dark);
    palette() = p;

    // Metrics are shared by both themes: roomier than upstream defaults so the
    // panel reads as grouped rows instead of a wall of controls.
    style.WindowPadding = ImVec2(16, 12);
    style.FramePadding = ImVec2(9, 5);
    style.CellPadding = ImVec2(6, 4);
    style.ItemSpacing = ImVec2(9, 9);
    style.ItemInnerSpacing = ImVec2(6, 5);
    style.IndentSpacing = 18.0f;
    style.ScrollbarSize = 12.0f;
    style.GrabMinSize = 11.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowRounding = 9.0f;
    style.ChildRounding = 9.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 8.0f;
    style.ScrollbarRounding = 8.0f;
    style.GrabRounding = 6.0f;
    style.TabRounding = 6.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextPadding = ImVec2(12, 6);
    style.DisabledAlpha = 0.55f;
    style.WindowMenuButtonPosition = ImGuiDir_None;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = p.text;
    c[ImGuiCol_TextDisabled] = p.text_muted;
    c[ImGuiCol_TextLink] = p.accent;
    c[ImGuiCol_TextSelectedBg] = p.selection;
    c[ImGuiCol_WindowBg] = p.window_bg;
    c[ImGuiCol_ChildBg] = p.surface;
    c[ImGuiCol_PopupBg] = p.surface;
    c[ImGuiCol_MenuBarBg] = p.surface;
    c[ImGuiCol_Border] = p.border;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = p.field;
    c[ImGuiCol_FrameBgHovered] = p.field_hovered;
    c[ImGuiCol_FrameBgActive] = p.field_active;
    c[ImGuiCol_TitleBg] = p.surface;
    c[ImGuiCol_TitleBgActive] = p.surface;
    c[ImGuiCol_TitleBgCollapsed] = p.surface;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = fade(p.text_muted, 0.35f);
    c[ImGuiCol_ScrollbarGrabHovered] = fade(p.text_muted, 0.55f);
    c[ImGuiCol_ScrollbarGrabActive] = fade(p.text, 0.55f);
    c[ImGuiCol_CheckMark] = p.accent;
    c[ImGuiCol_SliderGrab] = p.accent;
    c[ImGuiCol_SliderGrabActive] = p.accent_active;
    c[ImGuiCol_Button] = p.button;
    c[ImGuiCol_ButtonHovered] = p.button_hovered;
    c[ImGuiCol_ButtonActive] = p.button_active;
    c[ImGuiCol_Header] = p.header;
    c[ImGuiCol_HeaderHovered] = p.header_hovered;
    c[ImGuiCol_HeaderActive] = p.header_active;
    c[ImGuiCol_Separator] = p.border;
    c[ImGuiCol_SeparatorHovered] = p.accent;
    c[ImGuiCol_SeparatorActive] = p.accent_hovered;
    c[ImGuiCol_ResizeGrip] = fade(p.text_muted, 0.20f);
    c[ImGuiCol_ResizeGripHovered] = fade(p.text_muted, 0.45f);
    c[ImGuiCol_ResizeGripActive] = fade(p.accent, 0.65f);
    c[ImGuiCol_Tab] = p.surface;
    c[ImGuiCol_TabHovered] = p.header_hovered;
    c[ImGuiCol_TabSelected] = p.window_bg;
    c[ImGuiCol_TabSelectedOverline] = p.accent;
    c[ImGuiCol_TabDimmed] = p.surface;
    c[ImGuiCol_TabDimmedSelected] = p.window_bg;
    c[ImGuiCol_PlotLines] = p.text_muted;
    c[ImGuiCol_PlotLinesHovered] = p.accent;
    c[ImGuiCol_PlotHistogram] = p.accent;
    c[ImGuiCol_PlotHistogramHovered] = p.accent_hovered;
    c[ImGuiCol_TableHeaderBg] = p.surface;
    c[ImGuiCol_TableBorderStrong] = p.border;
    c[ImGuiCol_TableBorderLight] = fade(p.border, 0.6f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = fade(p.text, 0.03f);
    c[ImGuiCol_NavCursor] = p.accent;
    c[ImGuiCol_DragDropTarget] = p.accent;
    c[ImGuiCol_ModalWindowDimBg] = rgb(0, 0, 0, dark ? 0.55f : 0.35f);
}

/// A filled call to action; everything else stays neutral so one button per
/// panel reads as *the* action (save, apply).
inline void push_accent_button() {
    const Palette& p = palette();
    ImGui::PushStyleColor(ImGuiCol_Button, p.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, p.accent_hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, p.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, p.on_accent);
}

inline void pop_accent_button() {
    ImGui::PopStyleColor(4);
}

/// Status line text: one helper per meaning, so a theme switch never leaves a
/// stale half-transparent red behind.
inline void text_danger(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, palette().danger);
    ImGui::TextV(fmt, args);
    ImGui::PopStyleColor();
    va_end(args);
}

inline void text_warn(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, palette().warn);
    ImGui::TextV(fmt, args);
    ImGui::PopStyleColor();
    va_end(args);
}

inline void text_ok(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, palette().ok);
    ImGui::TextV(fmt, args);
    ImGui::PopStyleColor();
    va_end(args);
}

}  // namespace ui
