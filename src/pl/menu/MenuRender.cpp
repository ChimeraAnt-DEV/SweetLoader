/**
 * @file MenuRender.cpp
 * @brief The in-game Mod Menu layout (see MenuRender.hpp).
 *
 * <p>Screen-level port of the UI pack's `imgui/src/CaramelMenu.cpp`. The pack's panel geometry,
 * header, tab bar, card grid and HUD-layout editor are kept; the "Example" module is replaced by the
 * real module catalogue and the settings panel is driven by the module's own config rows. Where the
 * pack draws a stand-in HUD ("144 FPS", "X: 128  Y: 64") this draws nothing, because the launcher
 * already has HUD elements and inventing numbers here would be the same dishonesty the FPS readout
 * was fixed for.
 */

#include "pl/menu/MenuRender.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "imgui.h"

namespace pl::menu {
namespace {

using ui::Icon;
using ui::Tone;

const ImVec2 kSize(1040, 580);

ImDrawList *DL() { return ImGui::GetWindowDrawList(); }
void At(ImVec2 o, float x, float y) { ImGui::SetCursorScreenPos({o.x + x, o.y + y}); }

void Txt(ImVec2 o, float x, float y, const char *t, bool strong = true) {
  ui::TextAt({o.x + x, o.y + y}, strong ? theme::GetFonts().bodyMedium : theme::GetFonts().body,
             strong ? theme::colour::Text() : theme::colour::Text2(), t);
}
void Title(ImVec2 o, float x, float y, const char *t) {
  ui::TextAt({o.x + x, o.y + y}, theme::GetFonts().title, theme::colour::Text(), t);
}
void Rule(ImVec2 a, float x0, float x1, float y) { ui::Hairline(a.x + x0, a.x + x1, a.y + y); }

const ImU32 kSwatches[] = {IM_COL32(255, 255, 255, 255), theme::colour::Caramel(),
                           theme::colour::Blue(),       theme::colour::Green(),
                           theme::colour::Red(),        IM_COL32(150, 110, 255, 255)};

/// A stable ImGui id from a module key + a suffix, so two modules' widgets never collide.
std::string Keyed(const std::string &stableKey, const char *suffix) {
  return stableKey + "##" + suffix;
}

// ---- header -----------------------------------------------------------------------------------
void Header(ImVec2 o, MenuState &s, const MenuActions &actions) {
  float x = o.x + 18;
  for (const char *c = "CARAMEL CLIENT"; *c != '\0'; ++c) {
    const char ch[2] = {*c, '\0'};
    ui::TextAt({x, o.y + 31}, theme::GetFonts().display, theme::colour::Text(), ch);
    ImGui::PushFont(theme::GetFonts().display);
    x += ImGui::CalcTextSize(ch).x + 1.6f;
    ImGui::PopFont();
  }
  static const char *labels[] = {"MODS", "REPLAY", "COSMETICS", "VC", "SETTINGS"};
  static const Icon icons[] = {Icon::Puzzle, Icon::Replay, Icon::Cube, Icon::Mic, Icon::Gear};
  constexpr int kReplayTab = static_cast<int>(MenuTab::Replay);
  At(o, kSize.x * 0.5f - 280 + 40, 14);
  int tab = static_cast<int>(s.tab);
  if (ui::TabBar("tabs", labels, icons, 5, &tab, 112, kReplayTab)) {
    if (tab == kReplayTab) {
      // The replay engine is unfinished; the tab stays reachable only as a notice.
      s.toastTimer = 3.0f;
      s.toast = "The replay engine is being finished so you cannot enter here yet";
    } else {
      s.tab = static_cast<MenuTab>(tab);
    }
  }
  At(o, kSize.x - 52, 16);
  static const Icon closeIcon = Icon::Close;
  if (ui::GlassButton("close", nullptr, {34, 32}, false, false, &closeIcon) && actions.onClose)
    actions.onClose();
  Rule(o, 18, kSize.x - 18, 62);
}

// ---- Mods -------------------------------------------------------------------------------------
/**
 * Applies a module toggle, asking for the one-time server-risk confirmation first when needed.
 *
 * <p>A server-decided module is not unavailable: it may run, but the server arbitrates the outcome
 * and automating it can break server rules. Refusing the toggle hid the module; this shows the
 * warning once and lets the player choose.
 */
void ApplyModuleToggle(MenuState &s, MenuModuleRow &m, bool enabled,
                       const MenuActions &actions) {
  if (enabled && !m.riskWarning.empty() && !m.riskAccepted) {
    s.riskWarningOpen = true;
    s.riskWarningModule = m.stableKey;
    s.riskWarningText = m.riskWarning;
    return;
  }
  m.enabled = enabled;
  if (actions.onToggleModule) actions.onToggleModule(m.stableKey, enabled);
}

void RiskWarningModal(ImVec2 o, ImVec2 display, MenuState &s, const MenuActions &actions) {
  if (!s.riskWarningOpen) return;
  DL()->AddRectFilled({0, 0}, display, IM_COL32(3, 7, 20, 180));
  const ImVec2 a{o.x + (kSize.x - 520) * 0.5f, o.y + 100};
  const ImVec2 b{a.x + 520, a.y + 300};
  ui::Glass(a, b, 20, true, IM_COL32(120, 150, 255, 18));
  ui::TextAt({a.x + 28, a.y + 44}, theme::GetFonts().title, theme::colour::Text(),
             "USE AT YOUR OWN RISK");
  ui::TextAt({a.x + 28, a.y + 92}, theme::GetFonts().body, theme::colour::Text2(),
             s.riskWarningText.c_str());
  ui::TextAt({a.x + 28, a.y + 164}, theme::GetFonts().body, theme::colour::Text3(),
             "This warning is shown once. Server bans and account actions are your own "
             "responsibility.");
  ImGui::SetCursorScreenPos({a.x + 28, a.y + 222});
  if (ui::GlassButton("risk_cancel", "CANCEL", {200, 42}, false, false, nullptr)) {
    s.riskWarningOpen = false;
  }
  ImGui::SetCursorScreenPos({b.x - 28 - 220, a.y + 222});
  if (ui::PrimaryButton("risk_accept", "ENABLE ANYWAY", {220, 42}, ui::Tone::Red)) {
    for (MenuModuleRow &m : s.modules) {
      if (m.stableKey != s.riskWarningModule) continue;
      m.riskAccepted = true;
      m.enabled = true;
      if (actions.onAcceptRisk) actions.onAcceptRisk(m.stableKey);
      if (actions.onToggleModule) actions.onToggleModule(m.stableKey, true);
      break;
    }
    s.riskWarningOpen = false;
  }
}

void ModuleSettingsPanel(ImVec2 o, ImVec2 display, MenuState &s, const MenuActions &actions) {
  DL()->AddRectFilled({0, 0}, display, IM_COL32(3, 7, 20, 150));
  const ImVec2 a{o.x + (kSize.x - 520) * 0.5f, o.y - 20};
  const ImVec2 b{a.x + 520, a.y + 620};
  ui::Glass(a, b, 20, true, IM_COL32(120, 150, 255, 18));
  auto at = [&](float x, float y) { ImGui::SetCursorScreenPos({a.x + x, a.y + y}); };

  if (s.settingsModule < 0 || s.settingsModule >= static_cast<int>(s.modules.size())) {
    s.moduleSettingsOpen = false;
    return;
  }
  MenuModuleRow &m = s.modules[static_cast<std::size_t>(s.settingsModule)];
  const bool unavailable = !m.unavailableReason.empty();

  static const Icon leftIcon = Icon::Left;
  at(18, 16);
  if (ui::GlassButton("back", nullptr, {34, 34}, false, false, &leftIcon)) s.moduleSettingsOpen = false;
  ui::TextAt({a.x + 68, a.y + 33}, theme::GetFonts().title, theme::colour::Text(), m.name.c_str());
  at(520 - 66, 22);
  bool enabled = m.enabled;
  if (ui::Toggle("mod_on_settings", &enabled) && !unavailable) {
    ApplyModuleToggle(s, m, enabled, actions);
  }
  Rule(a, 18, 520 - 18, 64);

  float y = 90;
  if (unavailable) {
    at(28, y);
    ui::StatusLabel(m.unavailableReason.c_str(), theme::colour::Orange());
    y += 34;
  }
  if (!m.description.empty()) {
    ui::TextAt({a.x + 28, a.y + y}, theme::GetFonts().body, theme::colour::Text2(),
               m.description.c_str());
    y += 30;
  }

  ui::TextAt({a.x + 28, a.y + y}, theme::GetFonts().bodyMedium, theme::colour::Text2(), "Options");
  y += 36;

  if (m.configs.empty()) {
    ui::TextAt({a.x + 28, a.y + y}, theme::GetFonts().body, theme::colour::Text3(),
               "This module has no options.");
  }

  ImGui::PushItemWidth(464);
  for (std::size_t i = 0; i < m.configs.size(); ++i) {
    MenuConfigRow &cfg = m.configs[i];
    if (y > 520) break; // keep the panel from overflowing; the pack's fixed layout has no scroll
    ui::TextAt({a.x + 28, a.y + y}, theme::GetFonts().bodyMedium, theme::colour::Text(),
               cfg.label.c_str());
    at(28, y + 18);
    const std::string id = Keyed(cfg.key, "cfg");
    if (cfg.kind == MenuConfigKind::Toggle) {
      bool v = cfg.floatValue > 0.5f;
      if (ui::Toggle(id.c_str(), &v) && actions.onSetConfig) {
        cfg.floatValue = v ? 1.0f : 0.0f;
        actions.onSetConfig(m.stableKey, cfg.key, v ? "true" : "false");
      }
    } else if (cfg.kind == MenuConfigKind::Slider) {
      float v = cfg.floatValue;
      if (ui::Slider(id.c_str(), &v, cfg.floatMin, cfg.floatMax) && actions.onSetConfig) {
        cfg.floatValue = v;
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.3f", v);
        actions.onSetConfig(m.stableKey, cfg.key, buf);
      }
    } else {
      // A colour, a keybind or a text field has no in-game editor yet. It is shown with its value
      // rather than dropped, so the player is not told a module has no options it does have.
      ui::TextAt({a.x + 28, a.y + y + 18}, theme::GetFonts().body, theme::colour::Text3(),
                 cfg.value.empty() ? "Edit in the launcher" : cfg.value.c_str());
    }
    y += 58;
  }
  ImGui::PopItemWidth();

  Rule(a, 18, 520 - 18, b.y - 70);
  // There is no default plumbed across the bridge (the row carries the current value only), so a
  // "Reset defaults" button could only write each key back with the value it already had. The
  // defaults live in the launcher, so the panel says that instead of offering a dead control.
  ui::TextAt({a.x + 24, a.y + 620 - 54 + 13}, theme::GetFonts().body, theme::colour::Text3(),
             "Defaults live in the launcher");
  at(520 - 164, 620 - 54);
  if (ui::PrimaryButton("done", "Done", {140, 36}, Tone::Green)) s.moduleSettingsOpen = false;
}

// ---- Last world -------------------------------------------------------------------------------
namespace {

/// Shortens {@code text} with an ellipsis so it fits {@code maxWidth} in {@code font}.
std::string FitText(const std::string &text, ImFont *font, float maxWidth) {
  ImFont *face = font != nullptr ? font : ImGui::GetFont();
  if (face == nullptr) return text;
  auto width = [&](const std::string &t) {
    return face->CalcTextSizeA(face->FontSize, 100000.0f, 0.0f, t.c_str()).x;
  };
  if (width(text) <= maxWidth) return text;
  std::string t = text;
  while (!t.empty() && width(t + "...") > maxWidth) {
    t.pop_back();
    while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80) t.pop_back();
  }
  return t + "...";
}

/// The card in the Mods tab's right column: the world the player last had open, its picture and how
/// long they have played. The launcher reads these from the instance's folders.
void DrawLastWorld(ImVec2 o, const MenuState &s) {
  const float gridRight = o.x + 250 + 2 * 214 + 12 + 22 + 6;
  const ImVec2 a{gridRight + 14, o.y + 124};
  const ImVec2 b{o.x + kSize.x - 18, o.y + kSize.y - 18};
  if (b.x - a.x < 120) return; // no room on a very narrow layout
  ui::Glass(a, b, 16, false);
  ui::TextAt({a.x + 16, a.y + 20}, theme::GetFonts().bodyMedium, theme::colour::Text2(), "LAST WORLD");

  const LastWorldCard &w = s.lastWorld;
  if (!w.has) {
    ui::TextAt({(a.x + b.x) * 0.5f, a.y + 92}, theme::GetFonts().body, theme::colour::Text3(),
               "No world played yet", true);
    return;
  }
  const float inner = b.x - a.x - 32;
  const ImVec2 pa{a.x + 16, a.y + 44};
  const ImVec2 pb{pa.x + inner, pa.y + inner * 9.0f / 16.0f};
  if (w.texture != 0) {
    DL()->AddImageRounded(static_cast<ImTextureID>(w.texture), pa, pb, ImVec2(0, 0), ImVec2(1, 1),
                          IM_COL32_WHITE, 12.0f);
  } else {
    DL()->AddRectFilled(pa, pb, IM_COL32(255, 255, 255, 14), 12.0f);
    ui::DrawIcon(Icon::Puzzle, {(pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f}, 26,
                 theme::colour::Text3());
  }
  DL()->AddRect(pa, pb, IM_COL32(255, 255, 255, 40), 12.0f, 0, 1.0f);
  ImFont *title = theme::GetFonts().title;
  const std::string name = FitText(w.name, title, inner);
  ui::TextAt({a.x + 16, pb.y + 14}, title, theme::colour::Text(), name.c_str());
  ImFont *body = theme::GetFonts().body;
  const std::string l1 = FitText(w.line1, body, inner);
  const std::string l2 = FitText(w.line2, body, inner);
  ui::TextAt({a.x + 16, pb.y + 44}, body, theme::colour::Text2(), l1.c_str());
  ui::TextAt({a.x + 16, pb.y + 66}, body, theme::colour::Text2(), l2.c_str());
}

} // namespace

void ModsTab(ImVec2 o, MenuState &s, const MenuActions &actions) {
  static const char *profiles[] = {"Default", "PvP", "Survival"};
  Txt(o, 18, 86, "Profiles", false);
  for (int i = 0; i < 3; ++i) {
    const ImVec2 a{o.x + 18, o.y + 104 + i * 42};
    At(o, 18, 104 + i * 42);
    char id[16];
    std::snprintf(id, sizeof id, "prof%d", i);
    if (ui::GlassButton(id, nullptr, {200, 36}, false, s.profile == i)) s.profile = i;
    ui::TextAt({a.x + 14, a.y + 18}, theme::GetFonts().bodyMedium,
               s.profile == i ? theme::colour::Text() : theme::colour::Text2(), profiles[i]);
    ui::DrawIcon(Icon::Dots, {a.x + 180, a.y + 18}, 14, theme::colour::Text3());
  }
  DL()->AddLine({o.x + 232, o.y + 78}, {o.x + 232, o.y + kSize.y - 24},
                IM_COL32(255, 255, 255, 20));

  // The chips are the groups the catalogue actually carries. The old fixed set ("New", "HUD",
  // "Server", "Mechanic") matched no group name, so selecting one filtered nothing at all.
  std::vector<std::string> groups;
  for (const MenuModuleRow &m : s.modules) {
    if (m.groupName.empty()) continue;
    if (std::find(groups.begin(), groups.end(), m.groupName) != groups.end()) continue;
    if (groups.size() >= 4) break;
    groups.push_back(m.groupName);
  }
  At(o, 256, 78);
  const bool allSelected = s.group.empty();
  if (ui::Chip("All", allSelected)) s.group.clear();
  ImGui::SameLine(0, 6);
  for (const std::string &g : groups) {
    std::string label = g.substr(0, g.find(' '));
    if (label.size() > 9) label.resize(9);
    if (ui::Chip(label.c_str(), s.group == g)) s.group = (s.group == g) ? std::string() : g;
    ImGui::SameLine(0, 6);
  }
  At(o, kSize.x - 18 - 230, 74);
  ui::SearchField("##search", s.search, sizeof s.search, 230, "Search modules");
  At(o, kSize.x - 18 - 230 - 92, 74);
  if (ui::GlassButton("favonly", "Favs", {80, 36}, false, s.favoritesOnly)) {
    s.favoritesOnly = !s.favoritesOnly;
  }
  At(o, kSize.x - 18 - 230 - 92 - 96, 74);
  if (ui::GlassButton("availonly", "Ready only", {84, 36}, false, s.availableOnly)) {
    s.availableOnly = !s.availableOnly;
  }

  const std::vector<int> rows = VisibleModuleIndices(
      s.modules, MenuFilter{std::string(s.search), s.favoritesOnly, s.group, s.availableOnly});

  DrawLastWorld(o, s); // the right-hand column: the space the grid never used

  if (rows.empty()) {
    const char *msg = s.modules.empty()
                          ? (s.emptyReason.empty() ? "No modules available" : s.emptyReason.c_str())
                          : "No modules match the search";
    ui::TextAt({o.x + 256 + 214 * 0.5f, o.y + 300}, theme::GetFonts().title,
               theme::colour::Text2(), msg, true);
  } else {
    // A two-column card grid, the pack's card geometry (214x158, 12px gutter), inside a scrolling
    // child. The grid used to stop at the panel's bottom edge and drop every module past the first
    // six, so most of the catalogue could not be reached at all. The scrollbar is wide enough for a
    // finger, and the child also scrolls with the wheel and with controller navigation.
    const float cardW = 214, cardH = 158, gutter = 12, scrollbar = 22;
    const ImVec2 gridPos{o.x + 250, o.y + 124};
    const ImVec2 gridSize{2 * cardW + gutter + scrollbar + 6, kSize.y - 124 - 18};
    ImGui::SetCursorScreenPos(gridPos);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, scrollbar);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(255, 255, 255, 10));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, theme::colour::Blue());
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, theme::colour::BlueLight());
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, theme::colour::BlueLight());
    ImGui::BeginChild("##modgrid", gridSize, false, ImGuiWindowFlags_NoBackground);
    const float scrollY = ImGui::GetScrollY();
    const float clipTop = gridPos.y, clipBottom = gridPos.y + gridSize.y;
    for (std::size_t n = 0; n < rows.size(); ++n) {
      const int col = static_cast<int>(n) % 2;
      const int line = static_cast<int>(n) / 2;
      const ImVec2 a{gridPos.x + col * (cardW + gutter), gridPos.y + line * (cardH + gutter) - scrollY};
      const ImVec2 b{a.x + cardW, a.y + cardH};
      if (b.y < clipTop - 4 || a.y > clipBottom + 4) continue; // off screen: no work, no widgets
      MenuModuleRow &m = s.modules[static_cast<std::size_t>(rows[n])];
      const bool unavailable = !m.unavailableReason.empty();

      ui::Glass(a, b, 16, true);
      const ImVec2 ic{(a.x + b.x) * 0.5f, a.y + 42};
      DL()->AddRectFilled({ic.x - 26, ic.y - 26}, {ic.x + 26, ic.y + 26}, IM_COL32(74, 120, 255, 46),
                          14);
      DL()->AddRect({ic.x - 26, ic.y - 26}, {ic.x + 26, ic.y + 26}, IM_COL32(74, 120, 255, 140), 14);
      ui::DrawIcon(Icon::Puzzle, ic, 26, IM_COL32(140, 175, 255, 255));

      ui::TextAt({ic.x, a.y + 88}, theme::GetFonts().title, theme::colour::Text(), m.name.c_str(), true);
      if (unavailable) {
        ui::TextAt({ic.x, a.y + 106}, theme::GetFonts().body, theme::colour::Orange(), "Unavailable",
                   true);
      }

      char openId[64], favId[64], toggleId[64];
      std::snprintf(openId, sizeof openId, "open_%d", rows[n]);
      std::snprintf(favId, sizeof favId, "fav_%d", rows[n]);
      std::snprintf(toggleId, sizeof toggleId, "mod_on_%d", rows[n]);

      static const Icon slidersIcon = Icon::Sliders;
      ImGui::SetCursorScreenPos({a.x + 14, a.y + 110});
      if (ui::GlassButton(openId, "OPTIONS", {cardW - 28 - 52, 32}, false, false, &slidersIcon)) {
        s.settingsModule = rows[n];
        s.moduleSettingsOpen = true;
      }
      ImGui::SetCursorScreenPos({b.x - 14 - 40, a.y + 115});
      bool enabled = m.enabled;
      if (ui::Toggle(toggleId, &enabled) && !unavailable) {
        ApplyModuleToggle(s, m, enabled, actions);
      }
      static const Icon starIcon = Icon::Star;
      ImGui::SetCursorScreenPos({b.x - 30, a.y + 6});
      if (ui::GlassButton(favId, nullptr, {24, 24}, false, m.favorite, &starIcon)) {
        if (actions.onToggleFavorite) actions.onToggleFavorite(m.stableKey);
      }
      if (unavailable) DL()->AddRectFilled(a, b, IM_COL32(4, 9, 28, 90), 16);
    }
    // Tell ImGui how tall the content is, so the scroll range covers every row.
    const int lineCount = (static_cast<int>(rows.size()) + 1) / 2;
    ImGui::SetCursorScreenPos({gridPos.x, gridPos.y + lineCount * (cardH + gutter) - scrollY});
    ImGui::Dummy(ImVec2(1, 1));
    ImGui::EndChild();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
  }

  if (s.moduleSettingsOpen) ModuleSettingsPanel(o, ImVec2(kSize), s, actions);
}

