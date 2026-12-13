#pragma once

// Material 3 Expressive-inspired helpers for Dear ImGui.
// Include after imgui.h; call ApplyTheme() once after creating the ImGui context.
#include "imgui.h"
#include <cmath>
#include <cstring>
#include <string>

namespace m3e {

struct Palette {
    ImVec4 background;
    ImVec4 surface;
    ImVec4 surface_container;
    ImVec4 surface_high;
    ImVec4 outline;
    ImVec4 text;
    ImVec4 text_muted;
    ImVec4 primary;
    ImVec4 on_primary;
    ImVec4 secondary;
    ImVec4 tertiary;
    ImVec4 success;
    ImVec4 error;
};

inline Palette DarkPalette() {
    return {
        ImVec4(0.055f, 0.063f, 0.082f, 1.0f), // background
        ImVec4(0.090f, 0.102f, 0.129f, 1.0f), // surface
        ImVec4(0.125f, 0.141f, 0.176f, 1.0f), // surface container
        ImVec4(0.170f, 0.188f, 0.231f, 1.0f), // high container
        ImVec4(0.270f, 0.294f, 0.345f, 1.0f), // outline
        ImVec4(0.914f, 0.925f, 0.957f, 1.0f),
        ImVec4(0.659f, 0.686f, 0.741f, 1.0f),
        ImVec4(0.690f, 0.753f, 1.000f, 1.0f), // expressive blue
        ImVec4(0.055f, 0.106f, 0.220f, 1.0f),
        ImVec4(0.796f, 0.741f, 0.953f, 1.0f),
        ImVec4(0.965f, 0.702f, 0.792f, 1.0f),
        ImVec4(0.565f, 0.831f, 0.682f, 1.0f),
        ImVec4(1.000f, 0.702f, 0.686f, 1.0f)
    };
}

inline Palette LightPalette() {
    return {
        ImVec4(0.957f, 0.957f, 0.976f, 1.0f),
        ImVec4(0.985f, 0.984f, 1.000f, 1.0f),
        ImVec4(0.925f, 0.925f, 0.953f, 1.0f),
        ImVec4(0.875f, 0.882f, 0.925f, 1.0f),
        ImVec4(0.765f, 0.776f, 0.824f, 1.0f),
        ImVec4(0.102f, 0.114f, 0.153f, 1.0f),
        ImVec4(0.349f, 0.365f, 0.412f, 1.0f),
        ImVec4(0.173f, 0.298f, 0.639f, 1.0f),
        ImVec4(1.000f, 1.000f, 1.000f, 1.0f),
        ImVec4(0.365f, 0.286f, 0.529f, 1.0f),
        ImVec4(0.596f, 0.235f, 0.365f, 1.0f),
        ImVec4(0.153f, 0.439f, 0.322f, 1.0f),
        ImVec4(0.690f, 0.180f, 0.165f, 1.0f)
    };
}

inline Palette& CurrentPalette() {
    static Palette palette = DarkPalette();
    return palette;
}

inline void SetDark(bool dark) { CurrentPalette() = dark ? DarkPalette() : LightPalette(); }

inline bool& MotionEnabled() {
    static bool enabled = true;
    return enabled;
}

inline void SetMotionEnabled(bool enabled) { MotionEnabled() = enabled; }

inline ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                  a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// Frame-rate-independent exponential easing. State is stored in ImGui's per-context storage.
inline float Animate(ImGuiID id, float target, float speed = 15.0f) {
    ImGuiStorage* storage = ImGui::GetStateStorage();
    float current = storage->GetFloat(id, 0.0f);
    if (!MotionEnabled()) {
        current = target;
    } else {
        const float dt = ImGui::GetIO().DeltaTime;
        const float alpha = 1.0f - std::exp(-speed * (dt > 0.1f ? 0.1f : dt));
        current += (target - current) * alpha;
        if (std::fabs(target - current) < 0.001f) current = target;
    }
    storage->SetFloat(id, current);
    return current;
}

inline float SmoothProgress(float current, float target, float speed = 15.0f) {
    if (!MotionEnabled()) return target;
    const float dt = ImGui::GetIO().DeltaTime;
    const float alpha = 1.0f - std::exp(-speed * (dt > 0.1f ? 0.1f : dt));
    current += (target - current) * alpha;
    return std::fabs(target - current) < 0.001f ? target : current;
}

inline void ApplyTheme() {
    const Palette& p = CurrentPalette();
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.WindowRounding = 20.0f;
    s.ChildRounding = 18.0f;
    s.FrameRounding = 12.0f;
    s.PopupRounding = 14.0f;
    s.ScrollbarRounding = 12.0f;
    s.GrabRounding = 10.0f;
    s.TabRounding = 12.0f;
    s.WindowPadding = ImVec2(18.0f, 16.0f);
    s.FramePadding = ImVec2(12.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 8.0f);
    s.ItemInnerSpacing = ImVec2(8.0f, 8.0f);
    s.IndentSpacing = 22.0f;
    s.ScrollbarSize = 12.0f;
    s.GrabMinSize = 12.0f;
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize = 0.0f;
    s.PopupBorderSize = 1.0f;
    s.FrameBorderSize = 0.0f;
    s.Colors[ImGuiCol_Text] = p.text;
    s.Colors[ImGuiCol_TextDisabled] = p.text_muted;
    s.Colors[ImGuiCol_WindowBg] = p.background;
    s.Colors[ImGuiCol_ChildBg] = p.surface;
    s.Colors[ImGuiCol_PopupBg] = p.surface_container;
    s.Colors[ImGuiCol_Border] = p.outline;
    s.Colors[ImGuiCol_FrameBg] = p.surface_container;
    s.Colors[ImGuiCol_FrameBgHovered] = p.surface_high;
    s.Colors[ImGuiCol_FrameBgActive] = p.surface_high;
    s.Colors[ImGuiCol_TitleBg] = p.background;
    s.Colors[ImGuiCol_TitleBgActive] = p.background;
    s.Colors[ImGuiCol_MenuBarBg] = p.surface;
    s.Colors[ImGuiCol_ScrollbarBg] = p.background;
    s.Colors[ImGuiCol_ScrollbarGrab] = p.outline;
    s.Colors[ImGuiCol_ScrollbarGrabHovered] = p.text_muted;
    s.Colors[ImGuiCol_ScrollbarGrabActive] = p.primary;
    s.Colors[ImGuiCol_CheckMark] = p.primary;
    s.Colors[ImGuiCol_SliderGrab] = p.primary;
    s.Colors[ImGuiCol_SliderGrabActive] = p.primary;
    s.Colors[ImGuiCol_Button] = p.surface_high;
    s.Colors[ImGuiCol_ButtonHovered] = p.primary;
    s.Colors[ImGuiCol_ButtonActive] = p.primary;
    s.Colors[ImGuiCol_Header] = p.surface_high;
    s.Colors[ImGuiCol_HeaderHovered] = p.surface_high;
    s.Colors[ImGuiCol_HeaderActive] = p.primary;
    s.Colors[ImGuiCol_Separator] = p.outline;
    s.Colors[ImGuiCol_ResizeGrip] = p.primary;
    s.Colors[ImGuiCol_ResizeGripHovered] = p.primary;
    s.Colors[ImGuiCol_ResizeGripActive] = p.primary;
    s.Colors[ImGuiCol_Tab] = p.surface;
    s.Colors[ImGuiCol_TabHovered] = p.surface_high;
    s.Colors[ImGuiCol_TabSelected] = p.surface_high;
    s.Colors[ImGuiCol_NavHighlight] = p.primary;
    s.Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.55f);
}

