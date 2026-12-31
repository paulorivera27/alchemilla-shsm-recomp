// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The Controls page: its main view with the choices, and a list of actions for each device. */
#pragma once

#include "controls.hpp"
#include "input_capture.hpp"

#include <SDL3/SDL_events.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Rml {
class Element;
}

namespace launcher {

/** One button of a question; action runs after the question has closed. */
struct Answer {
    std::string label;
    std::function<void()> action;
};

/** What the Controls page needs from the pages around it. */
class ControlsHost {
  public:
    virtual ~ControlsHost() = default;
    /** Asks a question; first puts the focus on the first answer instead of the last. */
    virtual void ask(const std::string& title, const std::string& text, std::vector<Answer> answers,
                     bool first = false) = 0;
    /** Shows a text over the page until show_prompt("", "") takes it away. */
    virtual void show_prompt(const std::string& title, const std::string& text) = 0;
    virtual void notify(const std::string& text) = 0;
    /** Builds the page again; with a new view the focus goes to its first item. */
    virtual void rebuild(bool new_view) = 0;
    /** The bindings file has changed. */
    virtual void controls_changed() = 0;
};

class ControlsPage {
  public:
    /** host must outlive the page. */
    ControlsPage(std::filesystem::path file, ControlsHost& host);

    /** Goes to the main view and reads the file again, which the player may have edited. */
    void open();

    /** Goes back to the main view; false when it is in view already. */
    bool back();

    std::string content() const;

    /** Whether the page has the row with this key. */
    static bool owns(const std::string& key);
    std::string help(const std::string& key) const;
    /** Fills in the value of a row. */
    void update(Rml::Element* item, const std::string& key) const;
    /** Moves a row to the next (direction 1) or previous (-1) value; wrap goes on from the last to the first. */
    void change(const std::string& key, int direction, bool wrap);
    /** Handles a button of the page; false when it is not one of its. */
    bool activate(const std::string& action, const std::string& argument);

    /** Takes an event while the page waits for an input; returns true when nobody else may have it. */
    bool event(const SDL_Event& event);
    /** Ends the wait when an input was taken or time is up; call it for every picture. */
    void tick();
    bool capturing() const { return m_capture.active(); }
    /** Ends the wait for an input, if there is one. */
    void cancel();

  private:
    enum class View { Main, Gamepad, Keyboard };

    std::string main_view() const;
    std::string list_view() const;
    std::string names(const std::vector<Input>& inputs) const;
    std::string name(const Input& input) const;
    std::string motion_button() const;
    Device device() const { return m_view == View::Keyboard ? Device::Keyboard : Device::Gamepad; }
    void show(View view);
    void choose(const std::string& target);
    void capture(const std::string& target, bool add);
    void captured(const Input& input);
    void finish(bool changed, const std::string& news);
    void set_layout(Layout layout);

    ControlsHost& m_host;
    Controls m_controls;
    InputCapture m_capture;
    View m_view = View::Main;
    PadStyle m_style = PadStyle::Xbox;
    std::string m_target;
    bool m_add = false;
};

} // namespace launcher