// ---- Replay -----------------------------------------------------------------------------------
void ReplayTab(ImVec2 o, MenuState &s) {
  const ImVec2 l{o.x + 28, o.y + 84};
  const float lw = 600;
  ui::Glass(l, {l.x + lw, o.y + kSize.y - 28}, 16, false);
  const ImVec2 r{l.x + lw + 24, l.y};
  ui::Glass(r, {o.x + kSize.x - 28, o.y + kSize.y - 28}, 16, false);
  Title(l, 22, 30, "Recordings");
  ImGui::SetCursorScreenPos({l.x + lw - 178, l.y + 14});
  ui::PrimaryButton("rec", "Start recording", {160, 32}, Tone::Red);
  ui::TextAt({l.x + 22, l.y + 120}, theme::GetFonts().body, theme::colour::Text2(),
             "Recordings appear here once capture is wired to the engine.");
  const float rw = o.x + kSize.x - 28 - r.x - 44;
  Title(r, 22, 30, "Recording");
  ui::TextAt({r.x + 22, r.y + 76}, theme::GetFonts().body, theme::colour::Text(),
             "Record automatically");
  ImGui::SetCursorScreenPos({r.x + 22 + rw - 40, r.y + 65});
  ui::Toggle("auto", &s.autoRecord);
  ui::TextAt({r.x + 22, r.y + 126}, theme::GetFonts().body, theme::colour::Text(), "Buffer length");
  ImGui::SetCursorScreenPos({r.x + 22, r.y + 142});
  ImGui::PushItemWidth(rw);
  ui::Slider("buf", &s.buffer, 0, 1);
  ImGui::PopItemWidth();
  ui::TextAt({r.x + 22, r.y + 204}, theme::GetFonts().body, theme::colour::Text(), "Quality");
  ImGui::SetCursorScreenPos({r.x + 22 + rw - 150, r.y + 186});
  static const char *q[] = {"Low", "High", "Ultra"};
  ui::Dropdown("q", q, 3, &s.quality, 150);
  ui::TextAt({r.x + 22, r.y + 254}, theme::GetFonts().body, theme::colour::Text(), "Hotkey");
  ImGui::SetCursorScreenPos({r.x + 22 + rw - 150, r.y + 236});
  ImGui::SetNextItemWidth(150);
  ImGui::InputText("##rk", s.replayKey, sizeof s.replayKey);
}

