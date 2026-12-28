// SPDX-License-Identifier: GPL-3.0-or-later
#include "controls_page.hpp"

#include "rml.hpp"

#include <RmlUi/Core/Element.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <array>
#include <cstddef>

namespace launcher {

namespace {

constexpr const char* kLayoutKey = "controls.layout";
constexpr const char* kPointerKey = "controls.pointer";
constexpr const char* kSpeedKey = "controls.speed";
constexpr const char* kTiltKey = "controls.tilt";
constexpr const char* kRumbleKey = "controls.rumble";
constexpr int kSpeedMin = 25;
constexpr int kSpeedMax = 300;
constexpr int kSpeedStep = 25;
constexpr std::size_t kMostInputs = 8;

constexpr std::array<const char*, 4> kLayoutNames = {"Standard", "Motions on the back", "Tilt on the back", "Custom"};
constexpr std::array<const char*, 4> kPointerNames = {"Automatic", "Gamepad only", "Mouse only", "Set in the file"};

/** The heading above a part of the list. */
const char* heading(ActionGroup group) {
    switch (group) {
    case ActionGroup::Buttons:
        return "Buttons";
    case ActionGroup::Motions:
        return "Motions";
    default:
        return "More motions (the game may never ask for the last ones)";
    }
}

/** What an arrangement of the gamepad's buttons is like. */
const char* layout_help(Layout layout) {
    switch (layout) {
    case Layout::Standard:
        return "For any gamepad. The right shoulder is the motion button.";
    case Layout::BackMotions:
        return "Right back button: shove. Left back button held: motions, with the right stick to tilt, the right "
               "shoulder to shake and the right back button to straighten. The right shoulder alone presses A and B "
               "together, to take hold of things. Set the back buttons to the left and right stick click on the "
               "gamepad.";
    case Layout::BackTilt:
        return "The back buttons tilt the hand, and the right shoulder is the motion button. The back buttons must be "
               "set to the left and right stick click on the gamepad.";
    default:
        return "Your own arrangement.";
    }
}

/** The style of the gamepad that is connected; the Xbox one without any. */
PadStyle connected_style() {
    PadStyle style = PadStyle::Xbox;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        if (count > 0)
            style = pad_style(SDL_GetGamepadTypeForID(ids[0]));
        SDL_free(ids);
    }
    return style;
}

/** The next of count choices, or nothing at the end of the list. */
std::optional<int> next_of(int current, int count, int direction, bool wrap) {
    if (current < 0 || current >= count)
        return 0;
    const int next = current + direction;
    if (next >= 0 && next < count)
        return next;
    return wrap ? std::optional(0) : std::nullopt;
}

} // namespace

ControlsPage::ControlsPage(std::filesystem::path file, ControlsHost& host)
    : m_host(host), m_controls(std::move(file)) {}

void ControlsPage::open() {
    m_view = View::Main;
    m_style = connected_style();
    m_controls.load();
}

void ControlsPage::show(View view) {
    m_view = view;
    m_style = connected_style();
    m_host.rebuild(true);
}

bool ControlsPage::back() {
    if (m_view == View::Main)
        return false;
    show(View::Main);
    return true;
}

std::string ControlsPage::content() const {
    if (!m_controls.readable())
        return "<div class=\"card bad\"><h3>The controls cannot be changed</h3><p>" + safe(m_controls.error()) +
               "</p></div>" + button("controls-again", "Try again");
    return m_view == View::Main ? main_view() : list_view();
}

