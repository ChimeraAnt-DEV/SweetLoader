#pragma once

/**
 * @file MenuGate.hpp
 * @brief The pure rule for when the present hook must run a Mod Menu frame.
 *
 * Kept free of ImGui, GL and Android types so a host test can pin it. The rule exists because of a
 * deadlock this file's predecessor had: the present hook only called {@code pl::menu::Frame()} when
 * the menu was already open or already live, but a menu becomes live inside Frame() and opens only
 * after it is live, so neither could ever happen first and the menu never drew.
 */

namespace pl::menu {

/**
 * @brief Whether the present hook should call Frame() on this present.
 *
 * @param wanted the launcher asked for the menu (InstallMenu was called). This is what starts the
 *     lazy ImGui initialisation, so it must be enough on its own.
 * @param open   the menu is currently open.
 * @param live   the menu's ImGui context is already up.
 */
constexpr bool ShouldRunMenuFrame(bool wanted, bool open, bool live) {
  return wanted || open || live;
}

}  // namespace pl::menu
