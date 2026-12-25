// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Escape and the Guide button: when an event opens or closes the menu over the game. */
#pragma once

#include <SDL3/SDL_events.h>

/** What an event does to the menu. */
enum class MenuStep { None, Open, Close };

/**
 * Decides about the menu's own keys. The pages see the keyboard before the runner does, so a press of Escape reaches
 * them first, before every event that arrived with it; they only tell with leave() that the player goes back, and the
 * same press, seen here, closes the menu. A gamepad reaches the pages through the runner and closes it directly.
 */
class MenuKeys {
  public:
    /** Returns whether the event belongs to Escape or Guide, repeats and releases included. */
    static bool owns(const SDL_Event& event);

    /** The player goes back from the pages, with a key of the gamepad or with Escape. */
    void leave(bool by_gamepad) { (by_gamepad ? m_gamepad_leaving : m_leaving) = true; }

    /** Returns what an event that owns() accepts does while the menu is open or closed; a repeat does nothing. */
    MenuStep press(const SDL_Event& event, bool open);

    /** Returns Close when the player went back with the gamepad since the last call. */
    MenuStep after_gamepad();

  private:
    bool m_leaving = false;
    bool m_gamepad_leaving = false;
};
