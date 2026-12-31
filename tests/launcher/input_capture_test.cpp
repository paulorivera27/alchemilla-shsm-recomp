// SPDX-License-Identifier: GPL-3.0-or-later
#include "input_capture.hpp"
#include "test_util.h"

#include <SDL3/SDL_timer.h>

using namespace launcher;

namespace {

/** A time after the start of a capture. */
std::uint64_t later() {
    return SDL_GetTicksNS() + 1000;
}

SDL_Event button(int id, bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
    event.gbutton.button = static_cast<Uint8>(id);
    return event;
}

SDL_Event trigger(int value) {
    SDL_Event event{};
    event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    event.gaxis.axis = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
    event.gaxis.value = static_cast<Sint16>(value);
    return event;
}

SDL_Event key(SDL_Scancode code, bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = code;
    return event;
}

SDL_Event mouse(int id, bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = static_cast<Uint8>(id);
    return event;
}

InputCapture started(Device device) {
    InputCapture capture;
    capture.start(device, "pad:rshoulder");
    capture.poll(later());
    return capture;
}

CaptureState state(InputCapture& capture) {
    return capture.poll(later());
}

/** A press is taken when it is let go, once. */
void test_button() {
    InputCapture capture = started(Device::Gamepad);
    check(capture.event(button(SDL_GAMEPAD_BUTTON_SOUTH, false)), "a release from before belongs to the capture");
    check(state(capture) == CaptureState::Waiting, "and takes nothing");
    capture.event(key(SDL_SCANCODE_A, true));
    capture.event(key(SDL_SCANCODE_A, false));
    check(state(capture) == CaptureState::Waiting, "the keyboard does not count for a gamepad");
    capture.event(button(SDL_GAMEPAD_BUTTON_WEST, true));
    check(state(capture) == CaptureState::Waiting, "a held button is not taken yet");
    capture.event(button(SDL_GAMEPAD_BUTTON_EAST, true));
    capture.event(button(SDL_GAMEPAD_BUTTON_WEST, false));
    check(state(capture) == CaptureState::Taken && capture.input() == Input{"pad:west", false}, "the first counts");
    check(state(capture) == CaptureState::Idle && !capture.active(), "it ends");
    check(!capture.event(button(SDL_GAMEPAD_BUTTON_EAST, false)), "later events are for others");
}

void test_motion_button() {
    InputCapture pair = started(Device::Gamepad);
    pair.event(button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true));
    pair.event(button(SDL_GAMEPAD_BUTTON_NORTH, true));
    pair.event(button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false));
    check(state(pair) == CaptureState::Waiting, "the second button decides");
    pair.event(button(SDL_GAMEPAD_BUTTON_NORTH, false));
    check(state(pair) == CaptureState::Taken && pair.input() == Input{"pad:north", true}, "a pair");
    InputCapture alone = started(Device::Gamepad);
    alone.event(button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true));
    alone.event(button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false));
    check(state(alone) == CaptureState::Taken && alone.input() == Input{"pad:rshoulder", false}, "alone");
}

void test_trigger() {
    InputCapture capture;
    capture.event(trigger(30000));
    capture.start(Device::Gamepad, "");
    capture.poll(later());
    capture.event(trigger(29000));
    capture.event(trigger(0));
    check(state(capture) == CaptureState::Waiting, "a trigger held before does not count");
    capture.event(trigger(9000));
    check(state(capture) == CaptureState::Waiting, "nor does a light pull");
    capture.event(trigger(30000));
    capture.event(trigger(100));
    check(state(capture) == CaptureState::Taken && capture.input().text == "pad:ltrigger", "a full one does");
}

void test_keyboard() {
    InputCapture capture;
    capture.start(Device::Keyboard, "");
    check(capture.event(key(SDL_SCANCODE_RETURN, true)), "the press that started it is swallowed");
    check(state(capture) == CaptureState::Waiting, "then it listens");
    capture.event(key(SDL_SCANCODE_RETURN, false));
    check(state(capture) == CaptureState::Waiting, "and does not count");
    capture.event(key(SDL_SCANCODE_COMMA, true));
    capture.event(key(SDL_SCANCODE_COMMA, false));
    check(state(capture) == CaptureState::Taken && capture.input().text == "key:Comma", "the comma has its own name");
    InputCapture click = started(Device::Keyboard);
    click.event(mouse(SDL_BUTTON_X1, true));
    click.event(mouse(SDL_BUTTON_X1, false));
    check(state(click) == CaptureState::Taken && click.input().text == "mouse:x1", "a mouse button");
}

void test_ends() {
    InputCapture escape = started(Device::Keyboard);
    escape.event(key(SDL_SCANCODE_ESCAPE, true));
    check(state(escape) == CaptureState::Cancelled, "Escape cancels");
    InputCapture guide = started(Device::Gamepad);
    guide.event(button(SDL_GAMEPAD_BUTTON_GUIDE, true));
    check(state(guide) == CaptureState::Cancelled, "Guide cancels");
    InputCapture own = started(Device::Keyboard);
    own.event(key(SDL_SCANCODE_F5, true));
    own.event(key(SDL_SCANCODE_F5, false));
    check(state(own) == CaptureState::Refused && own.input().text == "key:F5", "the program's keys are refused");
    InputCapture patient = started(Device::Gamepad);
    check(patient.poll(later() + 5'000'000'000) == CaptureState::Waiting, "it waits");
    check(patient.poll(later() + 7'000'000'000) == CaptureState::Cancelled, "not for ever");
    InputCapture stopped = started(Device::Keyboard);
    stopped.cancel();
    check(state(stopped) == CaptureState::Cancelled && !stopped.active(), "it can be ended");
}

} // namespace

int main() {
    test_button();
    test_motion_button();
    test_trigger();
    test_keyboard();
    test_ends();
    return test_finish("launcher input capture: ok");
}
