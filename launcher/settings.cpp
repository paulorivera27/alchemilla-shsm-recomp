// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.hpp"

#include "paths.hpp"
#include "player_options.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace launcher {

namespace {

constexpr std::string_view kLastWindowKey = "display.last_window";
constexpr std::string_view kMenuVariable = "ALCHEMILLA_MENU";
constexpr std::string_view kFromSettingsVariable = "ALCHEMILLA_MENU_OPTIONS";
constexpr std::array<std::string_view, 14> kAtOnce = {
    "display.mode",        "display.vsync",  "display.fps",      "graphics.scaling", "graphics.resolution",
    "graphics.msaa",       "graphics.gamma", "graphics.grain",   "graphics.fov",     "graphics.antialiasing",
    "graphics.sharpening", "graphics.pack",  "graphics.shadows", "audio.volume"};
constexpr std::array<std::string_view, 3> kNewWindow = {"display.window", "display.backend", "graphics.filtering"};

/** Reads text as a whole decimal number. */
std::optional<int> read_number(std::string_view text) {
    int number = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || end != text.data() + text.size() || text.front() == '-')
        return std::nullopt;
    return number;
}

/** Removes blanks from both ends. */
std::string_view trim(std::string_view text) {
    constexpr std::string_view blanks = " \t\r";
    const size_t first = text.find_first_not_of(blanks);
    return first == std::string_view::npos ? std::string_view{}
                                           : text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

/** The value of an environment variable; empty when it is unset or empty. */
std::string_view variable_value(std::string_view name) {
    const char* text = name.empty() ? nullptr : std::getenv(std::string(name).c_str());
    return text ? text : "";
}

/** True when the launcher set the variable from the settings of the player. */
bool is_from_settings(std::string_view name) {
    const std::string list = "," + std::string(variable_value(kFromSettingsVariable)) + ",";
    return list.find("," + std::string(name) + ",") != std::string::npos;
}

} // namespace

