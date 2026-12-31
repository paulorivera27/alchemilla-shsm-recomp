// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Waits for the key or button the player wants to use for an action. */
#pragma once

#include "controls.hpp"

#include <SDL3/SDL_events.h>

#include <cstdint>
#include <string>

namespace launcher {

/** What a capture has come to. */
enum class CaptureState { Idle, Waiting, Taken, Refused, Cancelled };

/**
 * Takes the first input pressed after start() and let go again. With the motion button held, a button of the gamepad is
 * taken together with it; let go alone, the motion button is itself the input. Escape and the Guide button cancel, and
 * so does a while without a press.
 */
class InputCapture {
  public:
    /**
     * Waits for an input of the device, from the next poll() on: the events that arrived together with the press that
     * started the wait do not count. motion_button is the bindings file's name of that button, or empty.
     */
    void start(Device device, std::string motion_button);

    /** Takes every event; returns true when it belongs to a capture and nobody else may have it. */
    bool event(const SDL_Event& event);

    /** The state at a time in nanoseconds (SDL_GetTicksNS); after an end the next call gives Idle. */
    CaptureState poll(std::uint64_t now);

    /** Ends a wait without an input; the next poll() gives Cancelled. */
    void cancel() { end(CaptureState::Cancelled); }

    bool active() const { return m_active; }
    /** The input after Taken, or the one that cannot be used after Refused. */
    const Input& input() const { return m_input; }

  private:
    void press(const std::string& text);
    void release(const std::string& text);
    void end(CaptureState state) { m_end = state; }

    Device m_device = Device::Keyboard;
    std::string m_motion_button;
    Input m_input;
    std::uint64_t m_since = 0;
    bool m_active = false;
    bool m_listening = false;
    bool m_motion_held = false;
    bool m_pressed = false;
    bool m_refused = false;
    CaptureState m_end = CaptureState::Waiting;
    /** Whether each trigger was past half way at its last event, during a capture or not. */
    bool m_trigger[2] = {false, false};
};

} // namespace launcher
