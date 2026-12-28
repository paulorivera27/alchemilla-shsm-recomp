// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The controls the Controls page shows and changes: the profiles "keyboard" and "gamepad" of the bindings file
 * (README, "Bindings file"). Only the lines of a changed setting or binding are touched; the rest of the file stays.
 */
#pragma once

#include "host_input.h"

#include <SDL3/SDL_gamepad.h>

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

/** The two profiles the page changes. */
enum class Device { Keyboard, Gamepad };

/** The parts of the list of actions. */
enum class ActionGroup { Buttons, Motions, Extra };

/** Something the player can do: the target of the bindings file and how the page explains it. */
struct Action {
    std::string_view target;
    ActionGroup group;
    std::string_view label;
    std::string_view hint;
};

/** One input of an action as the bindings file names it; layered means together with the held motion button. */
struct Input {
    std::string text;
    bool layered = false;
    bool operator==(const Input& other) const;
};

/**
 * The arrangements of the gamepad's buttons. The two in the middle are for a gamepad whose back buttons act as the
 * stick clicks: they make the motions, or tilt the hand.
 */
enum class Layout { Standard, BackMotions, BackTilt, Custom };

/** What moves the pointer; Custom is a combination only the file can hold. */
enum class PointerChoice { Automatic, Gamepad, Mouse, Custom };

/** How the buttons of a gamepad are printed; Swapped has A and B, X and Y the other way round than Xbox. */
enum class PadStyle { Xbox, PlayStation, Swapped };

/** The target name of the motion button. */
inline constexpr std::string_view kMotionButton = "layer";

/** The actions a device has inputs for, in the order the page shows them. */
std::vector<Action> actions(Device device);

/** The label of a target; the target itself when the page does not show it. */
std::string action_label(std::string_view target);

/** Every target of the bindings file the two profiles use, without the Classic Controller's. */
std::span<const std::string_view> control_targets();

/** The way the buttons of a gamepad of this type are printed. */
PadStyle pad_style(SDL_GamepadType type);

/** The text shown for an input of the bindings file, such as "Left Shift", "Right click" or "LT". */
std::string input_name(std::string_view text, PadStyle style);

class Controls {
  public:
    /** Reads file; when it does not exist, the defaults count and the first change writes it. */
    explicit Controls(std::filesystem::path file);

    /** Reads the file again; after a failure nothing can be changed and error() says why. */
    bool load();

    const std::filesystem::path& file() const { return m_file; }
    /** Whether the file could be read; without that nothing can be changed. */
    bool readable() const { return m_readable; }
    /** Why the last load or change failed. */
    const std::string& error() const { return m_error; }

    /** False when the file gives the profile another device or controller, which the page cannot show. */
    bool usable(Device device) const;

    /** The inputs of a target, the layered ones last. */
    std::vector<Input> inputs(Device device, std::string_view target) const;

    /** The other targets that use the input in the same way; the motion button shares nothing with any of them. */
    std::vector<std::string> users(Device device, std::string_view target, const Input& input) const;

    Layout layout() const;
    PointerChoice pointer() const;
    /** The speed of the stick pointer in percent of the default. */
    int pointer_speed() const;
    bool rumble() const;
    /** Whether a tilt stays where it was left; empty when the two profiles differ. */
    std::optional<bool> tilt_stays() const;

    /**
     * Each of these writes the file; false changes nothing, and error() says why. A file that someone else changed
     * since it was read is read again instead.
     */
    bool set_inputs(Device device, std::string_view target, const std::vector<Input>& inputs);
    /** Gives target the inputs and takes input from every other user of it; the first of them gets what target had. */
    bool swap(Device device, std::string_view target, const std::vector<Input>& inputs, const Input& input);
    /** Arranges the gamepad's buttons; Custom is no arrangement and is refused. */
    bool set_layout(Layout layout);
    /** Custom is refused. */
    bool set_pointer(PointerChoice choice);
    bool set_pointer_speed(int percent);
    bool set_rumble(bool on);
    bool set_tilt_stays(bool stays);
    /** Gives every binding of the profile its default. */
    bool reset(Device device);

  private:
    /** A line to set in a profile, or to take out when it has no value: the default then counts. */
    struct Edit {
        Device device;
        std::string key;
        std::optional<std::string> value;
    };

    const HostProfile* profile(Device device) const;
    std::vector<Edit> binding_edits(Device device, std::string_view target, const std::vector<Input>& inputs) const;
    std::optional<std::string> read();
    bool change(const std::vector<Edit>& edits);
    bool fail(std::string reason);

    std::filesystem::path m_file;
    std::string m_text;
    std::string m_error;
    HostConfig m_config{};
    HostConfig m_defaults{};
    bool m_readable = false;
};

} // namespace launcher
