// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The folders of the user the launcher works in, and writing a file whole. */
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace launcher {

/**
 * The folder named by the environment variable when it is an absolute path, else fallback below the home folder; empty
 * when neither exists. The project's folder name is appended.
 */
std::filesystem::path user_folder(const char* variable, std::string_view fallback);

/** The settings file: settings.ini in the user's configuration folder; empty when there is no such folder. */
std::filesystem::path settings_file();

/**
 * The bindings file as the runner finds it: ALCHEMILLA_INPUT when it is set and not empty, else input.ini beside the
 * settings file; empty when there is no such folder.
 */
std::filesystem::path input_file();

/**
 * The console's save storage as the runner finds it: ALCHEMILLA_NAND, else the nand folder of the user's data. Empty
 * when the variable is empty or there is no user folder; the game then has no saves.
 */
std::filesystem::path storage_folder();

/** The folder the runner keeps the save states in; empty when there is no user folder. */
std::filesystem::path states_folder();

/** The folder of the texture pack; empty when there is no user folder. */
std::filesystem::path textures_folder();

/** The folder with the copies of the save, beside the save storage; empty when there is no storage. */
std::filesystem::path copies_folder();

/** The address of a local file or folder as a link: file:// and the absolute path, its special characters encoded. */
std::string file_link(const std::filesystem::path& path);

/**
 * Writes text to a temporary file beside path and renames it, so that path always holds the old or the new text; the
 * folder is made when it is missing. Returns false with the reason when that fails.
 */
bool write_file(const std::filesystem::path& path, std::string_view text, std::string& reason);

} // namespace launcher
