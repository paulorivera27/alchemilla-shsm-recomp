// SPDX-License-Identifier: GPL-3.0-or-later
#include "controls.hpp"

#include "paths.hpp"

#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <system_error>

namespace launcher {

namespace {

constexpr std::string_view kLayerPrefix = "layer.";
constexpr std::string_view kBlanks = " \t\r";
constexpr std::size_t kLargestFile = 65536;

constexpr auto kTargets = std::to_array<std::string_view>({"a",
                                                           "b",
                                                           "one",
                                                           "two",
                                                           "plus",
                                                           "minus",
                                                           "home",
                                                           "up",
                                                           "down",
                                                           "left",
                                                           "right",
                                                           "z",
                                                           "c",
                                                           "stick",
                                                           "stick.up",
                                                           "stick.down",
                                                           "stick.left",
                                                           "stick.right",
                                                           "gesture.push",
                                                           "gesture.pull",
                                                           "gesture.left",
                                                           "gesture.right",
                                                           "gesture.down",
                                                           "gesture.repeat",
                                                           "gesture.grab",
                                                           "gesture.shake",
                                                           "gesture.twist",
                                                           "gesture.shove",
                                                           "gesture.flick",
                                                           "roll.left",
                                                           "roll.right",
                                                           "roll",
                                                           "roll.center",
                                                           "pitch.up",
                                                           "pitch.down",
                                                           "pitch",
                                                           "tilt",
                                                           "pointer.recenter"});

constexpr auto kSettings = std::to_array<std::string_view>({"pointer", "pointer_speed", "rumble", "roll_hold"});

constexpr auto kActions = std::to_array<Action>({
    {kMotionButton, ActionGroup::Motions, "Motion button",
     "Does nothing by itself. Hold it and press the other button of a combination shown below. While you hold it, the "
     "right stick turns and tilts your hand."},
    {"stick.up", ActionGroup::Buttons, "Walk forward", ""},
    {"stick.down", ActionGroup::Buttons, "Walk back", "With Run: turn around quickly."},
    {"stick.left", ActionGroup::Buttons, "Walk left", ""},
    {"stick.right", ActionGroup::Buttons, "Walk right", ""},
    {"a", ActionGroup::Buttons, "Confirm, use",
     "The Remote's A button. Hold it together with Look closer to grab things."},
    {"b", ActionGroup::Buttons, "Look closer", "The Remote's B button. Hold it."},
    {"z", ActionGroup::Buttons, "Run", "The Nunchuk's Z button. Hold it."},
    {"c", ActionGroup::Buttons, "Light a flare", "The Nunchuk's C button."},
    {"plus", ActionGroup::Buttons, "Flashlight on or off", "The Remote's + button."},
    {"minus", ActionGroup::Buttons, "Phone, go back", "The Remote's - button."},
    {"up", ActionGroup::Buttons, "Up, dial a number", "The Remote's directional pad."},
    {"down", ActionGroup::Buttons, "Down, look behind", "The Remote's directional pad."},
    {"left", ActionGroup::Buttons, "Left, map", "The Remote's directional pad."},
    {"right", ActionGroup::Buttons, "Right, camera", "The Remote's directional pad."},
    {"one", ActionGroup::Buttons, "Pause", "The Remote's 1 button."},
    {"two", ActionGroup::Buttons, "Delete", "The Remote's 2 button."},
    {"home", ActionGroup::Buttons, "HOME", "The Remote's HOME button."},
    {"pointer.recenter", ActionGroup::Buttons, "Center the pointer", "Only when the stick moves the pointer."},
    {"gesture.shove", ActionGroup::Motions, "Shove",
     "Throws off a pursuer that is holding you. Push the walking stick or keys towards the pursuer and press this; "
     "without a direction, you shove forward."},
    {"gesture.flick", ActionGroup::Motions, "Shove with the mouse",
     "The same shove with the mouse: hold this and flick the mouse towards the pursuer."},
    {"gesture.shake", ActionGroup::Motions, "Shake the left hand",
     "Shakes the Nunchuk. Hold it while you run past something you can knock over to block the way behind you."},
    {"roll.left", ActionGroup::Motions, "Tilt left",
     "Turns your right hand like a key in a lock, for things you have to turn or tip over. Hold it."},
    {"roll.right", ActionGroup::Motions, "Tilt right", "The same, to the other side."},
    {"tilt", ActionGroup::Motions, "Turn with the mouse",
     "Hold this and move the mouse: sideways turns your right hand, up and down tilts it. Useful for looking at "
     "objects from all sides."},
    {"roll.center", ActionGroup::Motions, "Straighten the hand", "Turns the hand back to its normal position."},
    {"pitch.up", ActionGroup::Extra, "Tilt up", "Raises the front of your right hand. Hold it."},
    {"pitch.down", ActionGroup::Extra, "Tilt down", "Lowers the front of your right hand. Hold it."},
    {"gesture.push", ActionGroup::Extra, "Shove forward", "Shoves in this direction, wherever the stick points."},
    {"gesture.pull", ActionGroup::Extra, "Shove back", "Shoves in this direction, wherever the stick points."},
    {"gesture.left", ActionGroup::Extra, "Shove left", "Shoves in this direction, wherever the stick points."},
    {"gesture.right", ActionGroup::Extra, "Shove right", "Shoves in this direction, wherever the stick points."},
    {"gesture.twist", ActionGroup::Extra, "Quick twist", "Quickly turns your right hand and back again."},
    {"gesture.down", ActionGroup::Extra, "Pull down", "Moves your right hand down sharply."},
    {"gesture.repeat", ActionGroup::Extra, "Back and forth", "Moves your right hand back and forth. Hold it."},
    {"gesture.grab", ActionGroup::Extra, "Pull close", "Pulls your right hand towards you sharply."},
});

using Difference = std::pair<std::string_view, std::string_view>;

/** What Layout::BackMotions binds differently from the standard. */
constexpr auto kBackMotions = std::to_array<Difference>({
    {"layer", "pad:lstick"},
    {"a", "pad:south, pad:rshoulder"},
    {"b", "pad:east, pad:rtrigger, pad:rshoulder"},
    {"gesture.shove", "pad:rstick"},
    {"gesture.shake", "none"},
    {"layer.gesture.shake", "pad:rshoulder"},
    {"layer.gesture.twist", "none"},
    {"layer.roll.center", "pad:rstick"},
    {"pointer.recenter", "none"},
});

/** What Layout::BackTilt binds differently from the standard. */
constexpr auto kBackTilt = std::to_array<Difference>({
    {"roll.left", "pad:lstick"},
    {"roll.right", "pad:rstick"},
    {"gesture.shake", "none"},
    {"layer.gesture.shake", "pad:north"},
    {"layer.gesture.push", "none"},
    {"layer.gesture.twist", "none"},
    {"pointer.recenter", "none"},
});

/** What an arrangement binds differently from the standard. */
std::span<const Difference> differences(Layout layout) {
    if (layout == Layout::BackMotions)
        return kBackMotions;
    return layout == Layout::BackTilt ? std::span<const Difference>(kBackTilt) : std::span<const Difference>();
}

/** An input of the gamepad and its names in the order of PadStyle. */
struct PadName {
    std::string_view text;
    std::array<std::string_view, 3> names;
};

constexpr auto kPadNames = std::to_array<PadName>({
    {"south", {"A", "Cross", "B"}},
    {"east", {"B", "Circle", "A"}},
    {"west", {"X", "Square", "Y"}},
    {"north", {"Y", "Triangle", "X"}},
    {"back", {"- (View)", "Create", "-"}},
    {"guide", {"Guide", "PS", "Home"}},
    {"start", {"+ (Menu)", "Options", "+"}},
    {"lstick", {"Left stick click (L3)", "L3", "Left stick click"}},
    {"rstick", {"Right stick click (R3)", "R3", "Right stick click"}},
    {"lshoulder", {"LB", "L1", "L"}},
    {"rshoulder", {"RB", "R1", "R"}},
    {"ltrigger", {"LT", "L2", "ZL"}},
    {"rtrigger", {"RT", "R2", "ZR"}},
    {"dpup", {"D-pad up", "D-pad up", "D-pad up"}},
    {"dpdown", {"D-pad down", "D-pad down", "D-pad down"}},
    {"dpleft", {"D-pad left", "D-pad left", "D-pad left"}},
    {"dpright", {"D-pad right", "D-pad right", "D-pad right"}},
});

std::string_view trim(std::string_view text) {
    const std::size_t first = text.find_first_not_of(kBlanks);
    return first == std::string_view::npos ? std::string_view{}
                                           : text.substr(first, text.find_last_not_of(kBlanks) - first + 1);
}

/** Whether two inputs of the bindings file are the same; the game does not care about capital letters either. */
bool same_text(const std::string& a, const std::string& b) {
    return SDL_strcasecmp(a.c_str(), b.c_str()) == 0;
}

/** The name of a device's profile. */
std::string_view profile_name(Device device) {
    return device == Device::Keyboard ? "keyboard" : "gamepad";
}

/** The inputs of a binding key as the bindings file lists them; "none" without any. */
std::string binding(const HostProfile& profile, const std::string& key) {
    char text[1024];
    return host_binding_text(&profile, key.c_str(), text, sizeof(text)) ? text : "none";
}

/** Splits a list of inputs. */
std::vector<std::string> split(std::string_view list) {
    std::vector<std::string> parts;
    while (list != "none" && !list.empty()) {
        const std::size_t comma = list.find(',');
        parts.emplace_back(trim(list.substr(0, comma)));
        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    }
    return parts;
}

/** Every binding key of a profile: the motion button, the targets and the targets with the motion button held. */
const std::vector<std::string>& binding_keys() {
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> list{std::string(kMotionButton)};
        for (const std::string_view target : kTargets) {
            list.emplace_back(target);
            list.push_back(std::string(kLayerPrefix) + std::string(target));
        }
        return list;
    }();
    return keys;
}

/** What the page can change of a profile, by key, as the bindings file writes it. */
std::map<std::string, std::string> values(const HostProfile& profile) {
    static constexpr std::array<const char*, 4> pointers = {"mouse", "rstick", "lstick", "none"};
    std::map<std::string, std::string> result;
    for (const std::string& key : binding_keys())
        result[key] = binding(profile, key);
    char speed[32];
    std::snprintf(speed, sizeof(speed), "%g", static_cast<double>(profile.pointer_speed));
    const std::array<std::string, kSettings.size()> settings = {
        pointers[profile.pointer], speed, profile.rumble ? "on" : "off", profile.roll_hold ? "on" : "off"};
    for (std::size_t i = 0; i < kSettings.size(); i++)
        result[std::string(kSettings[i])] = settings[i];
    return result;
}

/** The text of the file the game writes when there is none. */
std::string default_text() {
    HostConfig config;
    host_config_defaults(&config);
    char* text = nullptr;
    std::size_t size = 0;
    FILE* out = open_memstream(&text, &size);
    if (!out)
        return {};
    host_config_write(&config, out);
    std::fclose(out);
    const std::unique_ptr<char, void (*)(void*)> owner(text, std::free);
    return std::string(text, size);
}

/** Splits text into lines without their ends; a last line without an end counts. */
std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return lines;
}

