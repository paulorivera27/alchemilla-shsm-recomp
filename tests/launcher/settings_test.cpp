// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.hpp"
#include "paths.hpp"
#include "scratch.hpp"
#include "test_util.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <unistd.h>

using namespace launcher;

namespace {

/** The option with this key, which must exist. */
const Option& option(const char* key) {
    const Option* found = find_option(key);
    if (!found)
        std::abort();
    return *found;
}

/** The value environment() gives a variable, or "-" when it is not in it. */
std::string passed(const Settings& settings, const std::string& variable) {
    for (const auto& [name, value] : settings.environment())
        if (name == variable)
            return value;
    return "-";
}

/** Every option is complete, and its standard value is one of its values. */
void test_table() {
    std::set<std::string_view> keys;
    for (const Option& entry : options()) {
        check(keys.insert(entry.key).second, "a key is used once");
        check(is_valid(entry, entry.standard), "the standard value is valid");
        check(!entry.label.empty() && !entry.help.empty(), "an option has a label and a help text");
        check(entry.choices.empty() == (entry.range.step > 0), "an option has choices or a range");
    }
    for (const Preset& preset : presets())
        for (const auto& [key, value] : preset.values)
            check(is_valid(option(std::string(key).c_str()), value), "a preset holds valid values");
}

/** Nothing chosen passes nothing on; an explicit choice is passed on even when it equals the default. */
void test_environment(const Scratch& scratch) {
    Settings settings(scratch / "none.ini");
    check(settings.environment().empty(), "defaults set no variable");
    check(settings.choose(option("display.aspect"), "16:9"), "a valid value is taken");
    check(passed(settings, "ALCHEMILLA_ASPECT") == "16:9", "an explicit choice is passed on");
    check(settings.choose(option("display.aspect"), ""), "automatic can be chosen");
    check(settings.environment().empty(), "automatic sets no variable");
    check(!settings.choose(option("display.aspect"), "21:9"), "an unknown value is refused");
    check(settings.choose(option("saves.keep"), "5"), "a launcher option is taken");
    check(settings.environment().empty(), "a launcher option sets no variable");
    check(settings.choose(option("display.window"), kLastWindow), "last window size");
    check(passed(settings, "ALCHEMILLA_WINDOW") == "-", "no last size is known yet");
    settings.remember_window("10x10");
    check(passed(settings, "ALCHEMILLA_WINDOW") == "-", "a size out of range is not remembered");
    settings.remember_window("1234x777");
    check(passed(settings, "ALCHEMILLA_WINDOW") == "1234x777", "the last size is passed on");
}

/** Steps stop at both ends; numbers go in steps and stay in range. */
void test_steps(const Scratch& scratch) {
    Settings settings(scratch / "none.ini");
    const Option& mode = option("display.mode");
    check(!settings.step(mode, -1), "no value before the first");
    check(settings.step(mode, 1) && settings.value(mode) == "fullscreen", "the next value");
    check(!settings.step(mode, 1), "no value after the last");
    const Option& volume = option("audio.volume");
    check(!settings.step(volume, 1), "100 is the most");
    check(settings.step(volume, -1) && settings.value(volume) == "95", "one step down");
    check(settings.label(volume) == "95%", "a number is shown in percent");
    check(settings.choose(volume, "3") && settings.step(volume, -1) && settings.value(volume) == "0", "0 is the least");
    for (const char* bad : {"", "-1", "101", "5 ", "x", "1e1", "99999999999"})
        check(!settings.choose(volume, bad), "a bad number is refused");
}

/** A variable set outside wins, is not passed on and cannot be changed. */
void test_locked(const Scratch& scratch) {
    Settings settings(scratch / "none.ini");
    const Option& resolution = option("graphics.resolution");
    settings.choose(resolution, "720p");
    setenv("ALCHEMILLA_RES", "3x", 1);
    check(Settings::is_locked(resolution) && settings.value(resolution) == "3x", "the variable wins");
    check(settings.label(resolution) == "3x", "its own text is shown");
    check(passed(settings, "ALCHEMILLA_RES") == "-", "it is inherited, not passed on");
    check(!settings.choose(resolution, "480p") && !settings.step(resolution, 1), "a locked option does not change");
    settings.apply(presets().front());
    settings.reset(Page::Graphics);
    check(settings.current_preset() == nullptr, "a value of its own is no preset");
    setenv("ALCHEMILLA_RES", "", 1);
    check(!Settings::is_locked(resolution) && settings.value(resolution) == "720p", "the choice is kept meanwhile");
    unsetenv("ALCHEMILLA_RES");
}

/** Presets are found by their values and leave the other options alone. */
void test_presets(const Scratch& scratch) {
    Settings settings(scratch / "none.ini");
    check(settings.current_preset() && settings.current_preset()->name == "standard", "the defaults are Standard");
    settings.choose(option("display.aspect"), "4:3");
    for (const Preset& preset : presets()) {
        settings.apply(preset);
        check(settings.current_preset() == &preset, "an applied preset is recognised");
    }
    check(settings.value(option("display.aspect")) == "4:3", "a preset leaves the aspect alone");
    settings.choose(option("graphics.scaling"), "smooth");
    check(settings.current_preset() == nullptr, "any other combination is custom");
    settings.choose(option("graphics.msaa"), "4x");
    settings.choose(option("graphics.shadows"), "2048");
    settings.choose(option("graphics.pack"), "on");
    settings.choose(option("graphics.antialiasing"), "fxaa");
    settings.choose(option("graphics.sharpening"), "50");
    settings.choose(option("graphics.grain"), "0");
    settings.choose(option("graphics.fov"), "125");
    settings.choose(option("graphics.gamma"), "120");
    settings.apply(*std::find_if(presets().begin(), presets().end(), [](const Preset& p) { return p.name == "high"; }));
    check(settings.value(option("graphics.antialiasing")) == "fxaa", "High leaves anti-aliasing alone");
    check(settings.value(option("graphics.fov")) == "125", "High leaves the field of view alone");
    check(settings.value(option("graphics.msaa")) == "4x", "High leaves multisampling alone");
    check(settings.value(option("graphics.pack")) == "on", "High leaves the texture pack alone");
    check(settings.value(option("graphics.shadows")) == "2048", "High leaves the shadows alone");
    settings.apply(presets().front());
    check(settings.value(option("graphics.shadows")) == "auto" && settings.value(option("graphics.msaa")) == "off" &&
              settings.value(option("graphics.pack")) == "off" &&
              settings.value(option("graphics.antialiasing")) == "off" &&
              settings.value(option("graphics.sharpening")) == "0" &&
              settings.value(option("graphics.grain")) == "100" && settings.value(option("graphics.fov")) == "100",
          "Original undoes what changes the look");
    check(settings.value(option("graphics.gamma")) == "120", "Original leaves the gamma alone");
}

/** Only the graphics systems found on this computer are offered; a stored one that is not found stays until changed. */
void test_offer(const Scratch& scratch) {
    Settings settings(scratch / "none.ini");
    const Option& backend = option("display.backend");
    settings.offer("display.backend", {"auto", "opengl"});
    check(settings.step(backend, 1) && settings.value(backend) == "opengl",
          "a system that is not found is passed over");
    check(!settings.has_step(backend, 1), "nothing after the last one found");
    check(settings.step(backend, -1) && settings.value(backend) == "auto", "and back");
    settings.choose(backend, "vulkan");
    check(settings.value(backend) == "vulkan", "a stored system stays");
    settings.offer("display.backend", {"auto"});
    check(!settings.has_step(backend, 1), "no other system is offered");
    check(settings.step(backend, -1) && settings.value(backend) == "auto", "Automatic is always there");
}

/** The slider's bar runs from the lowest value of the range to the highest. */
void test_position(const Scratch& scratch) {
    Settings settings(scratch / "none.ini");
    const Option& gamma = option("graphics.gamma");
    settings.choose(gamma, "50");
    check(settings.position(gamma) == 0.0, "the lowest value is an empty bar");
    settings.choose(gamma, "200");
    check(settings.position(gamma) == 1.0, "the highest value is a full bar");
    settings.choose(gamma, "125");
    check(settings.position(gamma) == 0.5, "the middle is half a bar");
    check(settings.position(option("graphics.scaling")) == 0.0, "an option without a range has no bar");
}

/** What is written is read again; unknown settings stay, bad values fall back, a failed write keeps the old file. */
void test_file(const Scratch& scratch) {
    const std::filesystem::path file = scratch / "config/settings.ini";
    put(file, "# note\n[display]\nmode=fullscreen\r\n vsync = maybe \nlast_window = 900x700\nrubbish\n"
              "[controls]\nfuture = 1\n");
    Settings settings(file);
    check(settings.value(option("display.mode")) == "fullscreen", "a value is read");
    check(settings.value(option("display.vsync")) == "0", "a bad value gives the default");
    check(passed(settings, "ALCHEMILLA_VSYNC") == "-", "a bad value is not passed on");
    settings.choose(option("display.window"), kLastWindow);
    settings.choose(option("audio.volume"), "40");
    check(settings.save(), "saved");
    const Settings again(file);
    check(again.value(option("audio.volume")) == "40", "a saved value comes back");
    check(passed(again, "ALCHEMILLA_WINDOW") == "900x700", "the last window size comes back");
    check(get(file).find("[controls]\nfuture = 1") != std::string::npos, "an unknown setting is kept");
    if (geteuid() != 0) {
        std::filesystem::permissions(file, std::filesystem::perms::none);
        check(!Settings(file).save(), "a file that cannot be read is not replaced");
        std::filesystem::permissions(file, std::filesystem::perms::owner_read);
        check(get(file).find("volume = 40") != std::string::npos, "it is as it was");
    }
    put(scratch / "file", "x");
    check(!Settings(scratch / "file/settings.ini").save(), "a file that cannot be written is reported");
}

/** A saved language that is not offered gives Automatic and passes nothing on; the offered ones are passed on. */
void test_language(const Scratch& scratch) {
    const std::filesystem::path file = scratch / "language.ini";
    const Option& language = option("system.language");
    for (const char* gone :
         {"german", "italian", "dutch", "japanese", "korean", "simplified-chinese", "traditional-chinese"}) {
        put(file, std::string("[system]\nlanguage = ") + gone + "\n");
        Settings settings(file);
        check(settings.value(language).empty() && settings.label(language) == "Automatic", "it shows Automatic");
        check(passed(settings, "ALCHEMILLA_LANGUAGE") == "-", "it is not passed on");
        check(settings.step(language, 1) && settings.value(language) == "english", "the next value is English");
    }
    for (const char* offered : {"english", "french", "spanish"}) {
        put(file, std::string("[system]\nlanguage = ") + offered + "\n");
        check(passed(Settings(file), "ALCHEMILLA_LANGUAGE") == offered, "an offered language is passed on");
    }
}

/** The console's storage: the variable, without a slash at its end, else the user's data folder. */
void test_storage() {
    setenv("ALCHEMILLA_NAND", "/some/where/nand/", 1);
    check(storage_folder() == "/some/where/nand", "a slash at the end is dropped");
    setenv("ALCHEMILLA_NAND", "", 1);
    check(storage_folder().empty(), "an empty variable is no storage");
    unsetenv("ALCHEMILLA_NAND");
    setenv("XDG_DATA_HOME", "/data", 1);
    check(storage_folder() == "/data/Alchemilla/nand", "the user's data folder");
    setenv("XDG_DATA_HOME", "relative", 1);
    setenv("HOME", "/home/x", 1);
    check(storage_folder() == "/home/x/.local/share/Alchemilla/nand", "a relative data folder is ignored");
}

/** Reading the file again takes another program's changes, and loses nothing when that is not possible. */
void test_reload(const Scratch& scratch) {
    const std::filesystem::path file = scratch / "reload.ini";
    Settings settings(file);
    settings.choose(option("saves.keep"), "50");
    settings.reload();
    check(settings.value(option("saves.keep")) == "50", "a missing file changes nothing");
    check(settings.save(), "saved");
    Settings other(file);
    other.choose(option("audio.volume"), "30");
    check(other.save(), "changed by another program");
    settings.reload();
    check(settings.value(option("audio.volume")) == "30" && settings.value(option("saves.keep")) == "50",
          "the changes are taken");
    if (geteuid() != 0) {
        std::filesystem::permissions(file, std::filesystem::perms::none);
        settings.reload();
        check(settings.value(option("saves.keep")) == "50", "an unreadable file changes nothing");
        check(!settings.save(), "and it is not replaced");
        Settings blind(file);
        check(!blind.save(), "a file that could not be read at the start is not replaced");
        std::filesystem::permissions(file, std::filesystem::perms::owner_all);
        blind.reload();
        check(blind.value(option("audio.volume")) == "30" && blind.save(), "the file counts once it can be read");
        check(Settings(file).value(option("audio.volume")) == "30", "the file is as it was");
        settings = Settings(file);
        std::filesystem::create_directory(scratch / "reload.ini.new");
        settings.choose(option("saves.keep"), "20");
        check(!settings.save(), "the file cannot be written");
        settings.reload();
        check(settings.value(option("saves.keep")) == "20", "a choice that could not be saved stays");
    }
    Settings none({});
    check(!none.save() && !std::filesystem::exists("settings.ini"), "without a folder nothing is written");
}

/** The game's menu may change what the launcher passed on, but not what the player's own environment sets. */
void test_session(const Scratch& scratch) {
    Settings settings(scratch / "session.ini");
    settings.choose(option("audio.volume"), "40");
    settings.choose(option("display.fps"), "1");
    std::map<std::string, std::string> session;
    for (const auto& [name, value] : settings.session_environment("start"))
        session[name] = value;
    check(session["ALCHEMILLA_VOLUME"] == "40" && session["ALCHEMILLA_MENU"] == "start", "a session has the menu");
    for (const auto& [name, value] : Settings(scratch / "none.ini").session_environment("start"))
        check(name != "ALCHEMILLA_MENU_OPTIONS" || value.empty(), "without choices the list is empty");
    setenv("ALCHEMILLA_MENU_OPTIONS", "", 1);
    setenv("ALCHEMILLA_VSYNC", "1", 1);
    check(Settings::is_locked(option("display.vsync")), "an empty list frees nothing");
    unsetenv("ALCHEMILLA_VSYNC");
    setenv("ALCHEMILLA_MENU", "0", 1);
    for (const auto& [name, value] : settings.session_environment("start"))
        check(name != "ALCHEMILLA_MENU", "the environment decides about the menu");
    setenv("ALCHEMILLA_MENU_OPTIONS", session["ALCHEMILLA_MENU_OPTIONS"].c_str(), 1);
    setenv("ALCHEMILLA_VOLUME", "40", 1);
    setenv("ALCHEMILLA_VSYNC", "1", 1);
    check(!Settings::is_locked(option("audio.volume")), "a variable from the settings locks nothing");
    check(settings.step(option("audio.volume"), 1) && settings.value(option("audio.volume")) == "45",
          "it can be changed, and the change counts");
    check(Settings::is_locked(option("display.vsync")), "a variable of the player locks its option");
    for (const char* name : {"ALCHEMILLA_MENU", "ALCHEMILLA_MENU_OPTIONS", "ALCHEMILLA_VOLUME", "ALCHEMILLA_VSYNC"})
        unsetenv(name);
    setenv("ALCHEMILLA_MENU_OPTIONS", "ALCHEMILLA_VOLUME,ALCHEMILLA_FPS", 1);
    setenv("ALCHEMILLA_VOLUME", "40", 1);
    setenv("ALCHEMILLA_FPS", "1", 1);
    setenv("ALCHEMILLA_VSYNC", "1", 1);
    settings.choose(option("display.vsync"), "0");
    settings.choose(option("system.language"), "french");
    settings.reset(Page::Audio);
    settings.export_environment();
    const auto variable = [](const char* name) { return std::string(getenv(name) ? getenv(name) : "(none)"); };
    check(variable("ALCHEMILLA_LANGUAGE") == "french" && !Settings::is_locked(option("system.language")),
          "a setting changed before the game starts reaches it and stays free");
    check(variable("ALCHEMILLA_VOLUME") == "(none)", "a setting back at its default leaves the environment");
    check(variable("ALCHEMILLA_FPS") == "1", "an unchanged setting stays");
    check(variable("ALCHEMILLA_VSYNC") == "1" && Settings::is_locked(option("display.vsync")),
          "a variable of the player stays as it is");
    for (const char* name : {"ALCHEMILLA_MENU_OPTIONS", "ALCHEMILLA_LANGUAGE", "ALCHEMILLA_FPS", "ALCHEMILLA_VSYNC"})
        unsetenv(name);
    int at_once = 0;
    int new_window = 0;
    for (const Option& entry : options()) {
        at_once += applies_at_once(entry);
        new_window += needs_new_window(entry);
    }
    check(new_window == 3, "each option that needs a new window exists");
    check(at_once == 14, "each option that applies at once exists");
}

} // namespace

int main() {
    for (const Option& entry : options())
        if (!entry.variable.empty())
            unsetenv(std::string(entry.variable).c_str());
    const Scratch scratch;
    test_table();
    test_environment(scratch);
    test_steps(scratch);
    test_locked(scratch);
    test_presets(scratch);
    test_position(scratch);
    test_offer(scratch);
    test_file(scratch);
    test_language(scratch);
    test_storage();
    test_session(scratch);
    test_reload(scratch);
    return test_finish("launcher settings: ok");
}