const std::vector<Option>& options() {
    static const std::vector<Option> table = {
        {"display.mode",
         "ALCHEMILLA_DISPLAY",
         Page::Display,
         "Display mode",
         "Whether the game starts in a window or in fullscreen. F11 switches between the two while you play.",
         "windowed",
         {{"windowed", "Windowed"}, {"fullscreen", "Borderless fullscreen"}}},
        {"display.window",
         "ALCHEMILLA_WINDOW",
         Page::Display,
         "Window size",
         "The size of the window when the game starts. Your desktop may adjust it.",
         "1920x1080",
         {{"1280x720", "1280 x 720"},
          {"1600x900", "1600 x 900"},
          {"1920x1080", "1920 x 1080"},
          {"2560x1440", "2560 x 1440"},
          {"3840x2160", "3840 x 2160"},
          {kLastWindow, "Same as last time"}}},
        {"display.vsync",
         "ALCHEMILLA_VSYNC",
         Page::Display,
         "VSync",
         "Prevents screen tearing. It does not make the game smoother or faster, and on many systems it makes no "
         "difference. Use it with a display of 60 Hz or more. On some systems the game pauses while its window is "
         "hidden.",
         "0",
         {{"0", "Off"}, {"1", "On"}},
         {},
         "With VSync on, the game may pause while its window is hidden"},
        {"display.aspect",
         "ALCHEMILLA_ASPECT",
         Page::Display,
         "Aspect ratio",
         "The shape of the picture. Automatic is 16:9, unless you brought over settings from your console that say "
         "otherwise.",
         "",
         {{"", "Automatic"}, {"16:9", "16:9"}, {"4:3", "4:3"}}},
        {"display.picture_width",
         "ALCHEMILLA_PICTURE_WIDTH",
         Page::Display,
         "Picture width",
         "Full fills the whole width. 3D proportions makes the picture slightly narrower, so that circles look round.",
         "720",
         {{"720", "Full"}, {"670", "3D proportions"}}},
        {"display.backend",
         "ALCHEMILLA_GX_BACKEND",
         Page::Display,
         "Graphics system",
         "How the game talks to your graphics card. Leave it on Automatic unless the game does not start.",
         "auto",
         {{"auto", "Automatic"}, {"vulkan", "Vulkan"}, {"opengl", "OpenGL"}}},
        {"display.fps",
         "ALCHEMILLA_FPS",
         Page::Display,
         "FPS counter",
         "Shows the frames per second in the top left corner.",
         "0",
         {{"0", "Off"}, {"1", "On"}}},
        {"graphics.resolution",
         "ALCHEMILLA_RES",
         Page::Graphics,
         "Render resolution",
         "The resolution the game is drawn at, whatever the size of the window. Higher is sharper, but needs a faster "
         "graphics card. Shadows follow it while Shadow resolution is Automatic.",
         "1080p",
         {{"480p", "480p (original)"},
          {"720p", "720p"},
          {"1080p", "1080p"},
          {"1440p", "1440p"},
          {"2160p", "2160p (4K)"},
          {"auto", "Same as window"}}},
        {"graphics.scaling",
         "ALCHEMILLA_SCALING",
         Page::Graphics,
         "Output scaling",
         "How the picture is scaled to the window. Area looks cleaner when the render resolution is higher than the "
         "window.",
         "smooth",
         {{"smooth", "Smooth"}, {"area", "Area"}}},
        {"graphics.filtering",
         "ALCHEMILLA_ANISOTROPY",
         Page::Graphics,
         "Texture filtering",
         "Keeps floors and other slanted surfaces sharp in the distance. The original game uses 4x.",
         "16",
         {{"4", "4x (original)"}, {"8", "8x"}, {"16", "16x"}}},
        {"graphics.fov",
         "ALCHEMILLA_FOV",
         Page::Graphics,
         "Field of view",
         "How wide the camera sees; 100 is the original. Higher values show more of the scene but make everything "
         "smaller, including the phone in your hand, and can reveal things meant to stay off screen, especially in "
         "cutscenes. You see the change when you return to the game.",
         "100",
         {},
         {80, 150, 5}},
        {"graphics.shadows",
         "ALCHEMILLA_SHADOWS",
         Page::Graphics,
         "Shadow resolution",
         "How detailed shadows are. Automatic follows the render resolution. Higher values give sharper edges, but "
         "need a faster graphics card with more memory, especially with multisampling.",
         "auto",
         {{"auto", "Automatic"}, {"512", "512 (original)"}, {"1024", "1024"}, {"2048", "2048"}, {"4096", "4096"}}},
        {"graphics.msaa",
         "ALCHEMILLA_MSAA",
         Page::Graphics,
         "Multisampling",
         "Smooths the edges of objects without losing fine detail. Needs a faster graphics card.",
         "off",
         {{"off", "Off"}, {"4x", "4x"}}},
        {"graphics.antialiasing",
         "ALCHEMILLA_ANTIALIASING",
         Page::Graphics,
         "Anti-aliasing",
         "Smooths jagged edges in the finished picture, but softens fine detail slightly. A higher render resolution "
         "avoids the softening, but needs a faster graphics card.",
         "off",
         {{"off", "Off"}, {"fxaa", "FXAA"}}},
        {"graphics.sharpening",
         "ALCHEMILLA_SHARPENING",
         Page::Graphics,
         "Sharpening",
         "Brings out fine detail. It also makes the film grain stronger. 0 is off.",
         "0",
         {},
         {0, 100, 10}},
        {"graphics.gamma",
         "ALCHEMILLA_GAMMA",
         Page::Graphics,
         "Gamma",
         "Values above 100 brighten dark areas, and values below 100 darken them. Black and white stay the same.",
         "100",
         {},
         {50, 200, 5}},
        {"graphics.grain",
         "ALCHEMILLA_FILM_GRAIN",
         Page::Graphics,
         "Film grain",
         "How strong the game's film grain is; 100 is the original look and 0 is off. You see the change when you "
         "return to the game.",
         "100",
         {},
         {0, 100, 10}},
        {"graphics.pack",
         "ALCHEMILLA_TEXTURES",
         Page::Graphics,
         "Texture pack",
         "Replaces the game's textures with the ones in your texture folder. Use the button below to open it. New "
         "textures appear as they load.",
         "off",
         {{"off", "Off"}, {"on", "On"}}},
        {"audio.volume",
         "ALCHEMILLA_VOLUME",
         Page::Audio,
         "Master volume",
         "The volume of all sound, including the Remote speaker.",
         "100",
         {},
         {0, 100, 5}},
        {"audio.mode",
         "ALCHEMILLA_SOUND",
         Page::Audio,
         "Sound mode",
         "The kind of speakers you have. Automatic is stereo, unless you brought over settings from your console that "
         "say otherwise.",
         "",
         {{"", "Automatic"}, {"stereo", "Stereo"}, {"mono", "Mono"}, {"surround", "Surround"}}},
        {"audio.remote_speaker",
         "ALCHEMILLA_SPEAKER",
         Page::Audio,
         "Remote speaker",
         "Plays the sounds meant for the controller's built-in speaker through your speakers.",
         "1",
         {{"0", "Off"}, {"1", "On"}}},
        {"audio.remote_speaker_level",
         "ALCHEMILLA_SPEAKER_GAIN",
         Page::Audio,
         "Remote speaker level",
         "How loud the Remote speaker is compared with the rest of the sound.",
         "100",
         {},
         {0, 200, 10}},
        {"system.skip_intro",
         "ALCHEMILLA_SKIP_INTRO",
         Page::System,
         "Skip intro",
         "Skips the warnings, the legal notice and the publisher's film, so the title screen appears after about 11 "
         "seconds. Needs an extra setup file for your game.",
         "0",
         {{"0", "Off"}, {"1", "On"}}},
        {"system.language",
         "ALCHEMILLA_LANGUAGE",
         Page::System,
         "Language",
         "The language of the game's text. Automatic is English, unless you brought over settings from your console "
         "that say otherwise.",
         "",
         {{"", "Automatic"}, {"english", "English"}, {"french", "French"}, {"spanish", "Spanish"}}},
        {"saves.backup",
         "",
         Page::Saves,
         "Automatic backups",
         "Backs up your save before the game starts and after it closes. No backup is made if the save has not "
         "changed.",
         "on",
         {{"off", "Off"}, {"on", "On"}}},
        {"saves.keep",
         "",
         Page::Saves,
         "Backups to keep",
         "How many automatic backups are kept; the oldest are deleted first. Backups you make yourself are never "
         "deleted automatically.",
         "10",
         {{"5", "5"}, {"10", "10"}, {"20", "20"}, {"50", "50"}}},
    };
    return table;
}

