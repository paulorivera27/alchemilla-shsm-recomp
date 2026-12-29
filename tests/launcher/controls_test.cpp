// SPDX-License-Identifier: GPL-3.0-or-later
#include "controls.hpp"
#include "scratch.hpp"
#include "test_util.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

using namespace launcher;

namespace {

/** The inputs of an action as one text, layered ones with a plus in front. */
std::string shown(const Controls& controls, Device device, const char* target) {
    std::string text;
    for (const Input& input : controls.inputs(device, target))
        text += (text.empty() ? "" : " ") + std::string(input.layered ? "+" : "") + input.text;
    return text;
}

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

/** Every binding the game writes as a default is one the page knows, and every action is one of those. */
void test_table(const Scratch& scratch) {
    std::set<std::string> known{"layer"};
    for (const std::string_view target : control_targets()) {
        known.emplace(target);
        known.insert("layer." + std::string(target));
    }
    const std::set<std::string> settings = {"device", "channel",  "gamepad", "extension", "pointer",
                                            "filter", "roll_max", "rumble",  "roll_hold", "pointer_speed"};
    Controls controls(scratch / "table.ini");
    check(controls.set_rumble(false), "a missing file is written");
    std::ifstream in(controls.file());
    unsigned bindings = 0;
    for (std::string line; std::getline(in, line) && line != "#[gestures]";) {
        const std::size_t equals = line.find(" = ");
        if (line.size() < 2 || line[0] != '#' || line[1] == ' ' || line[1] == '[' || equals == std::string::npos)
            continue;
        const std::string key = line.substr(1, equals - 1);
        bindings++;
        check(known.count(key) || settings.count(key), "a default binding is known");
    }
    check(bindings > 60, "the defaults were found in the file");
    for (const Device device : {Device::Keyboard, Device::Gamepad})
        for (const Action& action : actions(device)) {
            check(known.count(std::string(action.target)), "an action is a target");
            check(action_label(action.target) == action.label, "an action has its label");
            check(action.target != "tilt" || device == Device::Keyboard, "a gamepad has no mouse to turn the hand");
        }
    check(shown(controls, Device::Keyboard, "tilt") == "key:Left Ctrl", "the key that turns the hand with the mouse");
    check(action_label("tilt") == "Turn with the mouse", "is on the page");
}

/** Reading changes nothing on the disk; a change touches its own line and leaves the others as they are. */
void test_lines(const Scratch& scratch) {
    const std::filesystem::path file = scratch / "lines.ini";
    const std::string text =
        "# mine\n\n[profile gamepad]\n  a = pad:east\n# note\nrumble = on\na = pad:west , pad:north\n"
        "roll_max = 120\n\n[gestures]\nshake.peak = 3\n";
    put(file, text);
    Controls controls(file);
    check(get(file) == text, "reading writes nothing");
    check(shown(controls, Device::Gamepad, "a") == "pad:west pad:north", "the last line counts");
    check(controls.set_inputs(Device::Gamepad, "a", {{"pad:north", false}}), "a binding is set");
    check(get(file) == "# mine\n\n[profile gamepad]\n# note\nrumble = on\na = pad:north\nroll_max = 120\n\n[gestures]\n"
                       "shake.peak = 3\n",
          "one line is left, in the place of the last");
    check(controls.set_inputs(Device::Gamepad, "b", {{"pad:east", false}, {"pad:west", true}}), "both kinds are set");
    check(has(get(file), "roll_max = 120\nb = pad:east\nlayer.b = pad:west\n\n[gestures]"),
          "new lines end the section");
    check(shown(controls, Device::Gamepad, "b") == "pad:east +pad:west", "layered ones come last");
    check(controls.set_inputs(Device::Gamepad, "b", {{"pad:rtrigger", false}}), "back to the default");
    check(!has(get(file), "b ="), "a default needs no line");
    check(controls.set_inputs(Device::Gamepad, "z", {}), "an action without an input");
    check(has(get(file), "z = none"), "nothing is written as none");
    check(controls.set_inputs(Device::Keyboard, "a", {{"key:Comma", false}}), "a section is added");
    check(has(get(file), "shake.peak = 3\n\n[profile keyboard]\na = key:Comma\n"), "at the end of the file");
    check(shown(Controls(file), Device::Keyboard, "a") == "key:Comma", "it is read again");
}

/** The file the game writes on its first start keeps its comments. */
void test_missing_file(const Scratch& scratch) {
    const std::filesystem::path file = scratch / "new" / "input.ini";
    Controls controls(file);
    check(controls.error().empty() && controls.layout() == Layout::Standard, "no file is the standard");
    check(!std::filesystem::exists(file), "nothing is written before a change");
    check(controls.set_pointer_speed(150), "the first change writes it");
    check(has(get(file), "#[profile keyboard]") && has(get(file), "\n[profile gamepad]\npointer_speed = 1.5\n"),
          "the defaults stay as comments");
    check(controls.pointer_speed() == 150, "the speed is taken");
}

void test_layouts(const Scratch& scratch) {
    Controls controls(scratch / "layouts.ini");
    check(controls.set_layout(Layout::BackTilt), "the arrangement for back buttons");
    check(controls.layout() == Layout::BackTilt, "it is recognised");
    check(shown(controls, Device::Gamepad, "roll.left") == "pad:lstick", "tilt left");
    check(shown(controls, Device::Gamepad, "roll.right") == "pad:rstick", "tilt right");
    check(shown(controls, Device::Gamepad, "gesture.shake") == "+pad:north", "shake for the right hand");
    for (const Action& action : actions(Device::Gamepad))
        for (const Input& input : controls.inputs(Device::Gamepad, action.target))
            check(controls.users(Device::Gamepad, action.target, input).empty(), "no button does two things");
    check(controls.set_layout(Layout::BackMotions) && controls.layout() == Layout::BackMotions, "motions on the back");
    check(shown(controls, Device::Gamepad, "gesture.shove") == "pad:rstick", "shove");
    check(shown(controls, Device::Gamepad, "roll.left").empty(), "nothing of the arrangement before is left");
    for (const Action& action : actions(Device::Gamepad))
        for (const Input& input : controls.inputs(Device::Gamepad, action.target))
            check((input == Input{"pad:rshoulder", false}) ==
                      !controls.users(Device::Gamepad, action.target, input).empty(),
                  "only taking hold is two buttons at once");
    check(controls.set_inputs(Device::Gamepad, "a", {{"pad:west", false}}), "one change");
    check(controls.layout() == Layout::Custom, "makes it custom");
    check(!controls.set_layout(Layout::Custom), "custom cannot be chosen");
    check(controls.set_layout(Layout::Standard) && controls.layout() == Layout::Standard, "back to the standard");
    check(!has(get(controls.file()), "\nlayer"), "the standard needs no lines");
    for (const Action& action : actions(Device::Gamepad))
        for (const Input& input : controls.inputs(Device::Gamepad, action.target))
            check(controls.users(Device::Gamepad, action.target, input).empty(), "no button does two things");
}

void test_settings(const Scratch& scratch) {
    Controls controls(scratch / "settings.ini");
    check(controls.pointer() == PointerChoice::Automatic, "automatic is the default");
    check(controls.set_pointer(PointerChoice::Gamepad) && controls.pointer() == PointerChoice::Gamepad, "gamepad only");
    check(has(get(controls.file()), "[profile keyboard]\npointer = none"), "the mouse has no pointer");
    check(controls.set_pointer(PointerChoice::Mouse) && controls.pointer() == PointerChoice::Mouse, "mouse only");
    check(controls.set_pointer(PointerChoice::Automatic) && controls.pointer() == PointerChoice::Automatic, "both");
    check(!controls.set_pointer(PointerChoice::Custom), "custom cannot be chosen");
    check(controls.rumble() && controls.set_rumble(false) && !controls.rumble(), "rumble off");
    check(controls.set_rumble(true) && controls.rumble(), "rumble on");
    check(controls.tilt_stays() == true && controls.set_tilt_stays(false) && controls.tilt_stays() == false, "springs");
    put(scratch / "mixed.ini", "[profile keyboard]\nroll_hold = off\n");
    check(!Controls(scratch / "mixed.ini").tilt_stays(), "the two profiles differ");
}

void test_users(const Scratch& scratch) {
    Controls controls(scratch / "users.ini");
    const Device pad = Device::Gamepad;
    check(controls.users(pad, "z", {"pad:south", false}) == std::vector<std::string>{"a"}, "a button in use");
    check(controls.users(pad, "z", {"pad:south", true}) == std::vector<std::string>{"gesture.pull"}, "as a pair");
    check(controls.users(pad, "a", {"pad:south", false}).empty(), "the action itself does not count");
    check(controls.users(pad, "z", {"pad:rshoulder", false}) == std::vector<std::string>{"layer"}, "the motion button");
    check(controls.users(pad, "layer", {"pad:south", false}) == std::vector<std::string>{"a", "gesture.pull"},
          "the motion button shares nothing");
    check(controls.swap(pad, "z", {{"pad:south", false}}, {"pad:south", false}), "swap");
    check(shown(controls, pad, "z") == "pad:south" && shown(controls, pad, "a") == "pad:ltrigger", "both have changed");
    check(controls.swap(pad, "layer", {{"pad:lshoulder", false}}, {"pad:lshoulder", false}), "swap the motion button");
    check(shown(controls, pad, "layer") == "pad:lshoulder" && shown(controls, pad, "c") == "pad:rshoulder", "swapped");
    check(shown(controls, pad, "gesture.repeat").empty(), "a pair with itself is gone");
    check(controls.reset(pad) && controls.layout() == Layout::Standard, "reset");
    const Device keys = Device::Keyboard;
    check(controls.swap(keys, "z", {{"key:Space", false}}, {"key:Space", false}), "swap on the keyboard");
    check(shown(controls, keys, "a") == "mouse:left key:Q", "the other input of the action stays");
    check(controls.reset(keys) && shown(controls, keys, "a") == "mouse:left key:Space", "reset the keyboard");
}

/** An input is used once by an action, however it is written. */
void test_same_input(const Scratch& scratch) {
    const Device keys = Device::Keyboard;
    put(scratch / "case.ini", "[profile keyboard]\na = key:space\nc = key:E, key:Q\n");
    Controls controls(scratch / "case.ini");
    check(controls.users(keys, "z", {"key:Space", false}) == std::vector<std::string>{"a"}, "capitals do not matter");
    check(controls.swap(keys, "z", {{"key:E", false}}, {"key:E", false}), "swap with an action that has both");
    check(shown(controls, keys, "z") == "key:E" && shown(controls, keys, "c") == "key:Q", "nothing twice");
}

/** What someone else wrote in the meantime is not lost. */
void test_foreign_change(const Scratch& scratch) {
    const std::filesystem::path file = scratch / "foreign.ini";
    put(file, "[profile gamepad]\na = pad:east\n");
    Controls controls(file);
    const std::string edited = "[profile gamepad]\na = pad:west\nroll_max = 45\n";
    put(file, edited);
    check(!controls.set_rumble(false) && controls.readable() && !controls.error().empty(), "the change is refused");
    check(get(file) == edited && shown(controls, Device::Gamepad, "a") == "pad:west", "and the file read again");
    check(controls.set_rumble(false) && get(file) == edited + "rumble = off\n", "then it is made");
}

/** What cannot be changed safely is refused, and the file stays as it is. */
void test_refusals(const Scratch& scratch) {
    const std::filesystem::path classic = scratch / "classic.ini";
    put(classic, "[profile gamepad]\nextension = classic\n");
    Controls controls(classic);
    check(!controls.usable(Device::Gamepad) && controls.usable(Device::Keyboard), "another controller is not shown");
    check(!controls.set_rumble(false) && !controls.error().empty(), "nor changed");
    check(get(classic) == "[profile gamepad]\nextension = classic\n", "the file is as it was");
    const std::filesystem::path odd = scratch / "odd.ini";
    put(odd, "[profile gamepad]\n");
    Controls broken(odd);
    check(!broken.set_inputs(Device::Gamepad, "a", {{"pad:nothing", false}}), "an unknown input is refused");
    check(shown(broken, Device::Gamepad, "a") == "pad:south" && get(odd) == "[profile gamepad]\n", "nothing changed");
    const std::filesystem::path folder = scratch / "folder.ini";
    std::filesystem::create_directories(folder);
    Controls unreadable(folder);
    check(!unreadable.error().empty() && !unreadable.set_rumble(false), "what cannot be read is not written");
    put(scratch / "big.ini", std::string(70000, '#'));
    check(!Controls(scratch / "big.ini").set_rumble(false), "nor is a file too large for the game");
    check(!Controls({}).set_rumble(false), "nor is no file at all");
    const std::filesystem::path locked = scratch / "locked" / "input.ini";
    put(locked, "");
    Controls fixed(locked);
    if (geteuid() != 0) {
        chmod(locked.parent_path().c_str(), 0500);
        check(!fixed.set_rumble(false) && fixed.rumble(), "a failed write changes nothing");
        chmod(locked.parent_path().c_str(), 0700);
    }
    std::filesystem::create_symlink(locked, scratch / "link.ini");
    check(Controls(scratch / "link.ini").set_rumble(false), "a link is followed");
    check(std::filesystem::is_symlink(scratch / "link.ini") && has(get(locked), "rumble = off"), "and stays a link");
}

void test_names() {
    check(input_name("pad:south", PadStyle::Xbox) == "A", "Xbox");
    check(input_name("pad:south", PadStyle::PlayStation) == "Cross", "PlayStation");
    check(input_name("pad:south", PadStyle::Swapped) == "B", "swapped letters");
    check(input_name("key:Left Shift", PadStyle::Xbox) == "Left Shift", "a key");
    check(input_name("mouse:right", PadStyle::Xbox) == "Right click", "a mouse button");
    check(pad_style(SDL_GAMEPAD_TYPE_PS5) == PadStyle::PlayStation, "a PlayStation gamepad");
    check(pad_style(SDL_GAMEPAD_TYPE_XBOXONE) == PadStyle::Xbox, "an Xbox gamepad");
}

} // namespace

int main() {
    const Scratch scratch;
    test_table(scratch);
    test_lines(scratch);
    test_missing_file(scratch);
    test_layouts(scratch);
    test_settings(scratch);
    test_users(scratch);
    test_same_input(scratch);
    test_foreign_change(scratch);
    test_refusals(scratch);
    test_names();
    return test_finish("launcher controls: ok");
}
