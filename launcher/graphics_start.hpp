// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Choosing the graphics system and opening the window with it. */
#pragma once

#include <aurora/aurora.h>

#include <optional>
#include <string_view>
#include <vector>

namespace launcher {

/** What a player reads when neither Vulkan nor OpenGL works. */
inline constexpr char kNoGraphics[] =
    "No working graphics driver was found. Install the Vulkan driver of your graphics card and start again.";

/** Returns the Aurora backend of a value of ALCHEMILLA_GX_BACKEND: auto for none, an empty and, with a report, an
 * unknown one. */
AuroraBackend graphics_choice(const char* name);

/**
 * Starts Aurora with config and the wanted backend. Auto takes Vulkan, unless only OpenGL reaches a graphics card.
 * OpenGL draws in X11 windows only, so SDL and EGL are set to X11 for it, which on Wayland means Xwayland. A wanted
 * system that does not work is reported and the other one is taken. With RmlUi on, its context gets the input. A touch
 * also counts as the mouse, which RmlUi's context leaves out. The window gets its title and the logo as its icon, and
 * closing it is one event, without SDL's request to quit.
 * Returns nothing, with Aurora not running, when none works.
 */
std::optional<AuroraInfo> start_graphics(AuroraConfig& config, AuroraBackend wanted);

/**
 * The values of ALCHEMILLA_GX_BACKEND that work on this computer, auto first, as start_graphics found them. OpenGL is
 * looked for when it is needed or when config has the menu.
 */
std::vector<std::string_view> detected_graphics();

} // namespace launcher