std::string ControlsPage::main_view() const {
    std::string text;
    if (m_controls.usable(Device::Gamepad))
        text += row(kLayoutKey, "Gamepad arrangement", false) +
                button("controls-gamepad", "Change the gamepad's buttons", "small") + "<div class=\"gap\"></div>";
    else
        text += "<p class=\"soft\">Your file sets the gamepad up in a way this page cannot show.</p>";
    if (m_controls.usable(Device::Keyboard))
        text += button("controls-keyboard", "Change the keys and mouse buttons", "small");
    else
        text += "<p class=\"soft\">Your file sets the keyboard up in a way this page cannot show.</p>";
    text += "<div class=\"gap\"></div>";
    if (m_controls.usable(Device::Gamepad) && m_controls.usable(Device::Keyboard))
        text += row(kPointerKey, "Pointer", false) + row(kTiltKey, "A tilt of the hand", false);
    if (m_controls.usable(Device::Gamepad))
        text += row(kSpeedKey, "Pointer speed of the stick", true) + row(kRumbleKey, "Rumble", false);
    return text + "<p class=\"soft path\">File: " + safe(m_controls.file().string()) + "</p>";
}

std::string ControlsPage::list_view() const {
    std::string text = button("controls-back", "Back", "small") + "<div class=\"gap\"></div>";
    std::optional<ActionGroup> group;
    for (const Action& action : actions(device())) {
        if (action.target != kMotionButton && action.group != group) {
            group = action.group;
            text += "<div class=\"heading\">" + safe(heading(*group)) + "</div>";
        }
        const std::string target(action.target);
        const std::vector<Input> inputs = m_controls.inputs(device(), target);
        text += "<div class=\"item row\" action=\"controls-action\" argument=\"" + target + "\"><div class=\"name\">" +
                safe(std::string(action.label)) + "<div class=\"hint\">" + safe(std::string(action.hint)) +
                "</div></div><div class=\"keys\">" + safe(inputs.empty() ? "none" : names(inputs)) + "</div></div>";
    }
    return text + button("controls-reset", "Back to the defaults", "small");
}

std::string ControlsPage::name(const Input& input) const {
    const std::string text = input_name(input.text, m_style);
    if (!input.layered)
        return text;
    const std::string motion = motion_button();
    return (motion.empty() ? "Motion button" : input_name(motion, m_style)) + " + " + text;
}

std::string ControlsPage::names(const std::vector<Input>& inputs) const {
    std::string text;
    for (const Input& input : inputs)
        text += (text.empty() ? "" : ", ") + name(input);
    return text;
}

std::string ControlsPage::motion_button() const {
    const std::vector<Input> inputs = m_controls.inputs(device(), kMotionButton);
    return inputs.empty() ? std::string() : inputs.front().text;
}

bool ControlsPage::owns(const std::string& key) {
    return key.starts_with("controls.");
}

std::string ControlsPage::help(const std::string& key) const {
    if (key == kLayoutKey)
        return layout_help(m_controls.layout());
    if (key == kPointerKey)
        return "The pointer is the flashlight and the cursor. Automatic follows whichever of the mouse and the right "
               "stick you really move. Gamepad only leaves the mouse out, Mouse only the stick.";
    if (key == kTiltKey)
        return "Whether the hand stays turned when you let go of the tilt, which puzzles need, or springs back.";
    if (key == kSpeedKey)
        return "How fast the stick moves the flashlight and the cursor.";
    return "Whether the gamepad shakes when the controller of the game would.";
}

void ControlsPage::update(Rml::Element* item, const std::string& key) const {
    std::string value;
    bool first = false;
    bool last = false;
    const auto ends = [&](int current, int count) {
        first = current == 0;
        last = current == count - 1;
    };
    if (key == kLayoutKey) {
        const int layout = static_cast<int>(m_controls.layout());
        value = kLayoutNames[static_cast<std::size_t>(layout)];
        ends(layout, 3);
    } else if (key == kPointerKey) {
        const int pointer = static_cast<int>(m_controls.pointer());
        value = kPointerNames[static_cast<std::size_t>(pointer)];
        ends(pointer, 3);
    } else if (key == kTiltKey) {
        const std::optional<bool> stays = m_controls.tilt_stays();
        value = !stays ? "Set in the file" : *stays ? "Stays" : "Springs back";
        ends(!stays ? -1 : *stays ? 0 : 1, 2);
    } else if (key == kSpeedKey) {
        const int speed = m_controls.pointer_speed();
        value = std::to_string(speed) + "%";
        first = speed <= kSpeedMin;
        last = speed >= kSpeedMax;
        if (Rml::Element* fill = item->QuerySelector(".fill"))
            fill->SetProperty("width", std::to_string(std::clamp(speed * 100 / kSpeedMax, 0, 100)) + "%");
    } else {
        value = m_controls.rumble() ? "On" : "Off";
        ends(m_controls.rumble() ? 1 : 0, 2);
    }
    item->SetClass("first", first);
    item->SetClass("last", last);
    item->QuerySelector(".value")->SetInnerRML(safe(value));
}

