// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The player's settings: a table of options, each of which sets one environment variable of the runner, and the file
 * that keeps the chosen values.
 */
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace launcher {

/** The pages that show options. */
enum class Page { Display, Graphics, Audio, System, Saves };

/** One value of an option and the text shown for it. */
struct Choice {
    std::string_view value;
    std::string_view label;
};

/** The numbers an option takes instead of a list of choices; step is the distance between shown values. */
struct Range {
    int min = 0;
    int max = 0;
    int step = 0;
};

/**
 * One option. key is "section.name" in the settings file; variable is the runner's environment variable, empty for an
 * option of the launcher itself. standard is the value used while nothing is chosen; when it is empty the console's
 * own stored setting decides. An option has choices, or a range when choices is empty. note is a short line that always
 * stands below the label.
 */
struct Option {
    std::string_view key;
    std::string_view variable;
    Page page;
    std::string_view label;
    std::string_view help;
    std::string_view standard;
    std::vector<Choice> choices;
    Range range = {};
    std::string_view note = {};
};

/** A named set of values for the picture quality options. */
struct Preset {
    std::string_view name;
    std::string_view label;
    std::vector<std::pair<std::string_view, std::string_view>> values;
};

/** Environment variables and their values. */
using Environment = std::vector<std::pair<std::string, std::string>>;

/** The value of the window size option that stands for the size the window had last. */
inline constexpr std::string_view kLastWindow = "last";

/** Every option, in the order the pages show them. */
const std::vector<Option>& options();

/** True when a running game takes a change of the option at once; the others count from the game's next start. */
bool applies_at_once(const Option& option);

/** True when the option counts only for a window that is not open yet. */
bool needs_new_window(const Option& option);

/** The option with this key, or nullptr. */
const Option* find_option(std::string_view key);

/** The presets, from the lowest quality to the highest. */
const std::vector<Preset>& presets();

/** True when value is one of the option's choices or a number in its range. */
bool is_valid(const Option& option, std::string_view value);

/** True when text is a window size the runner accepts, <width>x<height>. */
bool is_window_size(std::string_view text);

/** The sentence shown when the settings file cannot be written. */
std::string save_problem();

/** The chosen values. Every change is written with save(). */
class Settings {
  public:
    /**
     * Reads file; a missing file is an empty one. Lines that are not settings are reported on stderr and left out. A
     * file that exists but cannot be read is reported, and save() then leaves it alone. An empty path is no file: there
     * is nothing to read, and save() fails.
     */
    explicit Settings(std::filesystem::path file);

    /**
     * Writes the file through a temporary one, so that a failure keeps the old file. Settings the launcher does not
     * know are kept. Returns false when it cannot be written.
     */
    bool save();

    /**
     * Takes the values of the file, which another program may have changed. Keeps the present ones when the file is
     * missing or cannot be read, or when the last write failed. A file that cannot be read is then left alone by
     * save().
     */
    void reload();

    /** The value in force: the environment's when the variable is set, else the chosen one, else the standard one. */
    std::string value(const Option& option) const;

    /** The text shown for the value in force. */
    std::string label(const Option& option) const;

    /**
     * True when the environment already sets the option's variable, which then wins over the settings. A variable that
     * the launcher set from these settings (session_environment) does not count.
     */
    static bool is_locked(const Option& option);

    /** True when a valid value was chosen. */
    bool is_chosen(const Option& option) const;

    /** Chooses a value; an invalid value or a locked option is refused with false. */
    bool choose(const Option& option, std::string_view value);

    /** Where the value of an option with a range lies between its lowest (0) and highest (1); 0 for any other option.
     */
    double position(const Option& option) const;

    /** True when there is a next (direction 1) or previous (-1) value and the option is not locked. */
    bool has_step(const Option& option, int direction) const;

    /** Moves to the next (direction 1) or previous (-1) value; false at the end of the list or when locked. */
    bool step(const Option& option, int direction);

    /**
     * Limits the values the option steps to; the others work on other computers only. A value chosen before stays until
     * the player changes it.
     */
    void offer(std::string_view key, std::vector<std::string_view> values);

    /** Forgets the chosen values of the page's options, locked ones excepted. */
    void reset(Page page);

    /** Chooses the values of a preset, locked options excepted. */
    void apply(const Preset& preset);

    /** The preset whose values are all in force, or nullptr for any other combination. */
    const Preset* current_preset() const;

    /** Remembers the size the game's window had last; anything that is not a window size is ignored. */
    void remember_window(std::string_view size);

    /** The runner's variables for every chosen value that the environment does not set already. */
    Environment environment() const;

    /**
     * environment() for a game with its own menu: also sets ALCHEMILLA_MENU to the given value, unless the environment
     * decides that, and names the variables that come from these settings, so that the menu can change them.
     */
    Environment session_environment(std::string_view menu) const;

    /**
     * Puts the settings into this program's own environment, in place of those the launcher passed on: for a game that
     * starts after the player changed them in the same program.
     */
    void export_environment() const;

  private:
    bool read(std::map<std::string, std::string, std::less<>>& values) const;
    std::optional<std::string> neighbour(const Option& option, int direction) const;

    std::filesystem::path m_file;
    bool m_unreadable = false;
    bool m_unsaved = false;
    std::map<std::string, std::string, std::less<>> m_values;
    std::map<std::string, std::vector<std::string_view>, std::less<>> m_offered;
};

} // namespace launcher