/** The first and one past the last line below a profile's active header; empty when there is none. */
std::optional<std::pair<std::size_t, std::size_t>> find_section(const std::vector<std::string>& lines,
                                                                std::string_view name) {
    std::optional<std::size_t> first;
    for (std::size_t i = 0; i < lines.size(); i++) {
        const std::string_view line = trim(lines[i]);
        if (line.empty() || line.front() != '[')
            continue;
        if (first)
            return std::pair{*first, i};
        const std::string_view inner = trim(line.substr(1, line.find(']') - 1));
        if (line.back() == ']' && inner.starts_with("profile ") && trim(inner.substr(8)) == name)
            first = i + 1;
    }
    return first ? std::optional(std::pair{*first, lines.size()}) : std::nullopt;
}

/** The key of a line that sets something; empty for any other line. */
std::string_view key_of(std::string_view line) {
    line = trim(line);
    const std::size_t equals = line.find('=');
    if (line.empty() || line.front() == '#' || line.front() == ';' || equals == std::string_view::npos)
        return {};
    return trim(line.substr(0, equals));
}

/**
 * Sets key in a profile's section, in the place of the last line that did, or takes its lines out when there is no
 * value. A missing section is added at the end of the text.
 */
void edit_lines(std::vector<std::string>& lines, std::string_view name, const std::string& key,
                const std::optional<std::string>& value) {
    auto section = find_section(lines, name);
    if (!section) {
        if (!value)
            return;
        if (!lines.empty() && !trim(lines.back()).empty())
            lines.emplace_back();
        lines.push_back("[profile " + std::string(name) + "]");
        section = std::pair{lines.size(), lines.size()};
    }
    const auto at = [&](std::size_t index) { return lines.begin() + static_cast<std::ptrdiff_t>(index); };
    std::optional<std::size_t> kept;
    for (std::size_t i = section->second; i-- > section->first;) {
        if (key_of(lines[i]) != key)
            continue;
        if (value && !kept) {
            lines[i] = key + " = " + *value;
            kept = i;
        } else {
            lines.erase(at(i));
        }
    }
    if (!value || kept)
        return;
    std::size_t end = section->second;
    while (end > section->first && trim(lines[end - 1]).empty())
        end--;
    lines.insert(at(end), key + " = " + *value);
}

} // namespace