// ---- Cosmetics --------------------------------------------------------------------------------
void StudioTab(ImVec2 o, MenuState &s) {
  const ImVec2 l{o.x + 28, o.y + 84};
  ui::Glass(l, {l.x + 300, o.y + kSize.y - 28}, 16, false);
  DL()->AddRectFilled({l.x + 22, l.y + 22}, {l.x + 278, l.y + 316}, IM_COL32(255, 255, 255, 240),
                      20.f);
  const char *msg = "The 3D skin preview renders here";
  ImGui::PushFont(theme::GetFonts().title);
  const ImVec2 ts = ImGui::CalcTextSize(msg, nullptr, false, 180);
  ImGui::PopFont();
  DL()->AddText(theme::GetFonts().title, theme::GetFonts().title->FontSize,
                {l.x + 150 - ts.x * 0.5f, l.y + 169 - ts.y * 0.5f}, IM_COL32(28, 40, 84, 255), msg,
                nullptr, 180);
  Txt(l, 22, 348, "Rotation");
  ImGui::SetCursorScreenPos({l.x + 22, l.y + 364});
  ImGui::PushItemWidth(256);
  ui::Slider("rot", &s.range, 0, 1);
  ImGui::PopItemWidth();
  static const Icon swapIcon = Icon::Swap;
  ImGui::SetCursorScreenPos({l.x + 22, l.y + 400});
  ui::GlassButton("rview", "Reset view", {256, 36}, false, false, &swapIcon);

  const float gx = l.x + 324;
  ImGui::SetCursorScreenPos({gx, l.y});
  static const char *cats[] = {"All", "Capes", "Wings", "Hats"};
  for (int i = 0; i < 4; ++i) {
    if (ui::Chip(cats[i], s.category == i)) s.category = i;
    ImGui::SameLine(0, 6);
  }
  ImVec2 e{gx, l.y + 372};
  ui::Glass(e, {o.x + kSize.x - 28, o.y + kSize.y - 28}, 16, false);
  ui::TextAt({e.x + 18, e.y + 24}, theme::GetFonts().bodyMedium, theme::colour::Text(),
             "Equip cosmetics from the launcher; the studio preview is launcher-side.");
  ImGui::SetCursorScreenPos({o.x + kSize.x - 28 - 164, e.y + 12});
  ui::PrimaryButton("equip", "Open launcher", {136, 34}, Tone::Green);
}

