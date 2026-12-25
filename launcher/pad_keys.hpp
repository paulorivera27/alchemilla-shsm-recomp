// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Turns a gamepad into the keys the pages understand. */
#pragma once

#include <SDL3/SDL_events.h>

#include <cstdint>

namespace launcher {

/** The keys the pages understand. */
enum class PageKey { None, Up, Down, Left, Right, Accept, Back, PreviousPage, NextPage };

/**
 * The directional pad and the left stick give the four directions and repeat while held; the lower button accepts, the
 * right one goes back and the shoulder buttons change the page.
 */
class PadKeys {
  public:
    /** Takes an SDL event at a time in milliseconds; returns the key it presses. */
    PageKey event(const SDL_Event& event, std::uint64_t now);

    /** Returns the held direction when its next repeat is due. */
    PageKey repeat(std::uint64_t now);

    /** True while a direction is held. */
    bool held() const { return m_held != PageKey::None; }

    /** Forgets everything that is held. */
    void clear() { *this = PadKeys(); }

  private:
    PageKey hold(PageKey key, std::uint64_t now);

    PageKey m_held = PageKey::None;
    std::uint64_t m_due = 0;
    std::int16_t m_x = 0;
    std::int16_t m_y = 0;
    PageKey m_stick = PageKey::None;
};

} // namespace launcher