bool applies_at_once(const Option& option) {
    return std::find(kAtOnce.begin(), kAtOnce.end(), option.key) != kAtOnce.end();
}

bool needs_new_window(const Option& option) {
    return std::find(kNewWindow.begin(), kNewWindow.end(), option.key) != kNewWindow.end();
}

const Option* find_option(std::string_view key) {
    for (const Option& option : options())
        if (option.key == key)
            return &option;
    return nullptr;
}

const std::vector<Preset>& presets() {
    static const std::vector<Preset> table = {
        {"original",
         "Original",
         {{"graphics.resolution", "480p"},
          {"graphics.scaling", "smooth"},
          {"graphics.filtering", "4"},
          {"graphics.fov", "100"},
          {"graphics.shadows", "auto"},
          {"graphics.msaa", "off"},
          {"graphics.antialiasing", "off"},
          {"graphics.sharpening", "0"},
          {"graphics.grain", "100"},
          {"graphics.pack", "off"}}},
        {"standard",
         "Standard",
         {{"graphics.resolution", "1080p"}, {"graphics.scaling", "smooth"}, {"graphics.filtering", "16"}}},
        {"high",
         "High",
         {{"graphics.resolution", "1440p"}, {"graphics.scaling", "area"}, {"graphics.filtering", "16"}}},
        {"ultra",
         "Ultra",
         {{"graphics.resolution", "2160p"}, {"graphics.scaling", "area"}, {"graphics.filtering", "16"}}},
    };
    return table;
}

bool is_valid(const Option& option, std::string_view value) {
    if (option.choices.empty()) {
        const std::optional<int> number = read_number(value);
        return number && *number >= option.range.min && *number <= option.range.max;
    }
    return std::any_of(option.choices.begin(), option.choices.end(),
                       [&](const Choice& choice) { return choice.value == value; });
}