// ---- Voice ------------------------------------------------------------------------------------
void VoiceTab(ImVec2 o, MenuState &s) {
  const float cw = (kSize.x - 84) * 0.5f;
  const ImVec2 l{o.x + 28, o.y + 84}, r{l.x + cw + 28, l.y};
  ui::Glass(l, {l.x + cw, o.y + kSize.y - 28}, 16, false);
  ui::Glass(r, {r.x + cw, o.y + kSize.y - 28}, 16, false);
  const float iw = cw - 44;
  Title(l, 22, 30, "Devices");
  static const char *in[] = {"Default microphone", "USB microphone"};
  static const char *out[] = {"Default speakers", "Headphones"};
  ui::TextAt({l.x + 22, l.y + 76}, theme::GetFonts().body, theme::colour::Text(), "Input device");
  ImGui::SetCursorScreenPos({l.x + 22 + iw - 230, l.y + 58});
  ui::Dropdown("in", in, 2, &s.inDevice, 230);
  ui::TextAt({l.x + 22, l.y + 126}, theme::GetFonts().body, theme::colour::Text(), "Output device");
  ImGui::SetCursorScreenPos({l.x + 22 + iw - 230, l.y + 108});
  ui::Dropdown("out", out, 2, &s.outDevice, 230);
  ui::TextAt({l.x + 22, l.y + 184}, theme::GetFonts().body, theme::colour::Text(),
             "Microphone volume");
  ImGui::SetCursorScreenPos({l.x + 22, l.y + 200});
  ImGui::PushItemWidth(iw);
  ui::Slider("mic", &s.micVol, 0, 1);
  ui::TextAt({l.x + 22, l.y + 256}, theme::GetFonts().body, theme::colour::Text(), "Output volume");
  ImGui::SetCursorScreenPos({l.x + 22, l.y + 272});
  ui::Slider("vol", &s.outVol, 0, 1);
  ImGui::PopItemWidth();
  Title(r, 22, 30, "Voice chat");
  struct Row {
    const char *t;
    const char *d;
    bool *v;
  } rows[] = {{"Push to talk", "Hold a key to speak", &s.ptt},
              {"Noise suppression", "Filter background sound", &s.noiseSuppression},
              {"Proximity chat", "Hear players near you", &s.proximity}};
  for (int i = 0; i < 3; ++i) {
    ui::TextAt({r.x + 22, r.y + 76 + i * 52}, theme::GetFonts().body, theme::colour::Text(),
               rows[i].t);
    ui::TextAt({r.x + 22, r.y + 94 + i * 52}, theme::GetFonts().body, theme::colour::Text2(),
               rows[i].d);
    ImGui::SetCursorScreenPos({r.x + 22 + iw - 40, r.y + 65 + i * 52});
    char id[8];
    std::snprintf(id, sizeof id, "v%d", i);
    ui::Toggle(id, rows[i].v);
  }
  ui::TextAt({r.x + 22, r.y + 246}, theme::GetFonts().body, theme::colour::Text(),
             "Push to talk key");
  ImGui::SetCursorScreenPos({r.x + 22 + iw - 150, r.y + 228});
  ImGui::SetNextItemWidth(150);
  ImGui::InputText("##ptk", s.pttKey, sizeof s.pttKey);
  ui::TextAt({r.x + 22, r.y + 296}, theme::GetFonts().body, theme::colour::Text(),
             "Proximity range");
  ImGui::SetCursorScreenPos({r.x + 22, r.y + 312});
  ImGui::PushItemWidth(iw);
  ui::Slider("range", &s.range, 0, 1);
  ImGui::PopItemWidth();
  static const Icon micIcon = Icon::Mic, closeIcon = Icon::Close;
  ImGui::SetCursorScreenPos({r.x + 22, r.y + 366});
  ui::GlassButton("mute", "Mute", {150, 36}, false, false, &micIcon);
  ImGui::SetCursorScreenPos({r.x + 182, r.y + 366});
  ui::GlassButton("deaf", "Deafen", {150, 36}, true, false, &closeIcon);
}