/** Tells the game about a change, or the player why there is none. */
void ControlsPage::finish(bool changed, const std::string& news) {
    if (changed)
        m_host.controls_changed();
    m_host.rebuild(false);
    if (!changed)
        m_host.ask("The controls were not changed", m_controls.error(), {{"Close", {}}});
    else if (!news.empty())
        m_host.notify(news);
}

void ControlsPage::set_layout(Layout layout) {
    finish(m_controls.set_layout(layout), {});
}

void ControlsPage::change(const std::string& key, int direction, bool wrap) {
    if (key == kLayoutKey) {
        const Layout now = m_controls.layout();
        const auto next = next_of(now == Layout::Custom ? -1 : static_cast<int>(now), 3, direction, wrap);
        if (!next)
            return;
        const Layout layout = static_cast<Layout>(*next);
        if (now == Layout::Custom)
            m_host.ask("Replace your own buttons?", "The gamepad goes back to the arrangement you choose.",
                       {{kLayoutNames[0], [this] { set_layout(Layout::Standard); }},
                        {kLayoutNames[1], [this] { set_layout(Layout::BackMotions); }},
                        {kLayoutNames[2], [this] { set_layout(Layout::BackTilt); }},
                        {"Cancel", {}}});
        else
            set_layout(layout);
    } else if (key == kPointerKey) {
        const PointerChoice now = m_controls.pointer();
        if (const auto next = next_of(now == PointerChoice::Custom ? -1 : static_cast<int>(now), 3, direction, wrap))
            finish(m_controls.set_pointer(static_cast<PointerChoice>(*next)), {});
    } else if (key == kTiltKey) {
        const std::optional<bool> now = m_controls.tilt_stays();
        if (const auto next = next_of(!now ? -1 : *now ? 0 : 1, 2, direction, wrap))
            finish(m_controls.set_tilt_stays(*next == 0), {});
    } else if (key == kSpeedKey) {
        const int now = m_controls.pointer_speed();
        const int step = direction > 0 ? now / kSpeedStep + 1 : (now + kSpeedStep - 1) / kSpeedStep - 1;
        const int next = std::clamp(step * kSpeedStep, kSpeedMin, kSpeedMax);
        if ((next - now) * direction > 0)
            finish(m_controls.set_pointer_speed(next), {});
    } else if (const auto next = next_of(m_controls.rumble() ? 1 : 0, 2, direction, wrap)) {
        finish(m_controls.set_rumble(*next == 1), {});
    }
}

bool ControlsPage::activate(const std::string& action, const std::string& argument) {
    if (!action.starts_with("controls-"))
        return false;
    if (action == "controls-gamepad") {
        show(View::Gamepad);
    } else if (action == "controls-keyboard") {
        show(View::Keyboard);
    } else if (action == "controls-back") {
        back();
    } else if (action == "controls-again") {
        m_controls.load();
        m_host.rebuild(true);
    } else if (action == "controls-action") {
        choose(argument);
    } else if (action == "controls-reset") {
        m_host.ask("Back to the defaults?", "Every button of this list goes back to where it was at first.",
                   {{"Back to the defaults",
                     [this] { finish(m_controls.reset(device()), "The buttons are back to the defaults."); }},
                    {"Cancel", {}}});
    }
    return true;
}