bool is_window_size(std::string_view text) {
    const size_t cross = text.find('x');
    if (cross == std::string_view::npos)
        return false;
    const std::optional<int> width = read_number(text.substr(0, cross));
    const std::optional<int> height = read_number(text.substr(cross + 1));
    return width && height && *width >= static_cast<int>(PLAYER_WINDOW_WIDTH_MIN) &&
           *width <= static_cast<int>(PLAYER_WINDOW_WIDTH_MAX) &&
           *height >= static_cast<int>(PLAYER_WINDOW_HEIGHT_MIN) &&
           *height <= static_cast<int>(PLAYER_WINDOW_HEIGHT_MAX);
}

Settings::Settings(std::filesystem::path file) : m_file(std::move(file)) {
    std::error_code error;
    m_unreadable = !read(m_values) && std::filesystem::exists(m_file, error);
    if (m_unreadable)
        std::fprintf(stderr, "cannot read %s; the defaults are used and the file is left alone\n", m_file.c_str());
}

std::string save_problem() {
    const std::string file = settings_file().string();
    return file.empty() ? "Your home folder could not be found, so settings cannot be saved."
                        : file + " cannot be written.";
}

void Settings::reload() {
    std::map<std::string, std::string, std::less<>> values;
    std::error_code error;
    const bool readable = read(values);
    m_unreadable = !readable && std::filesystem::exists(m_file, error);
    if (m_unsaved || !readable) {
        if (m_unsaved || m_unreadable)
            std::fprintf(stderr, "%s was not read again; the settings stay as they are\n", m_file.c_str());
        return;
    }
    m_values = std::move(values);
}

/** Reads the file into values; false when it cannot be read. Lines that are not settings are reported. */
bool Settings::read(std::map<std::string, std::string, std::less<>>& values) const {
    std::ifstream in(m_file);
    if (m_file.empty() || !in.is_open())
        return false;
    std::string section;
    std::string line;
    for (int number = 1; std::getline(in, line); number++) {
        const std::string_view text = trim(line);
        if (text.empty() || text.front() == '#' || text.front() == ';')
            continue;
        if (text.front() == '[' && text.back() == ']') {
            section = trim(text.substr(1, text.size() - 2));
            continue;
        }
        const size_t equals = text.find('=');
        const std::string_view name = trim(text.substr(0, equals));
        if (equals == std::string_view::npos || name.empty() || section.empty()) {
            std::fprintf(stderr, "%s:%d: not a setting; left out\n", m_file.c_str(), number);
            continue;
        }
        const std::string key = section + "." + std::string(name);
        const std::string value(trim(text.substr(equals + 1)));
        const Option* option = find_option(key);
        if (option && !is_valid(*option, value))
            std::fprintf(stderr, "%s:%d: \"%s\" is not a value of %s; the default is used\n", m_file.c_str(), number,
                         value.c_str(), key.c_str());
        values[key] = value;
    }
    return !in.bad();
}

bool Settings::save() {
    if (m_unreadable || m_file.empty())
        return false;
    m_unsaved = true;
    std::string text = "# Written by the launcher. The controller bindings are in input.ini.\n";
    std::string section;
    for (const auto& [key, value] : m_values) {
        const size_t dot = key.find('.');
        if (key.compare(0, dot, section) != 0) {
            section = key.substr(0, dot);
            text += "\n[" + section + "]\n";
        }
        text += key.substr(dot + 1) + " = " + value + "\n";
    }
    std::string reason;
    if (write_file(m_file, text, reason)) {
        m_unsaved = false;
        return true;
    }
    std::fprintf(stderr, "cannot write %s: %s\n", m_file.c_str(), reason.c_str());
    return false;
}

std::string Settings::value(const Option& option) const {
    if (is_locked(option))
        return std::string(variable_value(option.variable));
    return is_chosen(option) ? m_values.find(option.key)->second : std::string(option.standard);
}

std::string Settings::label(const Option& option) const {
    const std::string current = value(option);
    for (const Choice& choice : option.choices)
        if (choice.value == current)
            return std::string(choice.label);
    return option.choices.empty() ? current + "%" : current;
}

double Settings::position(const Option& option) const {
    const Range& range = option.range;
    if (range.max <= range.min)
        return 0.0;
    const double number = read_number(value(option)).value_or(range.min);
    return std::clamp((number - range.min) / (range.max - range.min), 0.0, 1.0);
}

