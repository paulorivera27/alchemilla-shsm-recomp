// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The menu over the running game (THAWMERE_MENU). It knows whether the player wants it open; the window code shows it
 * and holds the game.
 */
#pragma once

#include <SDL3/SDL_events.h>

namespace Rml {
class Context;
}

/** Returns the folder with the menu's fonts, for Aurora's resourcesPath. */
const char* game_menu_resources();

/** Loads the menu, closed, into the context. Returns false, with the reason on stderr, when it cannot. */
bool game_menu_load(Rml::Context* context);

/**
 * Opens or closes the menu when the event is the press of Escape or of a gamepad's Guide button. Returns whether the
 * event belongs to one of them, repeats and releases included. Does nothing without a loaded menu.
 */
bool game_menu_event(const SDL_Event& event);

/** Opens or closes the menu; does nothing without a loaded menu. */
void game_menu_set_open(bool open);

/** Returns whether the menu is open. */
bool game_menu_open();