/** Asks what to do with the inputs of an action. */
void ControlsPage::choose(const std::string& target) {
    const std::vector<Input> now = m_controls.inputs(device(), target);
    std::vector<Answer> answers = {{"Change", [this, target] { capture(target, false); }}};
    if (!now.empty()) {
        if (target != kMotionButton && now.size() < kMostInputs)
            answers.push_back({"Add another", [this, target] { capture(target, true); }});
        answers.push_back({"Remove", [this, target] { finish(m_controls.set_inputs(device(), target, {}), {}); }});
    }
    answers.push_back({"Cancel", {}});
    m_host.ask(action_label(target), now.empty() ? "It has no button now." : "Now: " + names(now), std::move(answers),
               true);
}

void ControlsPage::capture(const std::string& target, bool add) {
    const bool gamepad = device() == Device::Gamepad;
    if (gamepad && !SDL_HasGamepad()) {
        m_host.notify("Connect a gamepad first.");
        return;
    }
    m_target = target;
    m_add = add;
    const std::string motion = gamepad && target != kMotionButton ? motion_button() : std::string();
    std::string text = gamepad ? "Press the button on the gamepad." : "Press the key or the mouse button.";
    if (!motion.empty())
        text += " For a pair, hold " + input_name(motion, m_style) + " and press the other one.";
    m_host.show_prompt(action_label(target), text + " Escape or a few seconds without a press change nothing.");
    m_capture.start(device(), motion);
}

bool ControlsPage::event(const SDL_Event& event) {
    return m_capture.event(event);
}

void ControlsPage::tick() {
    const CaptureState state = m_capture.poll(SDL_GetTicksNS());
    if (state == CaptureState::Idle || state == CaptureState::Waiting)
        return;
    m_host.show_prompt({}, {});
    if (state == CaptureState::Taken)
        captured(m_capture.input());
    else if (state == CaptureState::Refused)
        m_host.notify(input_name(m_capture.input().text, m_style) + " has a use of its own. Choose another key.");
    else
        m_host.notify("Nothing was changed.");
}

/**
 * Gives the action the input that was pressed. On the keyboard a key replaces only keys and a mouse button only mouse
 * buttons; an input in use is given only after a question.
 */
void ControlsPage::captured(const Input& input) {
    const Device where = device();
    const std::string target = m_target;
    const std::vector<Input> now = m_controls.inputs(where, target);
    std::vector<Input> wanted;
    for (const Input& entry : now) {
        const bool other_kind = where == Device::Keyboard && entry.text.substr(0, entry.text.find(':')) !=
                                                                 input.text.substr(0, input.text.find(':'));
        if (entry != input && (m_add || other_kind))
            wanted.push_back(entry);
    }
    wanted.push_back(input);
    const std::vector<std::string> users = m_controls.users(where, target, input);
    const std::string news = action_label(target) + ": " + name(input);
    if (users.empty()) {
        finish(m_controls.set_inputs(where, target, wanted), news);
        return;
    }
    if (users.front() == kMotionButton) {
        m_host.ask(name(input) + " is the motion button", "Give the motion button another place first.",
                   {{"Close", {}}});
        return;
    }
    std::string list;
    for (const std::string& user : users)
        list += (list.empty() ? "" : ", ") + action_label(user);
    std::vector<Answer> answers = {{"Swap", [this, where, target, wanted, input, news] {
                                        finish(m_controls.swap(where, target, wanted, input), news);
                                    }}};
    if (target != kMotionButton)
        answers.push_back({"Use it for both", [this, where, target, wanted, news] {
                               finish(m_controls.set_inputs(where, target, wanted), news);
                           }});
    answers.push_back({"Cancel", {}});
    m_host.ask(name(input) + " is in use", "It is the button for: " + list + ".", std::move(answers), true);
}

} // namespace launcher