inline bool AnimatedSurfaceButton(const char* label, const ImVec2& size,
                                  const ImVec4& base, const ImVec4& hover,
                                  const ImVec4& active, const ImVec4& text,
                                  float rounding, const ImVec4* border = nullptr) {
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImGuiID id = ImGui::GetItemID();
    const float hoverT = Animate(id ^ 0x62D9F62B, hovered ? 1.0f : 0.0f, 18.0f);
    const float pressT = Animate(id ^ 0x1B873593, held ? 1.0f : 0.0f, 24.0f);
    ImVec4 fill = Mix(base, hover, hoverT);
    fill = Mix(fill, active, pressT * 0.65f);

    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
    const float scale = 1.0f + hoverT * 0.008f - pressT * 0.018f;
    const ImVec2 half((max.x - min.x) * 0.5f * scale, (max.y - min.y) * 0.5f * scale);
    const ImVec2 drawMin(center.x - half.x, center.y - half.y);
    const ImVec2 drawMax(center.x + half.x, center.y + half.y);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(drawMin, drawMax, ImGui::GetColorU32(fill), rounding);
    if (border) draw->AddRect(drawMin, drawMax, ImGui::GetColorU32(*border), rounding, 0, 1.0f);

    const char* end = label;
    while (*end && !(end[0] == '#' && end[1] == '#')) ++end;
    const ImVec2 textSize = ImGui::CalcTextSize(label, end);
    const ImVec2 textPos(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f);
    const ImVec4 textColor = Mix(text, active.w > 0.0f ? CurrentPalette().on_primary : text, pressT * 0.65f);
    draw->AddText(textPos, ImGui::GetColorU32(textColor), label, end);
    return pressed;
}

