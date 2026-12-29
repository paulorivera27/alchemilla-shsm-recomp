// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for where the launcher keeps its files and how it writes them. */
#include "paths.hpp"

#include "scratch.hpp"
#include "test_util.h"

#include <cstdlib>
#include <unistd.h>

using namespace launcher;
namespace fs = std::filesystem;

namespace {

/** Clears every variable the folders depend on. */
void clear_variables() {
    for (const char* name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "ALCHEMILLA_INPUT", "ALCHEMILLA_NAND"})
        unsetenv(name);
}

void test_folders() {
    clear_variables();
    check(user_folder("XDG_CONFIG_HOME", ".config").empty(), "no variable, no folder");
    check(settings_file().empty() && input_file().empty(), "nor files in it");
    check(storage_folder().empty() && states_folder().empty() && copies_folder().empty(), "nor saves");

    setenv("HOME", "home", 1);
    check(settings_file().empty(), "a relative home folder does not count");
    setenv("HOME", "/home/player", 1);
    check(settings_file() == "/home/player/.config/Alchemilla/settings.ini", "the settings below the home folder");
    check(input_file() == "/home/player/.config/Alchemilla/input.ini", "the controls below the home folder");
    check(storage_folder() == "/home/player/.local/share/Alchemilla/nand", "the saves below the home folder");
    check(states_folder() == "/home/player/.local/share/Alchemilla/states", "the save states below the home folder");
    check(textures_folder() == "/home/player/.local/share/Alchemilla/textures", "the texture pack below it too");
    check(copies_folder() == "/home/player/.local/share/Alchemilla/backups", "the copies beside the saves");

    setenv("XDG_CONFIG_HOME", "config", 1);
    check(settings_file() == "/home/player/.config/Alchemilla/settings.ini", "a relative XDG folder does not count");
    setenv("XDG_CONFIG_HOME", "/config", 1);
    setenv("XDG_DATA_HOME", "/data", 1);
    check(settings_file() == "/config/Alchemilla/settings.ini", "the XDG folder comes first");
    check(storage_folder() == "/data/Alchemilla/nand", "for the saves too");

    setenv("ALCHEMILLA_INPUT", "/elsewhere/keys.ini", 1);
    check(input_file() == "/elsewhere/keys.ini", "a variable names the controls");
    setenv("ALCHEMILLA_INPUT", "", 1);
    check(input_file() == "/config/Alchemilla/input.ini", "an empty one does not");
}

void test_storage_variable() {
    setenv("ALCHEMILLA_NAND", "/saves/nand/", 1);
    check(storage_folder() == "/saves/nand", "a slash at the end does not count");
    check(copies_folder() == "/saves/backups", "the copies stay beside the saves");
    setenv("ALCHEMILLA_NAND", "nand", 1);
    check(storage_folder() == fs::current_path() / "nand", "a relative folder is made absolute");
    setenv("ALCHEMILLA_NAND", "", 1);
    check(storage_folder().empty() && copies_folder().empty(), "an empty variable means no saves");
}

void test_link() {
    check(file_link("/a/b-c_1.d~") == "file:///a/b-c_1.d~", "a plain path stays as it is");
    check(file_link("/a b/%#?") == "file:///a%20b/%25%23%3F", "special characters are encoded");
    check(file_link("/\xC3\xA9") == "file:///%C3%A9", "and so is every byte of other letters");
}

void test_write() {
    const Scratch scratch;
    const fs::path file = scratch / "new/folder/file.txt";
    std::string reason;
    check(write_file(file, "first", reason) && get(file) == "first", "a file is written, its folder made");
    check(write_file(file, "2", reason) && get(file) == "2", "a shorter text replaces it whole");
    check(!fs::exists(file.string() + ".new"), "no temporary file stays");
    check(reason.empty(), "a good write gives no reason");

    put(scratch / "plain", "");
    check(!write_file(scratch / "plain/file.txt", "x", reason) && !reason.empty(), "a file is not a folder");
    fs::create_directories(scratch / "taken/inside");
    reason.clear();
    check(!write_file(scratch / "taken", "x", reason) && !reason.empty(), "a folder is not replaced");
    check(!fs::exists(scratch / "taken.new"), "a failed write leaves no temporary file");
}

} // namespace

int main() {
    test_folders();
    test_storage_variable();
    test_link();
    test_write();
    return test_finish("launcher paths: ok");
}