// ---- Settings ---------------------------------------------------------------------------------
// Every control on this tab used to be dead: the toggles, sliders and swatches wrote into a
// MenuState field that nothing else read, and none of it was saved. They are replaced by settings
// that act: an accent colour, a panel colour, a glass option and the text contrast, all applied to
// the menu immediately and saved by the launcher, plus the entry to the HUD layout editor.
void SettingsTab(ImVec2 o, MenuState &, const MenuActions &actions) {
  theme::Appearance &ap = theme::GetAppearance();
  const float cw = (kSize.x - 84) * 0.5f;
  const ImVec2 l{o.x + 28, o.y + 84}, r{l.x + cw + 28, l.y};
  ui::Glass(l, {l.x + cw, o.y + kSize.y - 28}, 16, false);
  ui::Glass(r, {r.x + cw, o.y + kSize.y - 28}, 16, false);
  const ImFont *body = theme::GetFonts().body;
  bool changed = false;

  Title(l, 22, 30, "Appearance");

  // Accent presets. A custom colour from the maker simply selects nothing here.
  static const std::uint32_t kPresets[] = {0xF5A742, 0x4A78FF, 0x2FD36B, 0xFF5468, 0x966EFF, 0xFFFFFF};
  ImU32 presetColours[6];
  int selectedPreset = -1;
  for (int i = 0; i < 6; ++i) {
    presetColours[i] = IM_COL32((kPresets[i] >> 16) & 255, (kPresets[i] >> 8) & 255, kPresets[i] & 255, 255);
    if (kPresets[i] == ap.accentRgb) selectedPreset = i;
  }
  ui::TextAt({l.x + 22, l.y + 76}, const_cast<ImFont *>(body), theme::colour::Text(), "Accent colour");
  ImGui::SetCursorScreenPos({l.x + cw - 22 - 6 * 32, l.y + 64});
  if (ui::ColorSwatches("ac", presetColours, 6, &selectedPreset) && selectedPreset >= 0) {
    ap.accentRgb = kPresets[selectedPreset];
    changed = true;
  }

  ui::TextAt({l.x + 22, l.y + 128}, const_cast<ImFont *>(body), theme::colour::Text(), "Glassmorphism");
  ImGui::SetCursorScreenPos({l.x + cw - 62, l.y + 117});
  if (ui::Toggle("glass_on", &ap.glassOn)) changed = true;

  ui::TextAt({l.x + 22, l.y + 172}, const_cast<ImFont *>(body),
             ap.glassOn ? theme::colour::Text() : theme::colour::Text3(), "Glass intensity");
  ImGui::SetCursorScreenPos({l.x + 22, l.y + 192});
  ImGui::PushItemWidth(cw - 44);
  float glass = static_cast<float>(ap.glassPercent) / 100.0f;
  if (ui::Slider("glass_amt", &glass, 0.0f, 1.0f) && ap.glassOn) {
    ap.glassPercent = static_cast<int>(glass * 100.0f + 0.5f);
    changed = true;
  }
  ImGui::PopItemWidth();

  ui::TextAt({l.x + 22, l.y + 244}, const_cast<ImFont *>(body), theme::colour::Text(), "Text contrast");
  ImGui::SetCursorScreenPos({l.x + cw - 22 - 3 * 78 - 8, l.y + 232});
  static const char *kModes[] = {"Auto", "Light", "Dark"};
  if (ui::Segmented("tmode", kModes, 3, &ap.textMode, 78)) changed = true;

  ImGui::SetCursorScreenPos({l.x + 22, l.y + 316});
  if (ui::PrimaryButton("hud_edit", "Edit HUD layout", {cw - 44, 40}, Tone::Green) && actions.onEditHud) {
    actions.onEditHud();
  }
  ImGui::SetCursorScreenPos({l.x + 22, l.y + 372});
  if (ui::GlassButton("ap_reset", "Reset appearance", {cw - 44, 36}, true)) {
    ap = theme::Appearance{};
    changed = true;
  }

  // ---- Colour maker -------------------------------------------------------------------------
  Title(r, 22, 30, "Colour maker");
  static int target = 0; // 0 accent, 1 panel
  static const char *kTargets[] = {"Accent", "Panel"};
  ImGui::SetCursorScreenPos({r.x + 22, r.y + 70});
  ui::Segmented("ctarget", kTargets, 2, &target, 110);

  std::uint32_t &rgb = target == 0 ? ap.accentRgb : ap.panelRgb;
  static float h = 0.0f, sat = 0.0f, val = 0.0f;
  static std::uint32_t lastRgb = 0xFFFFFFFFu;
  static int lastTarget = -1;
  if (rgb != lastRgb || target != lastTarget) { // changed elsewhere (a preset, a reset): resync
    ImGui::ColorConvertRGBtoHSV(static_cast<float>((rgb >> 16) & 255) / 255.0f,
                                static_cast<float>((rgb >> 8) & 255) / 255.0f,
                                static_cast<float>(rgb & 255) / 255.0f, h, sat, val);
    lastRgb = rgb;
    lastTarget = target;
  }
  const char *sliderLabels[] = {"Hue", "Saturation", "Brightness"};
  float *channels[] = {&h, &sat, &val};
  bool colourEdited = false;
  for (int i = 0; i < 3; ++i) {
    ui::TextAt({r.x + 22, r.y + 128 + i * 62}, const_cast<ImFont *>(body), theme::colour::Text(), sliderLabels[i]);
    ImGui::SetCursorScreenPos({r.x + 22, r.y + 148 + i * 62});
    ImGui::PushItemWidth(cw - 44);
    char id[8];
    std::snprintf(id, sizeof id, "hsv%d", i);
    if (ui::Slider(id, channels[i], 0.0f, 1.0f)) colourEdited = true;
    ImGui::PopItemWidth();
  }
  if (colourEdited) {
    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
    ImGui::ColorConvertHSVtoRGB(h, sat, val, rr, gg, bb);
    rgb = (static_cast<std::uint32_t>(rr * 255.0f + 0.5f) << 16) |
          (static_cast<std::uint32_t>(gg * 255.0f + 0.5f) << 8) |
          static_cast<std::uint32_t>(bb * 255.0f + 0.5f);
    lastRgb = rgb;
    changed = true;
  }

  // Preview: the swatch, its hex value, and the text colour the menu will use on this panel.
  const ImVec2 pa{r.x + 22, r.y + 340}, pb{r.x + cw - 22, r.y + 420};
  ImDrawList *d = DL();
  d->AddRectFilled(pa, pb, IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255), 12);
  d->AddRect(pa, pb, theme::colour::White(60), 12, 0, 1.0f);
  char hex[16];
  std::snprintf(hex, sizeof hex, "#%06X", rgb & 0xFFFFFF);
  ui::TextAt({pa.x + 16, pa.y + 14}, theme::GetFonts().bodyBold, theme::colour::Text(), hex);
  ui::TextAt({pa.x + 16, pa.y + 44}, const_cast<ImFont *>(body), theme::colour::Text2(),
             "Sample text on this panel");

  if (changed) {
    theme::ApplyAppearance(); // live: the whole menu already reads the new tokens
    static bool dummy = false;
    (void)dummy;
  }
  // Save once the finger lifts, so dragging a slider does not send an event per frame.
  static bool pendingSave = false;
  if (changed) pendingSave = true;
  if (pendingSave && !ImGui::IsMouseDown(0)) {
    pendingSave = false;
    if (actions.onSetAppearance) actions.onSetAppearance(theme::EncodeAppearance());
  }
}