bool Input::operator==(const Input& other) const {
    return layered == other.layered && same_text(text, other.text);
}

std::vector<Action> actions(Device device) {
    std::vector<Action> list;
    for (const Action& action : kActions) {
        const bool keyboard_only =
            action.target.starts_with("stick.") || action.target == "gesture.flick" || action.target == "tilt";
        const bool gamepad_only = action.target == kMotionButton;
        if (!(device == Device::Keyboard ? gamepad_only : keyboard_only))
            list.push_back(action);
    }
    return list;
}

std::string action_label(std::string_view target) {
    for (const Action& action : kActions)
        if (action.target == target)
            return std::string(action.label);
    return std::string(target);
}

std::span<const std::string_view> control_targets() {
    return kTargets;
}

PadStyle pad_style(SDL_GamepadType type) {
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return PadStyle::PlayStation;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return PadStyle::Swapped;
    default:
        return PadStyle::Xbox;
    }
}

std::string input_name(std::string_view text, PadStyle style) {
    const std::size_t colon = text.find(':');
    const std::string_view kind = text.substr(0, colon);
    const std::string name(colon == std::string_view::npos ? text : text.substr(colon + 1));
    if (kind == "mouse") {
        static const std::map<std::string, std::string> buttons = {{"left", "Left click"},
                                                                   {"right", "Right click"},
                                                                   {"middle", "Middle click"},
                                                                   {"x1", "Mouse button 4"},
                                                                   {"x2", "Mouse button 5"}};
        const auto found = buttons.find(name);
        return found == buttons.end() ? name : found->second;
    }
    if (kind == "pad")
        for (const PadName& entry : kPadNames)
            if (entry.text == name)
                return std::string(entry.names[static_cast<std::size_t>(style)]);
    return name;
}

