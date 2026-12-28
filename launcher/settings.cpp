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
constexpr std::string_view kMenuVariable = "THAWMERE_MENU";
constexpr std::string_view kFromSettingsVariable = "THAWMERE_MENU_OPTIONS";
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
         "THAWMERE_DISPLAY",
         Page::Display,
         "Display mode",
         "How the game starts. F11 switches between the two while you play.",
         "windowed",
         {{"windowed", "Windowed"}, {"fullscreen", "Borderless fullscreen"}}},
        {"display.window",
         "THAWMERE_WINDOW",
         Page::Display,
         "Window size",
         "The size the window starts with, in the desktop's own units. A tiling desktop can choose another size.",
         "1920x1080",
         {{"1280x720", "1280 x 720"},
          {"1600x900", "1600 x 900"},
          {"1920x1080", "1920 x 1080"},
          {"2560x1440", "2560 x 1440"},
          {"3840x2160", "3840 x 2160"},
          {kLastWindow, "Same as last time"}}},
        {"display.vsync",
         "THAWMERE_VSYNC",
         Page::Display,
         "VSync",
         "Prevents torn pictures; the game does not get smoother or faster. On many systems pictures never tear, and "
         "both choices look the same. On the others the game can stand still while its window is hidden, and the "
         "display must refresh at least 59.94 times a second (a 60 Hz display does); Off avoids both where it can.",
         "0",
         {{"0", "Off"}, {"1", "On"}},
         {},
         "While on, the game can stand still when its window is hidden, on some systems"},
        {"display.aspect",
         "THAWMERE_ASPECT",
         Page::Display,
         "Aspect ratio",
         "The shape of the picture. Automatic is 16:9, unless the save folder holds a console settings file that says "
         "otherwise.",
         "",
         {{"", "Automatic"}, {"16:9", "16:9"}, {"4:3", "4:3"}}},
        {"display.picture_width",
         "THAWMERE_PICTURE_WIDTH",
         Page::Display,
         "Picture width",
         "Full fills the whole width. The game's 3D proportions make the picture a little narrower, so that round "
         "things are round.",
         "720",
         {{"720", "Full"}, {"670", "3D proportions"}}},
        {"display.backend",
         "THAWMERE_GX_BACKEND",
         Page::Display,
         "Graphics API",
         "The system used to talk to the graphics card. Leave it on Automatic unless the game does not start.",
         "auto",
         {{"auto", "Automatic"}, {"vulkan", "Vulkan"}}},
        {"display.fps",
         "THAWMERE_FPS",
         Page::Display,
         "FPS counter",
         "Shows the frames per second in the top left corner.",
         "0",
         {{"0", "Off"}, {"1", "On"}}},
        {"graphics.resolution",
         "THAWMERE_RES",
         Page::Graphics,
         "Render size",
         "The number of lines the game is drawn with, whatever the size of the window. More lines give a sharper "
         "picture, and finer shadows while Shadow resolution is Automatic, and need a faster graphics card.",
         "1080p",
         {{"480p", "480p (original)"},
          {"720p", "720p"},
          {"1080p", "1080p"},
          {"1440p", "1440p"},
          {"2160p", "2160p (4K)"},
          {"auto", "Size of the window"}}},
        {"graphics.scaling",
         "THAWMERE_SCALING",
         Page::Graphics,
         "Output scaling",
         "How the picture is fitted to the window. Area is cleaner when the render size is larger than the window.",
         "smooth",
         {{"smooth", "Smooth"}, {"area", "Area"}}},
        {"graphics.filtering",
         "THAWMERE_ANISOTROPY",
         Page::Graphics,
         "Texture filtering",
         "How sharp slanted surfaces such as floors stay. 4x is what the original game asks for.",
         "16",
         {{"4", "4x (original)"}, {"8", "8x"}, {"16", "16x"}}},
        {"graphics.fov",
         "THAWMERE_FOV",
         Page::Graphics,
         "Field of view",
         "How wide the camera sees; 100 is the original. More shows more of the scene and makes everything in it "
         "smaller, the phone in the hand too, and things that were meant to stay out of sight can appear at the "
         "edges, above all in cutscenes. A change is seen when the game goes on.",
         "100",
         {},
         {80, 150, 5}},
        {"graphics.shadows",
         "THAWMERE_SHADOWS",
         Page::Graphics,
         "Shadow resolution",
         "How finely shadows are drawn. Automatic follows the render size: 1152 at 1080p, 2304 at 2160p. More gives "
         "sharper edges and needs more of the graphics card and its memory, above all with multisampling.",
         "auto",
         {{"auto", "Automatic"}, {"512", "512 (original)"}, {"1024", "1024"}, {"2048", "2048"}, {"4096", "4096"}}},
        {"graphics.msaa",
         "THAWMERE_MSAA",
         Page::Graphics,
         "Multisampling",
         "Smooths the edges of objects while they are drawn (MSAA), and keeps fine detail. It needs more of the "
         "graphics card. Screenshots show it too.",
         "off",
         {{"off", "Off"}, {"4x", "4x"}}},
        {"graphics.antialiasing",
         "THAWMERE_ANTIALIASING",
         Page::Graphics,
         "Anti-aliasing",
         "Smooths jagged edges in the finished picture and softens fine detail slightly. A larger render size smooths "
         "edges without that, but needs a faster graphics card.",
         "off",
         {{"off", "Off"}, {"fxaa", "FXAA"}}},
        {"graphics.sharpening",
         "THAWMERE_SHARPENING",
         Page::Graphics,
         "Sharpening",
         "Brings out fine detail (CAS), least where the contrast is already high. It also makes the film grain "
         "stronger. 0 is off.",
         "0",
         {},
         {0, 100, 10}},
        {"graphics.gamma",
         "THAWMERE_GAMMA",
         Page::Graphics,
         "Gamma",
         "Above 100 dark places become brighter, below 100 darker. Black and white stay as they are.",
         "100",
         {},
         {50, 200, 5}},
        {"graphics.grain",
         "THAWMERE_FILM_GRAIN",
         Page::Graphics,
         "Film grain",
         "How much of the game's own film grain is shown; 100 is the original look. A change is seen when the game "
         "goes on.",
         "100",
         {},
         {0, 100, 10}},
        {"graphics.pack",
         "THAWMERE_TEXTURES",
         Page::Graphics,
         "Texture pack",
         "Shows the pictures in the folder Thawmere/textures of your data folder (normally ~/.local/share) in place of "
         "the game's own textures. They appear as they load.",
         "off",
         {{"off", "Off"}, {"on", "On"}}},
        {"audio.volume",
         "THAWMERE_VOLUME",
         Page::Audio,
         "Master volume",
         "The volume of everything you hear, the Remote speaker included.",
         "100",
         {},
         {0, 100, 5}},
        {"audio.mode",
         "THAWMERE_SOUND",
         Page::Audio,
         "Sound mode",
         "What the game is told about your speakers. Automatic is stereo, unless the save folder holds a console "
         "settings file that says otherwise.",
         "",
         {{"", "Automatic"}, {"stereo", "Stereo"}, {"mono", "Mono"}, {"surround", "Surround"}}},
        {"audio.remote_speaker",
         "THAWMERE_SPEAKER",
         Page::Audio,
         "Remote speaker",
         "Plays the sounds of the controller's own speaker through your speakers.",
         "1",
         {{"0", "Off"}, {"1", "On"}}},
        {"audio.remote_speaker_level",
         "THAWMERE_SPEAKER_GAIN",
         Page::Audio,
         "Remote speaker level",
         "The volume of the controller's speaker compared with the rest.",
         "100",
         {},
         {0, 200, 10}},
        {"system.skip_intro",
         "THAWMERE_SKIP_INTRO",
         Page::System,
         "Skip intro",
         "Leaves out the warnings, the legal notice and the publisher's film at the start: the title comes after about "
         "11 seconds. It needs the skip intro list of your game in private/maps.",
         "0",
         {{"0", "Off"}, {"1", "On"}}},
        {"system.language",
         "THAWMERE_LANGUAGE",
         Page::System,
         "Language",
         "The language of the game's texts. Automatic is English, unless the save folder holds a console settings file "
         "that says otherwise.",
         "",
         {{"", "Automatic"}, {"english", "English"}, {"french", "French"}, {"spanish", "Spanish"}}},
        {"saves.backup",
         "",
         Page::Saves,
         "Automatic backups",
         "Copies the save before the game starts and after it closes. An unchanged save makes no new copy.",
         "on",
         {{"off", "Off"}, {"on", "On"}}},
        {"saves.keep",
         "",
         Page::Saves,
         "Copies to keep",
         "The oldest automatic copies beyond this number are removed. Copies you make yourself always stay.",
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
    return file.empty() ? "There is no folder for the settings: neither XDG_CONFIG_HOME nor HOME names one."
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
    const std::ptrdiff_t next = at - option.choices.begin() + direction;
    if (next < 0 || next >= static_cast<std::ptrdiff_t>(option.choices.size()))
        return std::nullopt;
    return std::string(option.choices[static_cast<size_t>(next)].value);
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