// ---- HUD-layout editor ------------------------------------------------------------------------
void RenderHudEditor(MenuState &s, ImVec2 display) {
  ImDrawList *d = DL();
  d->AddRectFilled({0, 0}, display, IM_COL32(4, 9, 28, 90));
  if (s.showGrid) {
    for (float x = 0; x < display.x; x += 40)
      d->AddLine({x, 0}, {x, display.y}, IM_COL32(255, 255, 255, 14));
    for (float y = 0; y < display.y; y += 40)
      d->AddLine({0, y}, {display.x, y}, IM_COL32(255, 255, 255, 14));
  }
  const float cx = display.x * 0.5f;
  const ImVec2 a{cx - 330, 20};
  ui::Glass(a, {a.x + 660, a.y + 64}, 20, true);
  ui::TextAt({a.x + 54, a.y + 32}, theme::GetFonts().title, theme::colour::Text(),
             "Edit HUD layout");
  ImGui::SetCursorScreenPos({a.x + 190, a.y + 23});
  ui::CheckBox("snap", "Snap to grid", &s.snap);
  ImGui::SetCursorScreenPos({a.x + 310, a.y + 23});
  ui::CheckBox("grid", "Show grid", &s.showGrid);
  ImGui::SetCursorScreenPos({a.x + 508, a.y + 14});
  if (ui::GlassButton("hcancel", "Cancel", {70, 36})) s.hudEditing = false;
  ImGui::SetCursorScreenPos({a.x + 586, a.y + 14});
  if (ui::PrimaryButton("hsave", "Save", {64, 36}, Tone::Green)) s.hudEditing = false;
}

} // namespace