Controls::Controls(std::filesystem::path file) : m_file(std::move(file)) {
    host_config_defaults(&m_defaults);
    load();
}

bool Controls::fail(std::string reason) {
    m_error = std::move(reason);
    return false;
}

/** The text of the file, or of the one the game would write when there is none; empty with an error() on failure. */
std::optional<std::string> Controls::read() {
    if (m_file.empty()) {
        fail("Your home folder could not be found, so controls cannot be saved.");
        return std::nullopt;
    }
    std::error_code error;
    const bool exists = std::filesystem::exists(m_file, error);
    if (!exists && !error)
        return default_text();
    std::ifstream in;
    if (std::filesystem::is_regular_file(m_file, error))
        in.open(m_file, std::ios::binary);
    std::string text(std::istreambuf_iterator<char>(in), {});
    if (!in.is_open() || in.bad()) {
        fail(m_file.string() + " cannot be read.");
        return std::nullopt;
    }
    if (text.size() > kLargestFile || text.find('\0') != std::string::npos) {
        fail(m_file.string() + " is not a controls file.");
        return std::nullopt;
    }
    return text;
}

bool Controls::load() {
    const std::optional<std::string> text = read();
    m_readable = text.has_value();
    m_text = text.value_or("");
    m_config = m_defaults;
    if (!text)
        return false;
    host_config_parse(&m_config, m_text.c_str(), nullptr);
    m_error.clear();
    return true;
}

const HostProfile* Controls::profile(Device device) const {
    const std::string_view name = profile_name(device);
    for (std::uint32_t i = 0; i < m_config.profile_count; i++)
        if (name == m_config.profiles[i].name)
            return &m_config.profiles[i];
    return nullptr;
}

bool Controls::usable(Device device) const {
    const HostProfile* found = profile(device);
    const HostProfile& standard = m_defaults.profiles[static_cast<std::size_t>(device)];
    return found && found->device == standard.device && found->extension == standard.extension;
}

std::vector<Input> Controls::inputs(Device device, std::string_view target) const {
    std::vector<Input> result;
    const HostProfile* found = profile(device);
    if (!found)
        return result;
    for (std::string& text : split(binding(*found, std::string(target))))
        result.push_back({std::move(text), false});
    if (target != kMotionButton)
        for (std::string& text : split(binding(*found, std::string(kLayerPrefix) + std::string(target))))
            result.push_back({std::move(text), true});
    return result;
}