inline bool Button(const char* label, const ImVec2& size = ImVec2(0, 0), bool filled = false) {
    const Palette& p = CurrentPalette();
    const ImVec4 base = filled ? p.primary : p.surface_high;
    const ImVec4 hover = filled ? Mix(p.primary, ImVec4(1, 1, 1, 1), 0.09f) : p.outline;
    return AnimatedSurfaceButton(label, size, base, hover, p.primary,
                                 filled ? p.on_primary : p.text, ImGui::GetStyle().FrameRounding);
}

inline bool OutlinedButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    const Palette& p = CurrentPalette();
    return AnimatedSurfaceButton(label, size, ImVec4(0, 0, 0, 0), p.surface_high,
                                 p.primary, p.primary, ImGui::GetStyle().FrameRounding, &p.outline);
}

inline bool TextButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    const Palette& p = CurrentPalette();
    return AnimatedSurfaceButton(label, size, ImVec4(0, 0, 0, 0), p.surface_high,
                                 p.primary, p.primary, ImGui::GetStyle().FrameRounding);
}

inline bool TextField(const char* id, const char* hint, char* buffer, size_t buffer_size,
                      const ImVec2& size = ImVec2(0, 0), ImGuiInputTextFlags flags = 0) {
    if (size.x > 0.0f) ImGui::SetNextItemWidth(size.x);
    if (size.y > 0.0f) {
        const float pad_y = (size.y - ImGui::GetTextLineHeight()) * 0.5f;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, pad_y > 0.0f ? pad_y : 0.0f));
    }
    const bool changed = ImGui::InputTextWithHint(id, hint, buffer, buffer_size, flags);
    if (size.y > 0.0f) ImGui::PopStyleVar();
    return changed;
}

inline bool NavItem(const char* glyph, const char* label, bool selected, const ImVec2& size = ImVec2(-1, 54)) {
    const Palette& p = CurrentPalette();
    const std::string fullLabel = std::string(glyph) + "   " + label;
    const ImVec4 base = selected ? p.primary : ImVec4(0, 0, 0, 0);
    const ImVec4 hover = selected ? Mix(p.primary, ImVec4(1, 1, 1, 1), 0.06f) : p.surface_high;
    return AnimatedSurfaceButton(fullLabel.c_str(), size, base, hover, p.primary,
                                 selected ? p.on_primary : p.text_muted, 18.0f);
}

