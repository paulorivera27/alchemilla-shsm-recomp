// SPDX-License-Identifier: GPL-3.0-or-later
#include "input_capture.hpp"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <array>
#include <utility>

namespace launcher {

namespace {

constexpr std::uint64_t kPatience = 6'000'000'000;
constexpr int kTriggerOn = 16384;

constexpr auto kPadButtons = std::to_array<std::pair<int, const char*>>({
    {SDL_GAMEPAD_BUTTON_SOUTH, "pad:south"},
    {SDL_GAMEPAD_BUTTON_EAST, "pad:east"},
    {SDL_GAMEPAD_BUTTON_WEST, "pad:west"},
    {SDL_GAMEPAD_BUTTON_NORTH, "pad:north"},
    {SDL_GAMEPAD_BUTTON_BACK, "pad:back"},
    {SDL_GAMEPAD_BUTTON_START, "pad:start"},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK, "pad:lstick"},
    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, "pad:rstick"},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "pad:lshoulder"},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "pad:rshoulder"},
    {SDL_GAMEPAD_BUTTON_DPAD_UP, "pad:dpup"},
    {SDL_GAMEPAD_BUTTON_DPAD_DOWN, "pad:dpdown"},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, "pad:dpleft"},
    {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "pad:dpright"},
});

constexpr auto kMouseButtons = std::to_array<std::pair<int, const char*>>({
    {SDL_BUTTON_LEFT, "mouse:left"},
    {SDL_BUTTON_RIGHT, "mouse:right"},
    {SDL_BUTTON_MIDDLE, "mouse:middle"},
    {SDL_BUTTON_X1, "mouse:x1"},
    {SDL_BUTTON_X2, "mouse:x2"},
});

/** The keys the program keeps for itself. */
constexpr auto kOwnKeys =
    std::to_array<SDL_Scancode>({SDL_SCANCODE_F5, SDL_SCANCODE_F6, SDL_SCANCODE_F8, SDL_SCANCODE_F9, SDL_SCANCODE_F11});

/** The name the bindings file has for a button; empty when it has none. */
template <std::size_t N> std::string name_of(const std::array<std::pair<int, const char*>, N>& names, int button) {
    for (const auto& [id, name] : names)
        if (id == button)
            return name;
    return {};
}

/** Whether the event is a press or a release, or moves an axis. */
bool is_press_or_release(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        return true;
    default:
        return false;
    }
}

/** The bindings file's name of a key; empty for a key without a name. */
std::string key_name(SDL_Scancode key) {
    std::string name = SDL_GetScancodeName(key);
    if (name == ",")
        name = "Comma";
    else if (name == "Keypad ,")
        name = "Keypad Comma";
    return name.empty() || name.find(',') != std::string::npos ? std::string() : "key:" + name;
}

} // namespace

void InputCapture::start(Device device, std::string motion_button) {
    m_device = device;
    m_motion_button = std::move(motion_button);
    m_input = {};
    m_since = SDL_GetTicksNS();
    m_active = true;
    m_listening = false;
    m_motion_held = m_pressed = m_refused = false;
    m_end = CaptureState::Waiting;
}

void InputCapture::press(const std::string& text) {
    if (text.empty() || m_pressed)
        return;
    if (text == m_motion_button && !m_motion_held) {
        m_motion_held = true;
        return;
    }
    m_input = {text, m_motion_held};
    m_pressed = true;
}

void InputCapture::release(const std::string& text) {
    if (m_pressed && text == m_input.text) {
        end(m_refused ? CaptureState::Refused : CaptureState::Taken);
    } else if (!m_pressed && m_motion_held && text == m_motion_button) {
        m_input = {text, false};
        end(CaptureState::Taken);
    }
}

bool InputCapture::event(const SDL_Event& event) {
    std::string trigger;
    bool down = false;
    if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
        (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
        const bool right = event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
        down = event.gaxis.value > kTriggerOn;
        if (std::exchange(m_trigger[right], down) != down)
            trigger = right ? "pad:rtrigger" : "pad:ltrigger";
    }
    if (!m_active || m_end != CaptureState::Waiting)
        return false;
    if (!m_listening)
        return is_press_or_release(event);
    const bool gamepad = m_device == Device::Gamepad;
    std::string name;
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        name = gamepad ? trigger : "";
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (down && event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)
            end(CaptureState::Cancelled);
        name = gamepad ? name_of(kPadButtons, event.gbutton.button) : "";
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        name = gamepad ? "" : name_of(kMouseButtons, event.button.button);
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        down = event.type == SDL_EVENT_KEY_DOWN;
        if (event.key.repeat)
            return true;
        if (event.key.scancode == SDL_SCANCODE_ESCAPE) {
            if (down)
                end(CaptureState::Cancelled);
            return true;
        }
        name = gamepad ? "" : key_name(event.key.scancode);
        if (down && !m_pressed && !name.empty())
            m_refused = std::find(kOwnKeys.begin(), kOwnKeys.end(), event.key.scancode) != kOwnKeys.end();
        break;
    default:
        return false;
    }
    if (down)
        press(name);
    else
        release(name);
    return true;
}

CaptureState InputCapture::poll(std::uint64_t now) {
    if (!m_active)
        return CaptureState::Idle;
    if (m_end == CaptureState::Waiting) {
        m_listening = true;
        if (now < m_since + kPatience)
            return CaptureState::Waiting;
        m_end = CaptureState::Cancelled;
    }
    m_active = false;
    return m_end;
}

} // namespace launcher