std::vector<std::string> Controls::users(Device device, std::string_view target, const Input& input) const {
    std::vector<std::string> result;
    std::vector<std::string_view> all{kMotionButton};
    all.insert(all.end(), kTargets.begin(), kTargets.end());
    for (const std::string_view other : all) {
        if (other == target)
            continue;
        const bool any_way = other == kMotionButton || target == kMotionButton;
        for (const Input& used : inputs(device, other)) {
            if (same_text(used.text, input.text) && (any_way || used.layered == input.layered)) {
                result.emplace_back(other);
                break;
            }
        }
    }
    return result;
}

Layout Controls::layout() const {
    const HostProfile* found = profile(Device::Gamepad);
    if (!found)
        return Layout::Custom;
    const HostProfile& standard = m_defaults.profiles[static_cast<std::size_t>(Device::Gamepad)];
    for (const Layout layout : {Layout::Standard, Layout::BackMotions, Layout::BackTilt}) {
        std::map<std::string, std::string> wanted;
        for (const std::string& key : binding_keys())
            wanted[key] = binding(standard, key);
        for (const auto& [key, value] : differences(layout))
            wanted[std::string(key)] = value;
        if (std::all_of(wanted.begin(), wanted.end(),
                        [&](const auto& entry) { return binding(*found, entry.first) == entry.second; }))
            return layout;
    }
    return Layout::Custom;
}

PointerChoice Controls::pointer() const {
    const HostProfile* keyboard = profile(Device::Keyboard);
    const HostProfile* gamepad = profile(Device::Gamepad);
    if (!keyboard || !gamepad)
        return PointerChoice::Custom;
    const bool stick = gamepad->pointer == HOST_POINTER_RSTICK || gamepad->pointer == HOST_POINTER_LSTICK;
    if (keyboard->pointer == HOST_POINTER_MOUSE && stick)
        return PointerChoice::Automatic;
    if (keyboard->pointer == HOST_POINTER_NONE && stick)
        return PointerChoice::Gamepad;
    if (keyboard->pointer == HOST_POINTER_MOUSE && gamepad->pointer == HOST_POINTER_NONE)
        return PointerChoice::Mouse;
    return PointerChoice::Custom;
}

int Controls::pointer_speed() const {
    const HostProfile* found = profile(Device::Gamepad);
    return found ? static_cast<int>(std::lround(found->pointer_speed * 100.0f)) : 100;
}

bool Controls::rumble() const {
    const HostProfile* found = profile(Device::Gamepad);
    return found && found->rumble;
}

std::optional<bool> Controls::tilt_stays() const {
    const HostProfile* keyboard = profile(Device::Keyboard);
    const HostProfile* gamepad = profile(Device::Gamepad);
    if (!keyboard || !gamepad || keyboard->roll_hold != gamepad->roll_hold)
        return std::nullopt;
    return keyboard->roll_hold;
}

/** The edits that give target exactly these inputs; a list equal to the default takes the line out. */
std::vector<Controls::Edit> Controls::binding_edits(Device device, std::string_view target,
                                                    const std::vector<Input>& inputs) const {
    const HostProfile& standard = m_defaults.profiles[static_cast<std::size_t>(device)];
    std::vector<Edit> edits;
    for (const bool layered : {false, true}) {
        if (layered && target == kMotionButton)
            continue;
        std::string list;
        for (const Input& input : inputs)
            if (input.layered == layered)
                list += (list.empty() ? "" : ", ") + input.text;
        if (list.empty())
            list = "none";
        const std::string key = (layered ? std::string(kLayerPrefix) : "") + std::string(target);
        edits.push_back({device, key, list == binding(standard, key) ? std::nullopt : std::optional(list)});
    }
    return edits;
}

/**
 * Applies the edits to the text and writes it, once the game's own reader has confirmed that they and nothing else
 * change what the text means.
 */