inline bool Chip(const char* label, bool selected, const ImVec2& size = ImVec2(0, 36)) {
    const Palette& p = CurrentPalette();
    const ImVec4 base = selected ? p.primary : p.surface_high;
    const ImVec4 hover = selected ? Mix(p.primary, ImVec4(1, 1, 1, 1), 0.06f) : p.outline;
    return AnimatedSurfaceButton(label, size, base, hover, p.primary,
                                 selected ? p.on_primary : p.text, 18.0f);
}

inline bool Toggle(const char* label, bool* value) {
    if (!value) return false;
    const Palette& p = CurrentPalette();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 52.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float h = 28.0f, w = 48.0f;
    ImGui::InvisibleButton(label, ImVec2(w, h));
    const bool changed = ImGui::IsItemClicked();
    if (changed) *value = !*value;
    const ImGuiID id = ImGui::GetItemID();
    const float toggleT = Animate(id, *value ? 1.0f : 0.0f, 18.0f);
    const float hoverT = Animate(id ^ 0x62D9F62B, ImGui::IsItemHovered() ? 1.0f : 0.0f, 18.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 trackColor = Mix(p.surface_high, p.primary, toggleT);
    const ImU32 bg = ImGui::GetColorU32(Mix(trackColor, p.outline, hoverT * 0.18f));
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, h * 0.5f);
    const float r = 9.0f;
    const float cx = pos.x + 14.0f + toggleT * (w - 28.0f);
    const float knobR = r + hoverT * 0.7f;
    dl->AddCircleFilled(ImVec2(cx, pos.y + h * 0.5f), knobR,
                        ImGui::GetColorU32(Mix(p.text_muted, p.on_primary, toggleT)));
    return changed;
}

inline void AnimatedProgressBar(const char* label, float fraction, const ImVec2& size = ImVec2(0, 8)) {
    const ImGuiID id = ImGui::GetID(label);
    fraction = fraction < 0.0f ? 0.0f : (fraction > 1.0f ? 1.0f : fraction);
    const float value = Animate(id, fraction, 10.0f);
    const ImVec2 actual(size.x > 0.0f ? size.x : ImGui::GetContentRegionAvail().x,
                        size.y > 0.0f ? size.y : 8.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(label, actual);
    const Palette& p = CurrentPalette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float radius = actual.y * 0.5f;
    dl->AddRectFilled(pos, ImVec2(pos.x + actual.x, pos.y + actual.y), ImGui::GetColorU32(p.surface_high), radius);
    dl->AddRectFilled(pos, ImVec2(pos.x + actual.x * value, pos.y + actual.y), ImGui::GetColorU32(p.primary), radius);
}

inline bool BeginCard(const char* id, const ImVec2& size = ImVec2(0, 0), bool outlined = false) {
    const Palette& p = CurrentPalette();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, outlined ? p.surface : p.surface_container);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 20.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));
    // A zero-height child normally consumes the rest of its parent. Cards must
    // instead wrap their contents, including when they live in a scrolling pane.
    ImGuiChildFlags childFlags = ImGuiChildFlags_AlwaysUseWindowPadding;
    if (size.y == 0.0f) childFlags |= ImGuiChildFlags_AutoResizeY;
    return ImGui::BeginChild(id, size, childFlags,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

inline void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

inline void Eyebrow(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, CurrentPalette().text_muted);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

inline void Metric(const char* label, const char* value, const char* detail, const ImVec4& accent) {
    Eyebrow(label);
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, accent);
    ImGui::SetWindowFontScale(1.65f);
    ImGui::TextUnformatted(value);
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor();
    ImGui::Spacing();
    Eyebrow(detail);
}

} // namespace m3e

// Public spelling for applications that prefer the product name as their namespace.
namespace ExpressionUI = m3e;

