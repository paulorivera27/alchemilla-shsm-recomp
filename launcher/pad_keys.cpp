// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_keys.hpp"

#include <cstdlib>

namespace launcher {

namespace {

constexpr std::uint64_t kFirstRepeat = 400;
constexpr std::uint64_t kNextRepeat = 110;
constexpr int kStickOn = 20000;
constexpr int kStickOff = 12000;

/** The key of a gamepad button. */
PageKey key_of(Uint8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
        return PageKey::Up;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        return PageKey::Down;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
        return PageKey::Left;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
        return PageKey::Right;
    case SDL_GAMEPAD_BUTTON_SOUTH:
        return PageKey::Accept;
    case SDL_GAMEPAD_BUTTON_EAST:
        return PageKey::Back;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
        return PageKey::PreviousPage;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        return PageKey::NextPage;
    default:
        return PageKey::None;
    }
}

/** True for the keys that repeat. */
bool is_direction(PageKey key) {
    return key == PageKey::Up || key == PageKey::Down || key == PageKey::Left || key == PageKey::Right;
}

/** The direction of the stick; it takes more to start one than to keep it. */
PageKey stick_direction(int x, int y, bool active) {
    const int threshold = active ? kStickOff : kStickOn;
    if (std::abs(x) < threshold && std::abs(y) < threshold)
        return PageKey::None;
    if (std::abs(x) > std::abs(y))
        return x > 0 ? PageKey::Right : PageKey::Left;
    return y > 0 ? PageKey::Down : PageKey::Up;
}

} // namespace

PageKey PadKeys::hold(PageKey key, std::uint64_t now) {
    m_held = key;
    m_due = now + kFirstRepeat;
    return key;
}

PageKey PadKeys::event(const SDL_Event& event, std::uint64_t now) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        const PageKey key = key_of(event.gbutton.button);
        return is_direction(key) ? hold(key, now) : key;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (key_of(event.gbutton.button) == m_held)
            m_held = PageKey::None;
        return PageKey::None;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX)
            m_x = event.gaxis.value;
        else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)
            m_y = event.gaxis.value;
        else
            return PageKey::None;
        const PageKey direction = stick_direction(m_x, m_y, m_stick != PageKey::None);
        if (direction == m_stick)
            return PageKey::None;
        m_stick = direction;
        return hold(direction, now);
    }
    case SDL_EVENT_GAMEPAD_REMOVED:
        clear();
        return PageKey::None;
    default:
        return PageKey::None;
    }
}

PageKey PadKeys::repeat(std::uint64_t now) {
    if (m_held == PageKey::None || now < m_due)
        return PageKey::None;
    m_due = now + kNextRepeat;
    return m_held;
}

} // namespace launcher
