#pragma once

#include <imgui.h>
#include <rex/ui/style.h>

#include "agency_accent.h"

namespace crackdown {

// The Agency's HUD blue and the blues built around it.
inline constexpr ImVec4 kAgencyAccent = ImVec4(kAccentRed, kAccentGreen, kAccentBlue, 1.0f);
inline constexpr ImVec4 kAgencyAction = ImVec4(0.11f, 0.45f, 0.84f, 1.0f);
inline constexpr ImVec4 kAgencyLink = ImVec4(0.36f, 0.72f, 1.0f, 1.0f);
inline constexpr ImVec4 kAgencyDeepBlue = ImVec4(0.07f, 0.18f, 0.35f, 1.0f);
// Background of the overlays drawn over the game: the launcher's navy, slightly see-through.
inline constexpr ImVec4 kOverlayPanel = ImVec4(0.04f, 0.05f, 0.11f, 0.94f);

// The colours of the in-game overlays.
struct OverlayTheme {
  ImVec4 bg = ImVec4(0.027f, 0.039f, 0.086f, 1.0f);
  ImVec4 panel = ImVec4(0.055f, 0.082f, 0.165f, 1.0f);
  ImVec4 frame = ImVec4(0.090f, 0.129f, 0.247f, 1.0f);
  ImVec4 frame_hot = ImVec4(0.125f, 0.176f, 0.325f, 1.0f);
  ImVec4 frame_active = ImVec4(0.153f, 0.212f, 0.384f, 1.0f);
  ImVec4 popup = ImVec4(0.075f, 0.110f, 0.212f, 0.99f);
  ImVec4 accent = kAgencyAccent;
  ImVec4 accent_hot = Mix(kAgencyAccent, ImVec4(1, 1, 1, 1), 0.18f);
  ImVec4 action = kAgencyAction;
  ImVec4 action_hot = Mix(kAgencyAction, ImVec4(1, 1, 1, 1), 0.10f);
  ImVec4 action_active = Mix(kAgencyAction, ImVec4(0, 0, 0, 1), 0.22f);
  ImVec4 link = kAgencyLink;
  ImVec4 text = ImVec4(0.95f, 0.97f, 1.0f, 1.0f);
  ImVec4 dim = ImVec4(0.580f, 0.659f, 0.800f, 1.0f);
  ImVec4 border_row = ImVec4(46.0f / 255.0f, 59.0f / 255.0f, 84.0f / 255.0f, 1.0f);
  ImVec4 border_panel = ImVec4(58.0f / 255.0f, 74.0f / 255.0f, 102.0f / 255.0f, 1.0f);

  static ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
  }
};

namespace overlay_theme_detail {

inline rex::ui::Color C(const ImVec4& v, float alpha) { return rex::ui::Color::FromRGBA(v.x, v.y, v.z, alpha); }
inline rex::ui::Color C(const ImVec4& v) { return C(v, v.w); }

}  // namespace overlay_theme_detail

// The SDK style the in-game overlays draw with, in the launcher's colours. The SDK applies a changed palette to ImGui
// on its next frame; the launcher saves and restores ImGui's style around its own theme, so neither leaks into the
// other. Success, warning, error and the gamerscore gold keep their meaning.
inline rex::ui::Style CrackdownOverlayStyle(rex::ui::Style style, const OverlayTheme& t = {}) {
  using overlay_theme_detail::C;
  rex::ui::Palette& p = style.palette;
  p.accent = C(t.action);
  p.accent_hovered = C(t.action_hot);
  p.accent_active = C(t.action_active);
  p.panel = C(kOverlayPanel, 1.0f);
  p.panel_popup = C(t.popup);
  p.text = C(t.text);
  p.text_muted = C(t.dim, 0.75f);
  p.text_disabled = C(t.dim);
  p.border = C(t.accent, 0.55f);

  rex::ui::ControlPalette& c = p.controls;
  c.frame = C(t.frame);
  c.frame_hovered = C(t.frame_hot);
  c.frame_active = C(t.frame_active);
  c.title = C(t.panel);
  c.title_collapsed = C(t.panel);
  c.title_active = C(kAgencyDeepBlue);
  c.menu_bar = C(t.panel);
  c.scrollbar = C(t.bg, 0.40f);
  c.scrollbar_grab = C(t.frame_hot);
  c.scrollbar_grab_hovered = C(t.frame_active);
  c.scrollbar_grab_active = C(t.action);
  c.check_mark = C(t.link);
  c.slider_grab = C(t.link);
  c.slider_grab_active = C(t.action_hot);
  c.header = C(t.frame);
  c.header_hovered = C(t.frame_hot);
  c.header_active = C(t.frame_active);
  c.separator = C(t.border_row);
  c.separator_hovered = C(t.link);
  c.separator_active = C(t.action);
  c.tab = C(t.frame);
  c.tab_hovered = C(t.frame_hot);
  c.tab_active = C(t.action);
  c.tab_unfocused = C(t.panel);
  c.tab_unfocused_active = C(t.frame);
  c.plot_lines_hovered = C(t.accent_hot);
  c.plot_histogram = C(t.accent);
  c.plot_histogram_hovered = C(t.accent_hot);
  c.selection = C(t.accent, 0.35f);
  c.table_header = C(t.frame);
  c.table_border_strong = C(t.border_panel);
  c.table_border_light = C(t.border_row);
  c.text_link = C(t.link);
  c.nav_cursor = C(t.link);

  rex::ui::AchievementsStyle& a = style.achievements;
  a.unlocked_title = C(kAgencyLink);
  a.unlocked_desc = rex::ui::Color::FromRGBA(0.72f, 0.80f, 0.92f, 1.0f);
  a.row_unlocked_bg = C(kAgencyDeepBlue, 0.55f);
  a.header_text = C(t.dim);
  a.progress_bar = C(t.accent);
  return style;
}

}  // namespace crackdown