bool Settings::is_locked(const Option& option) {
    return !variable_value(option.variable).empty() && !is_from_settings(option.variable);
}

bool Settings::is_chosen(const Option& option) const {
    const auto found = m_values.find(option.key);
    return found != m_values.end() && is_valid(option, found->second);
}

bool Settings::choose(const Option& option, std::string_view value) {
    if (is_locked(option) || !is_valid(option, value))
        return false;
    if (value.empty())
        m_values.erase(std::string(option.key));
    else
        m_values[std::string(option.key)] = value;
    return true;
}

std::optional<std::string> Settings::neighbour(const Option& option, int direction) const {
    const std::string current = value(option);
    if (is_locked(option))
        return std::nullopt;
    if (option.choices.empty()) {
        const int from = read_number(current).value_or(option.range.min);
        const int to = std::clamp(from + direction * option.range.step, option.range.min, option.range.max);
        return to == from ? std::nullopt : std::optional(std::to_string(to));
    }
    const auto at = std::find_if(option.choices.begin(), option.choices.end(),
                                 [&](const Choice& choice) { return choice.value == current; });
    const auto offered = m_offered.find(option.key);
    const std::ptrdiff_t count = static_cast<std::ptrdiff_t>(option.choices.size());
    for (std::ptrdiff_t next = at - option.choices.begin() + direction; next >= 0 && next < count; next += direction) {
        const std::string_view choice = option.choices[static_cast<size_t>(next)].value;
        if (offered == m_offered.end() ||
            std::find(offered->second.begin(), offered->second.end(), choice) != offered->second.end())
            return std::string(choice);
    }
    return std::nullopt;
}

void Settings::offer(std::string_view key, std::vector<std::string_view> values) {
    m_offered.insert_or_assign(std::string(key), std::move(values));
}

bool Settings::has_step(const Option& option, int direction) const {
    return neighbour(option, direction).has_value();
}

bool Settings::step(const Option& option, int direction) {
    const std::optional<std::string> next = neighbour(option, direction);
    return next && choose(option, *next);
}

void Settings::reset(Page page) {
    for (const Option& option : options())
        if (option.page == page && !is_locked(option))
            m_values.erase(std::string(option.key));
}

void Settings::apply(const Preset& preset) {
    for (const auto& [key, value] : preset.values)
        if (const Option* option = find_option(key))
            choose(*option, value);
}

const Preset* Settings::current_preset() const {
    for (const Preset& preset : presets())
        if (std::all_of(preset.values.begin(), preset.values.end(), [&](const auto& entry) {
                const Option* option = find_option(entry.first);
                return option && value(*option) == entry.second;
            }))
            return &preset;
    return nullptr;
}

void Settings::remember_window(std::string_view size) {
    if (is_window_size(size))
        m_values[std::string(kLastWindowKey)] = size;
}

Environment Settings::environment() const {
    Environment result;
    for (const Option& option : options()) {
        if (option.variable.empty() || is_locked(option) || !is_chosen(option))
            continue;
        std::string chosen = value(option);
        if (option.key == "display.window" && chosen == kLastWindow) {
            const auto last = m_values.find(kLastWindowKey);
            if (last == m_values.end() || !is_window_size(last->second))
                continue;
            chosen = last->second;
        }
        result.emplace_back(option.variable, chosen);
    }
    return result;
}

Environment Settings::session_environment(std::string_view menu) const {
    Environment result = environment();
    std::string names;
    for (const auto& [name, value] : result)
        names += (names.empty() ? "" : ",") + name;
    result.emplace_back(kFromSettingsVariable, names);
    if (variable_value(kMenuVariable).empty())
        result.emplace_back(kMenuVariable, menu);
    return result;
}

void Settings::export_environment() const {
    const Environment current = environment();
    std::string names;
    for (const Option& option : options())
        if (!option.variable.empty() && !is_locked(option))
            unsetenv(std::string(option.variable).c_str());
    for (const auto& [name, value] : current) {
        setenv(name.c_str(), value.c_str(), 1);
        names += (names.empty() ? "" : ",") + name;
    }
    setenv(std::string(kFromSettingsVariable).c_str(), names.c_str(), 1);
}

} // namespace launcher
