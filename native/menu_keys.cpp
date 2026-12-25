// SPDX-License-Identifier: GPL-3.0-or-later
#include "menu_keys.hpp"

#include <utility>

namespace {

bool is_key(const SDL_Event& event) {
    return event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP;
}

bool is_button(const SDL_Event& event) {
    return event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
}

} // namespace

bool MenuKeys::owns(const SDL_Event& event) {
    return (is_key(event) && event.key.scancode == SDL_SCANCODE_ESCAPE) ||
           (is_button(event) && event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE);
}

MenuStep MenuKeys::press(const SDL_Event& event, bool open) {
    const bool leaving = std::exchange(m_leaving, false);
    const bool escape = is_key(event);
    const bool pressed =
        escape ? event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat : event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    if (!pressed)
        return MenuStep::None;
    if (!open)
        return MenuStep::Open;
    return !escape || leaving ? MenuStep::Close : MenuStep::None;
}

MenuStep MenuKeys::after_gamepad() {
    return std::exchange(m_gamepad_leaving, false) ? MenuStep::Close : MenuStep::None;
}
