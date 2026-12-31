// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The game as the launcher sees it: the files it needs, whether it runs, and starting it. */
#pragma once

#include "settings.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

/** Where the programs and the game's files are. */
struct GamePaths {
    /** Holds maps/ and scripts/. */
    std::filesystem::path source;
    /** Holds extracted/ with the game's files. */
    std::filesystem::path data;
    /** Holds the compiled game. */
    std::filesystem::path build;
    std::filesystem::path runner;
    /** The folder of the tools that prepare the game; empty outside a package. */
    std::filesystem::path tools;
};

/** The folders of the running program; runner is the one beside it or in the build folder. */
GamePaths own_paths();

/** One thing the game needs and does not have: a sentence that says so and one that says what to do. */
struct Missing {
    std::string what;
    std::string how;
};

/** What was found of the game. disc_id is empty when there is no extracted game. */
struct GameFiles {
    std::string disc_id;
    /** The folder of the extracted game; empty when there is none or more than one. */
    std::filesystem::path folder;
    std::vector<Missing> missing;
    /** True when the game's own files are missing or incomplete, which a disc image mends. */
    bool needs_disc = false;
    /** True when the game's files are there and the tools of a package can make the compiled game from them. */
    bool needs_preparing = false;

    /** True when the game can start as soon as its files are there. */
    bool only_disc_missing() const { return needs_disc && missing.size() == 1; }
};

/**
 * Looks for the runner, the extracted game, its module and its maps at the runner's default places. Without an
 * extracted game, the module and the maps are looked for under the disc ID this computer has some for.
 */
GameFiles find_game(const GamePaths& paths);

/** The disc IDs that this computer has a compiled game or maps for, sorted. */
std::vector<std::string> known_discs(const GamePaths& paths);

/** True when the module was made by this package from the game in the folder game and on a processor like this one. */
bool is_current_module(const GamePaths& paths, const std::filesystem::path& game, const std::filesystem::path& module);

/** True for the six capital letters and digits of a disc ID. */
bool is_disc_id(std::string_view text);

/** The folder of the game's own save files below the console's save storage. */
std::filesystem::path save_folder(const std::filesystem::path& storage, const std::string& disc_id);

/** True when a process of this user runs the runner, whoever started it. */
bool is_running(const std::filesystem::path& runner);

/** True when a process of this user has the folder or something in it open, as every runner does with its storage. */
bool is_in_use(const std::filesystem::path& folder);

/** How a session ended. message is empty when the player or the game ended it, else the reason to show. */
struct SessionEnd {
    std::string message;
    std::vector<std::string> log_lines;
    std::string window_size;
};

/** One run of the runner, with its output in a log file. */
class Session {
  public:
    /** log receives the run's output; the log of the run before is kept beside it with the ending .previous. */
    explicit Session(std::filesystem::path log);

    /**
     * Starts the runner in a window with the given variables on top of the launcher's own. Returns false with the
     * reason in message when it does not start.
     */
    bool start(const std::filesystem::path& runner, const Environment& variables, std::string& message);

    /** Waits for the runner's end; call it once after a start that succeeded, from any thread. */
    SessionEnd wait();

    const std::filesystem::path& log() const { return m_log; }

  private:
    std::filesystem::path m_log;
    int m_process = -1;
};

/** Reads how a run ended from its wait status and its log. */
SessionEnd read_end(int status, const std::filesystem::path& log);

} // namespace launcher
