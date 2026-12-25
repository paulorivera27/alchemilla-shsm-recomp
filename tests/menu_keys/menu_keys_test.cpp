// SPDX-License-Identifier: GPL-3.0-or-later
#include "menu_keys.hpp"

#include "test_util.h"

namespace {

/** An event of Escape. */
SDL_Event escape(bool down, bool repeat = false) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = SDL_SCANCODE_ESCAPE;
    event.key.repeat = repeat;
    return event;
}

/** An event of a gamepad's button. */
SDL_Event button(SDL_GamepadButton which, bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
    event.gbutton.button = which;
    return event;
}

/** Only Escape and Guide are the menu's own. */
void test_owns() {
    SDL_Event other = escape(true);
    other.key.scancode = SDL_SCANCODE_RETURN;
    check(MenuKeys::owns(escape(true)) && MenuKeys::owns(escape(false)), "Escape is the menu's");
    check(MenuKeys::owns(button(SDL_GAMEPAD_BUTTON_GUIDE, true)), "Guide is the menu's");
    check(!MenuKeys::owns(other) && !MenuKeys::owns(button(SDL_GAMEPAD_BUTTON_EAST, true)), "other keys are not");
}

/** One press of Escape opens or closes once, though the pages see it too; holding it does nothing more. */
void test_escape() {
    MenuKeys keys;
    check(keys.press(escape(true), false) == MenuStep::Open, "Escape opens");
    keys.leave(false);
    check(keys.press(escape(true, true), true) == MenuStep::None, "a held Escape does not close");
    check(keys.press(escape(false), true) == MenuStep::None, "its release does nothing");
    keys.leave(false);
    check(keys.press(escape(true), true) == MenuStep::Close, "the next press closes");
    check(keys.press(escape(true, true), false) == MenuStep::None, "a held Escape does not open again");
    check(keys.press(escape(false), false) == MenuStep::None, "nor does its release");
    check(keys.press(escape(true), true) == MenuStep::None, "Escape that answers a question leaves the menu open");
}

/** Guide opens and closes whatever the pages show; the pages' own way back closes once. */
void test_gamepad() {
    MenuKeys keys;
    check(keys.press(button(SDL_GAMEPAD_BUTTON_GUIDE, true), false) == MenuStep::Open, "Guide opens");
    check(keys.press(button(SDL_GAMEPAD_BUTTON_GUIDE, false), true) == MenuStep::None, "its release does nothing");
    check(keys.press(button(SDL_GAMEPAD_BUTTON_GUIDE, true), true) == MenuStep::Close, "Guide closes");
    check(keys.after_gamepad() == MenuStep::None, "a page key alone does not close");
    keys.leave(true);
    check(keys.after_gamepad() == MenuStep::Close && keys.after_gamepad() == MenuStep::None, "going back closes once");
}

/** The pages have seen Escape before the runner sees an event that arrived earlier; Escape still closes exactly once.
 */
void test_mixed() {
    MenuKeys keys;
    keys.leave(false);
    check(keys.after_gamepad() == MenuStep::None, "another event does not close for Escape");
    check(keys.press(escape(true), true) == MenuStep::Close, "Escape then closes");
    check(keys.after_gamepad() == MenuStep::None, "and nothing is left over");
}

} // namespace

int main() {
    test_owns();
    test_escape();
    test_gamepad();
    test_mixed();
    return test_finish("menu keys test passed");
}
