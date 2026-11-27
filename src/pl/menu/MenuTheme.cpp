/**
 * @file MenuTheme.cpp
 * @brief ImGui style + font loading for the in-game Mod Menu (see MenuTheme.hpp).
 */

#include "pl/menu/MenuTheme.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace pl::menu::theme {
namespace {

Fonts g_fonts;

/**
 * A face registered before the ImGui context existed.
 *
 * <p>The launcher pushes the menu's fonts from the game activity, which runs before the first frame
 * creates the context. Touching `ImGui::GetIO()` then dereferences a null context and takes the
 * whole game process down, so a registration that arrives early is parked here and replayed by
 * {@link ApplyPendingFonts} once `InitImGui` has made a context.
 */
struct PendingFont {
  FontRole role;
  const unsigned char *data;
  int size;
  float pixelSize;
};

/** Session-lifetime copies of every registered face; ImGui reads them when it builds the atlas. */
std::vector<std::vector<unsigned char>> g_fontStorage;
std::vector<PendingFont> g_pendingFonts;

/// The role a loaded pointer belongs to, so a later AddFont for the same role is a no-op.
ImFont *&SlotFor(FontRole role) {
  switch (role) {
  case FontRole::BodyMedium: return g_fonts.bodyMedium;
  case FontRole::BodyBold: return g_fonts.bodyBold;
  case FontRole::Title: return g_fonts.title;
  case FontRole::Display: return g_fonts.display;
  case FontRole::Body:
  default: return g_fonts.body;
  }
}

} // namespace

Fonts &GetFonts() { return g_fonts; }

namespace {

/**
 * Reads one face into its role. Requires a live ImGui context; every caller checks first.
 *
 * <p>The atlas is owned by the context, so adding a face after it has been built is undefined: the
 * caller must do this before the first frame. A null result means the face could not be read, which
 * is a soft failure — the widgets fall back to the default font.
 */
bool ApplyFont(FontRole role, const unsigned char *data, int size, float pixelSize) {
  ImGuiIO &io = ImGui::GetIO();
  if (io.Fonts == nullptr) return false;
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false; // g_fontStorage owns the bytes for the session
  ImFont *font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(data), size, pixelSize,
                                               &config);
  if (font == nullptr) return false;
  SlotFor(role) = font;
  if (role == FontRole::Body && io.FontDefault == nullptr) io.FontDefault = font;
  return true;
}

} // namespace

bool AddFont(FontRole role, const void *data, int size, float pixelSize) {
  if (data == nullptr || size <= 0) return false;
  // Copy first: on device the caller's bytes are a JNI temporary that dies with the call, while
  // ImGui reads the face when it builds the atlas.
  const auto *bytes = static_cast<const unsigned char *>(data);
  g_fontStorage.emplace_back(bytes, bytes + size);
  const unsigned char *copy = g_fontStorage.back().data();
  if (ImGui::GetCurrentContext() == nullptr) {
    g_pendingFonts.push_back({role, copy, size, pixelSize});
    return true;
  }
  return ApplyFont(role, copy, size, pixelSize);
}

void ApplyPendingFonts() {
  if (g_pendingFonts.empty()) return;
  if (ImGui::GetCurrentContext() == nullptr) return;
  for (const PendingFont &pending : g_pendingFonts) {
    ApplyFont(pending.role, pending.data, pending.size, pending.pixelSize);
  }
  g_pendingFonts.clear();
}

std::size_t PendingFontCount() { return g_pendingFonts.size(); }

Fonts LoadFonts(const char *assetDir) {
  if (assetDir == nullptr || ImGui::GetCurrentContext() == nullptr) return g_fonts;
  const std::string dir(assetDir);
  auto load = [&](const char *file, float px) {
    const std::string path = dir + "/" + file;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), px);
  };
  g_fonts.body = load("Inter-Medium.otf", 15.0f);
  g_fonts.bodyMedium = load("Inter-SemiBold.otf", 15.0f);
  g_fonts.bodyBold = load("Inter-Bold.otf", 13.0f);
  g_fonts.title = load("Poppins-Medium.ttf", 19.0f);
  g_fonts.display = load("Poppins-Bold.ttf", 17.0f);
  if (g_fonts.body != nullptr) ImGui::GetIO().FontDefault = g_fonts.body;
  return g_fonts;
}

void ApplyStyle() {
  if (ImGui::GetCurrentContext() == nullptr) return;
  ImGuiStyle &s = ImGui::GetStyle();
  s.WindowRounding = 18;
  s.ChildRounding = 14;
  s.FrameRounding = 11;
  s.PopupRounding = 16;
  s.GrabRounding = 10;
  s.ScrollbarRounding = 8;
  s.WindowBorderSize = 0;
  s.ChildBorderSize = 0;
  s.FrameBorderSize = 1;
  s.PopupBorderSize = 0;
  s.WindowPadding = ImVec2(0, 0);
  s.FramePadding = ImVec2(14, 9);
  s.ItemSpacing = ImVec2(10, 10);
  s.ScrollbarSize = 6;

  ImVec4 *c = s.Colors;
  c[ImGuiCol_Text] = ImColor(234, 240, 255);
  c[ImGuiCol_TextDisabled] = ImColor(102, 116, 158);
  c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_PopupBg] = ImColor(14, 24, 58, 245);
  c[ImGuiCol_Border] = ImColor(255, 255, 255, 36);
  c[ImGuiCol_FrameBg] = ImColor(4, 9, 26, 120);
  c[ImGuiCol_FrameBgHovered] = ImColor(255, 255, 255, 20);
  c[ImGuiCol_FrameBgActive] = ImColor(74, 120, 255, 40);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = ImColor(255, 255, 255, 70);
  c[ImGuiCol_ScrollbarGrabHovered] = ImColor(255, 255, 255, 110);
  c[ImGuiCol_ScrollbarGrabActive] = ImColor(255, 255, 255, 140);
  c[ImGuiCol_Header] = ImColor(74, 120, 255, 70);
  c[ImGuiCol_HeaderHovered] = ImColor(74, 120, 255, 100);
  c[ImGuiCol_HeaderActive] = ImColor(74, 120, 255, 130);
  c[ImGuiCol_Button] = ImColor(255, 255, 255, 20);
  c[ImGuiCol_ButtonHovered] = ImColor(255, 255, 255, 36);
  c[ImGuiCol_ButtonActive] = ImColor(255, 255, 255, 50);
  c[ImGuiCol_TextSelectedBg] = ImColor(74, 120, 255, 110);
}

} // namespace pl::menu::theme
