// SPDX-License-Identifier: GPL-3.0-or-later
#include "game.hpp"

extern "C" {
#include "module_path.h"
}

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace launcher {

namespace {

constexpr std::size_t kLinesShown = 6;
constexpr std::string_view kWindowLine = "window size at the end: ";

/** The extracted games below the source tree: folders that hold sys/main.dol. */
std::vector<fs::path> extracted_games(const fs::path& source) {
    std::vector<fs::path> games;
    std::error_code error;
    for (fs::directory_iterator at(source / "private/extracted", error), end; !error && at != end;
         at.increment(error)) {
        std::error_code ignored;
        if (fs::is_regular_file(at->path() / "sys/main.dol", ignored))
            games.push_back(at->path());
    }
    return games;
}

/** Reads the six characters of the disc ID from the game's disc header; empty when they are not letters and digits. */
std::string read_disc_id(const fs::path& game) {
    char id[6];
    std::ifstream in(game / "sys/boot.bin", std::ios::binary);
    if (!in.read(id, sizeof(id)))
        return {};
    const bool plain =
        std::all_of(id, id + sizeof(id), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
    return plain ? std::string(id, sizeof(id)) : std::string{};
}

/** Adds what is missing of the module and the maps of a game. */
void check_derived_files(const GamePaths& paths, GameFiles& files) {
    char module[4400];
    const ModuleChoice choice =
        module_default_path(paths.build.c_str(), paths.source.c_str(), files.disc_id.c_str(), module, sizeof(module));
    std::error_code ignored;
    if (choice == MODULE_NONE || !fs::is_regular_file(module, ignored))
        files.missing.push_back({"The compiled game", "Run scripts/build-linux.sh."});
    const fs::path maps = paths.source / "private/maps";
    for (const char* kind : {"map", "verified.map", "ax-layout", "gx-layout", "kpad-layout"}) {
        const fs::path map = maps / (files.disc_id + "." + kind);
        if (!fs::is_regular_file(map, ignored))
            files.missing.push_back({map.filename().string(), "It belongs in private/maps."});
    }
}

/** True when test holds for the /proc folder of one of the running processes. */
bool any_process(const std::function<bool(const fs::path&)>& test) {
    std::error_code error;
    for (fs::directory_iterator at("/proc", error), end; !error && at != end; at.increment(error)) {
        const std::string name = at->path().filename().string();
        if (name.find_first_not_of("0123456789") == std::string::npos && test(at->path()))
            return true;
    }
    return false;
}

/** True for the runner's progress lines, which say nothing about why a run ended. */
bool is_progress(const std::string& line) {
    return line.starts_with("[hb]") || line.starts_with("[hitch]");
}

} // namespace

GameFiles find_game(const GamePaths& paths) {
    GameFiles files;
    if (access(paths.runner.c_str(), X_OK) != 0)
        files.missing.push_back({"The game program", "Run scripts/build-linux.sh."});
    const std::vector<fs::path> games = extracted_games(paths.source);
    if (games.empty()) {
        files.missing.push_back({"The game's files", "Put your own dump in private/ and run scripts/extract-disc.sh."});
        return files;
    }
    if (games.size() > 1) {
        files.missing.push_back({"One single game", "There are several in private/extracted; keep one."});
        return files;
    }
    files.disc_id = read_disc_id(games.front());
    std::error_code ignored;
    if (files.disc_id.empty() || !fs::is_directory(games.front() / "files", ignored)) {
        files.missing.push_back({"A complete copy of the game's files", "Run scripts/extract-disc.sh again."});
        return files;
    }
    check_derived_files(paths, files);
    return files;
}

fs::path save_folder(const fs::path& storage, const std::string& disc_id) {
    std::string title;
    for (const char c : disc_id.substr(0, 4)) {
        char digits[3];
        std::snprintf(digits, sizeof(digits), "%02x", static_cast<unsigned char>(c));
        title += digits;
    }
    return storage / "title/00010000" / title / "data";
}

bool is_running(const fs::path& runner) {
    std::error_code error;
    const fs::path wanted = fs::weakly_canonical(runner, error);
    return any_process([&](const fs::path& process) {
        std::error_code unreadable;
        std::string program = fs::read_symlink(process / "exe", unreadable).string();
        constexpr std::string_view replaced = " (deleted)";
        if (program.ends_with(replaced))
            program.resize(program.size() - replaced.size());
        return !unreadable && program == wanted;
    });
}

bool is_in_use(const fs::path& folder) {
    std::error_code error;
    const std::string wanted = fs::weakly_canonical(folder, error).string();
    if (error || wanted.empty())
        return false;
    return any_process([&](const fs::path& process) {
        std::error_code unreadable;
        for (fs::directory_iterator at(process / "fd", unreadable), end; !unreadable && at != end;
             at.increment(unreadable)) {
            std::error_code closed;
            const std::string open_file = fs::read_symlink(at->path(), closed).string();
            if (open_file == wanted || open_file.starts_with(wanted + "/"))
                return true;
        }
        return false;
    });
}

Session::Session(fs::path log) : m_log(std::move(log)) {}

bool Session::start(const fs::path& runner, const Environment& variables, std::string& message) {
    std::error_code ignored;
    fs::create_directories(m_log.parent_path(), ignored);
    fs::rename(m_log, m_log.string() + ".previous", ignored);

    std::vector<std::string> text = {"THAWMERE_GX=aurora"};
    for (const auto& [name, value] : variables)
        text.push_back(name + "=" + value);
    std::vector<char*> environment;
    for (char** entry = environ; *entry; entry++) {
        const std::string_view name(*entry, std::strcspn(*entry, "=") + 1);
        if (std::none_of(text.begin(), text.end(), [&](const std::string& own) { return own.starts_with(name); }))
            environment.push_back(*entry);
    }
    for (std::string& entry : text)
        environment.push_back(entry.data());
    environment.push_back(nullptr);

    std::string program = runner.string();
    char* arguments[] = {program.data(), nullptr};
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, m_log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND,
                                     0644);
    posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
    pid_t process = -1;
    const int error = posix_spawn(&process, program.c_str(), &files, nullptr, arguments, environment.data());
    posix_spawn_file_actions_destroy(&files);
    if (error != 0) {
        message = std::string("The game does not start: ") + std::strerror(error) + ".";
        return false;
    }
    m_process = process;
    return true;
}

SessionEnd Session::wait() {
    int status = 0;
    while (waitpid(m_process, &status, 0) < 0) {
        if (errno != EINTR)
            return {std::string("The end of the game was not seen: ") + std::strerror(errno) + ".", {}, {}};
    }
    m_process = -1;
    return read_end(status, m_log);
}

SessionEnd read_end(int status, const fs::path& log) {
    SessionEnd end;
    std::deque<std::string> last;
    std::vector<std::string> errors;
    std::ifstream in(log);
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with(kWindowLine))
            end.window_size = line.substr(kWindowLine.size());
        if (line.empty() || is_progress(line))
            continue;
        if (line.starts_with("error:") || line.starts_with("stop reason"))
            errors.push_back(line);
        last.push_back(line);
        if (last.size() > kLinesShown)
            last.pop_front();
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return end;
    if (WIFSIGNALED(status))
        end.message = "The game crashed (" + std::string(strsignal(WTERMSIG(status))) + ").";
    else
        end.message = "The game stopped because of a problem.";
    if (!errors.empty() && !WIFSIGNALED(status))
        end.log_lines.assign(errors.size() > kLinesShown ? errors.end() - kLinesShown : errors.begin(), errors.end());
    else
        end.log_lines.assign(last.begin(), last.end());
    return end;
}

} // namespace launcher
