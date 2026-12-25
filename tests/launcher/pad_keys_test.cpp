// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_keys.hpp"
#include "test_util.h"

using namespace launcher;

namespace {

/** A press or release of a gamepad button. */
SDL_Event button(Uint32 type, Uint8 number) {
    SDL_Event event{};
    event.type = type;
    event.gbutton.button = number;
    return event;
}

/** A movement of a gamepad axis. */
SDL_Event axis(Uint8 number, Sint16 value) {
    SDL_Event event{};
    event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    event.gaxis.axis = number;
    event.gaxis.value = value;
    return event;
}

/** A direction repeats while it is held; the other buttons do not. */
void test_buttons() {
    PadKeys pad;
    check(pad.event(button(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN), 0) == PageKey::Down, "down");
    check(pad.held() && pad.repeat(399) == PageKey::None, "not yet");
    check(pad.repeat(400) == PageKey::Down && pad.repeat(401) == PageKey::None, "one repeat");
    check(pad.repeat(510) == PageKey::Down, "the next repeat");
    pad.event(button(SDL_EVENT_GAMEPAD_BUTTON_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN), 520);
    check(!pad.held() && pad.repeat(9999) == PageKey::None, "released");
    check(pad.event(button(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_GAMEPAD_BUTTON_SOUTH), 0) == PageKey::Accept, "accept");
    check(pad.event(button(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_GAMEPAD_BUTTON_EAST), 0) == PageKey::Back, "back");
    check(!pad.held(), "they are not held");
}

/** The stick gives one key per push, ignores small movements and lets go when the gamepad is unplugged. */
void test_stick() {
    PadKeys pad;
    check(pad.event(axis(SDL_GAMEPAD_AXIS_LEFTY, 9000), 0) == PageKey::None, "a small movement");
    check(pad.event(axis(SDL_GAMEPAD_AXIS_LEFTY, 30000), 0) == PageKey::Down, "a push");
    check(pad.event(axis(SDL_GAMEPAD_AXIS_LEFTY, 15000), 1) == PageKey::None && pad.held(), "still held");
    check(pad.event(axis(SDL_GAMEPAD_AXIS_LEFTY, 0), 2) == PageKey::None && !pad.held(), "let go");
    check(pad.event(axis(SDL_GAMEPAD_AXIS_LEFTX, -32768), 3) == PageKey::Left, "to the left");
    SDL_Event removed{};
    removed.type = SDL_EVENT_GAMEPAD_REMOVED;
    pad.event(removed, 4);
    check(!pad.held(), "unplugged");
    check(pad.event(axis(SDL_GAMEPAD_AXIS_RIGHTX, 32767), 5) == PageKey::None, "the other stick");
}

} // namespace

int main() {
    test_buttons();
    test_stick();
    return test_finish("launcher gamepad keys: ok");
}