bool Controls::change(const std::vector<Edit>& edits) {
    if (!m_readable)
        return false;
    const std::optional<std::string> present = read();
    if (present != m_text) {
        if (load())
            fail(m_file.string() +
                 " was changed by another program and has been loaded again. Please repeat your change.");
        return false;
    }
    std::vector<std::string> lines = lines_of(m_text);
    std::array<std::map<std::string, std::string>, 2> wanted;
    for (const Device device : {Device::Keyboard, Device::Gamepad})
        if (const HostProfile* found = profile(device))
            wanted[static_cast<std::size_t>(device)] = values(*found);
    for (const Edit& edit : edits) {
        const std::size_t index = static_cast<std::size_t>(edit.device);
        if (!usable(edit.device))
            return fail(m_file.string() + " has settings for this device that can only be changed in the file itself.");
        edit_lines(lines, profile_name(edit.device), edit.key, edit.value);
        wanted[index][edit.key] = edit.value ? *edit.value : values(m_defaults.profiles[index])[edit.key];
    }
    std::string text;
    for (const std::string& line : lines)
        text += line + "\n";
    HostConfig config;
    const std::uint32_t before = host_config_parse(&config, m_text.c_str(), nullptr);
    if (text.size() > kLargestFile || host_config_parse(&config, text.c_str(), nullptr) > before)
        return fail("The change cannot be written into " + m_file.string() + ".");
    const HostConfig previous = m_config;
    m_config = config;
    for (const Device device : {Device::Keyboard, Device::Gamepad}) {
        const HostProfile* found = profile(device);
        if (found && values(*found) == wanted[static_cast<std::size_t>(device)])
            continue;
        m_config = previous;
        return fail("The change cannot be written into " + m_file.string() + ".");
    }
    std::string reason;
    std::error_code error;
    const std::filesystem::path target = std::filesystem::weakly_canonical(m_file, error);
    if (!write_file(error ? m_file : target, text, reason)) {
        m_config = previous;
        return fail(m_file.string() + " cannot be written: " + reason);
    }
    m_text = std::move(text);
    m_error.clear();
    return true;
}

bool Controls::set_inputs(Device device, std::string_view target, const std::vector<Input>& inputs) {
    return change(binding_edits(device, target, inputs));
}

bool Controls::swap(Device device, std::string_view target, const std::vector<Input>& inputs, const Input& input) {
    std::vector<Input> old = this->inputs(device, target);
    std::erase_if(old, [&](const Input& entry) {
        return entry == input || std::find(inputs.begin(), inputs.end(), entry) != inputs.end();
    });
    std::vector<Edit> edits = binding_edits(device, target, inputs);
    for (const std::string& user : users(device, target, input)) {
        const bool any_way = target == kMotionButton;
        std::vector<Input> left = this->inputs(device, user);
        std::erase_if(left, [&](const Input& entry) {
            return same_text(entry.text, input.text) && (any_way || entry.layered == input.layered);
        });
        for (const Input& entry : old)
            if (std::find(left.begin(), left.end(), entry) == left.end())
                left.push_back(entry);
        old.clear();
        for (Edit& edit : binding_edits(device, user, left))
            edits.push_back(std::move(edit));
    }
    return change(edits);
}

bool Controls::set_layout(Layout layout) {
    if (layout == Layout::Custom)
        return fail("This layout cannot be chosen.");
    std::vector<Edit> edits;
    for (const std::string& key : binding_keys())
        edits.push_back({Device::Gamepad, key, std::nullopt});
    for (const auto& [key, value] : differences(layout))
        edits.push_back({Device::Gamepad, std::string(key), std::string(value)});
    return change(edits);
}

bool Controls::set_pointer(PointerChoice choice) {
    if (choice == PointerChoice::Custom)
        return fail("This option cannot be chosen.");
    const auto part = [](Device device, bool off) {
        return Edit{device, "pointer", off ? std::optional<std::string>("none") : std::nullopt};
    };
    return change({part(Device::Keyboard, choice == PointerChoice::Gamepad),
                   part(Device::Gamepad, choice == PointerChoice::Mouse)});
}

bool Controls::set_pointer_speed(int percent) {
    char text[32];
    std::snprintf(text, sizeof(text), "%g", percent / 100.0);
    return change(
        {{Device::Gamepad, "pointer_speed", percent == 100 ? std::nullopt : std::optional<std::string>(text)}});
}

bool Controls::set_rumble(bool on) {
    return change({{Device::Gamepad, "rumble", on ? std::nullopt : std::optional<std::string>("off")}});
}

bool Controls::set_tilt_stays(bool stays) {
    const std::optional<std::string> value = stays ? std::nullopt : std::optional<std::string>("off");
    return change({{Device::Keyboard, "roll_hold", value}, {Device::Gamepad, "roll_hold", value}});
}

bool Controls::reset(Device device) {
    if (device == Device::Gamepad)
        return set_layout(Layout::Standard);
    std::vector<Edit> edits;
    for (const std::string& key : binding_keys())
        edits.push_back({device, key, std::nullopt});
    return change(edits);
}

} // namespace launcher