void RenderMenu(MenuState &s, const MenuActions &actions, ImVec2 display) {
  if (!s.open) return;
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize(display);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::Begin("##caramel", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus);
  if (s.hudEditing) {
    RenderHudEditor(s, display);
    ImGui::End();
    ImGui::PopStyleVar();
    return;
  }
  // The menu's glass panel is drawn straight over the game. There is deliberately no full-screen
  // scrim behind it: the panel is opaque enough to read against the world, and the scrim dimmed the
  // game for no benefit on a phone-sized display.
  const ImVec2 o{(display.x - kSize.x) * 0.5f, (display.y - kSize.y) * 0.5f};
  ui::Glass(o, {o.x + kSize.x, o.y + kSize.y}, 18, true, IM_COL32(120, 150, 255, 14));
  // Controller: the shoulder buttons cycle the tabs. The Replay tab is a notice only, so it is
  // skipped rather than landed on.
  if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) {
    const int dir = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) ? 1 : -1;
    constexpr int kTabCount = 5;
    int t = static_cast<int>(s.tab);
    do {
      t = (t + dir + kTabCount) % kTabCount;
    } while (t == static_cast<int>(MenuTab::Replay));
    s.tab = static_cast<MenuTab>(t);
  }
  Header(o, s, actions);
  switch (s.tab) {
  case MenuTab::Mods: ModsTab(o, s, actions); break;
  case MenuTab::Replay: s.tab = MenuTab::Mods; ModsTab(o, s, actions); break;
  case MenuTab::Cosmetics: StudioTab(o, s); break;
  case MenuTab::Voice: VoiceTab(o, s); break;
  case MenuTab::Settings: SettingsTab(o, s, actions); break;
  }
  if (s.toastTimer > 0.0f) {
    s.toastTimer = std::max(0.0f, s.toastTimer - ImGui::GetIO().DeltaTime);
    const char *msg = s.toast.empty()
                          ? "The replay engine is being finished so you cannot enter here yet"
                          : s.toast.c_str();
    ImGui::PushFont(theme::GetFonts().bodyBold);
    const float tw = ImGui::CalcTextSize(msg).x;
    ImGui::PopFont();
    const float w = tw + 48.0f;
    const float x = o.x + (kSize.x - w) * 0.5f;
    const float y = o.y + kSize.y - 64.0f;
    // Fade out over the last third of a second so the notice does not vanish abruptly.
    const float a = std::min(1.0f, s.toastTimer / 0.35f);
    const int alpha = static_cast<int>(255.0f * a);
    ui::Glass({x, y}, {x + w, y + 40}, 12, true, IM_COL32(40, 60, 120, static_cast<int>(200.0f * a)));
    ui::TextAt({x + w * 0.5f, y + 20}, theme::GetFonts().bodyBold,
               IM_COL32(255, 255, 255, alpha), msg, true);
  }
  RiskWarningModal(o, display, s, actions);
  ImGui::End();
  ImGui::PopStyleVar();
}

} // namespace pl::menu
