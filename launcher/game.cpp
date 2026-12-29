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
#include <iterator>
#include <set>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

namespace launcher {

namespace {

constexpr std::size_t kLinesShown = 6;
constexpr std::string_view kWindowLine = "window size at the end: ";

/** The endings of the maps the runner reads from private/maps. */
constexpr std::string_view kMapKinds[] = {"map", "verified.map", "ax-layout", "gx-layout", "kpad-layout"};

/** The extracted games below the source tree: folders that hold sys/main.dol. The script's hidden ones do not count. */
std::vector<fs::path> extracted_games(const fs::path& source) {
    std::vector<fs::path> games;
    std::error_code error;
    for (fs::directory_iterator at(source / "private/extracted", error), end; !error && at != end;
         at.increment(error)) {
        std::error_code ignored;
        if (!at->path().filename().string().starts_with('.') &&
            fs::is_regular_file(at->path() / "sys/main.dol", ignored))
            games.push_back(at->path());
    }
    return games;
}

/** Reads the six characters of the disc ID from the game's disc header; empty when they are not letters and digits. */
std::string read_disc_id(const fs::path& game) {
    char id[6];
    std::ifstream in(game / "sys/boot.bin", std::ios::binary);
    if (!in.read(id, sizeof(id)) || !is_disc_id({id, sizeof(id)}))
        return {};
    return std::string(id, sizeof(id));
}

/** Adds what is missing of the module and the maps of a game; an empty disc_id stands for a game nothing is there for.
 */
void check_derived_files(const GamePaths& paths, const std::string& disc_id, GameFiles& files) {
    char module[4400];
    std::error_code ignored;
    if (disc_id.empty() ||
        module_default_path(paths.build.c_str(), paths.source.c_str(), disc_id.c_str(), module, sizeof(module)) ==
            MODULE_NONE ||
        !fs::is_regular_file(module, ignored))
        files.missing.push_back(
            {"The game has not been built for this computer yet.", "Follow \"Quick start\" in the README."});
    std::string names;
    for (const std::string_view kind : kMapKinds) {
        const std::string name = disc_id + "." + std::string(kind);
        if (disc_id.empty() || !fs::is_regular_file(paths.source / "private/maps" / name, ignored))
            names += (names.empty() ? "" : ", ") + (disc_id.empty() ? "*" + name : name);
    }
    if (!names.empty())
        files.missing.push_back(
            {"Some setup files are missing.", "See \"What you need\" in the README. Missing: " + names + "."});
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
    return line.starts_with("[hb]") || line.starts_with("[hitch]") ||
           line.starts_with("[aurora] aurora::gfx: packet peak: ");
}

} // namespace

bool is_disc_id(std::string_view text) {
    return text.size() == 6 && std::all_of(text.begin(), text.end(),
                                           [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

std::vector<std::string> known_discs(const GamePaths& paths) {
    std::set<std::string> found;
    const auto look = [&found](const fs::path& folder, const auto& id_of) {
        std::error_code error;
        for (fs::directory_iterator at(folder, error), end; !error && at != end; at.increment(error)) {
            const std::string id = id_of(at->path());
            if (is_disc_id(id))
                found.insert(id);
        }
    };
    look(paths.source / "private/maps", [](const fs::path& file) -> std::string {
        const std::string name = file.filename().string();
        const std::size_t dot = std::min(name.find('.'), name.size());
        const std::string_view kind = std::string_view(name).substr(std::min(dot + 1, name.size()));
        return std::find(std::begin(kMapKinds), std::end(kMapKinds), kind) != std::end(kMapKinds) ? name.substr(0, dot)
                                                                                                  : std::string{};
    });
    for (const char* modules : {"modules-o3", "modules"})
        look(paths.build / modules, [](const fs::path& folder) {
            std::error_code ignored;
            return fs::is_directory(folder, ignored) ? folder.filename().string() : std::string{};
        });
    return {found.begin(), found.end()};
}

GameFiles find_game(const GamePaths& paths) {
    GameFiles files;
    if (access(paths.runner.c_str(), X_OK) != 0)
        files.missing.push_back({"Alchemilla is not completely set up.", "Follow \"Quick start\" in the README."});
    const std::vector<fs::path> games = extracted_games(paths.source);
    if (games.empty()) {
        files.needs_disc = true;
        files.missing.push_back({"The game's files are missing.", "Select the image of your own disc."});
    } else if (games.size() > 1) {
        std::string names;
        for (const fs::path& game : games)
            names += (names.empty() ? "" : ", ") + game.filename().string();
        files.missing.push_back(
            {"There is more than one game.", "Keep only one of these folders in private/extracted: " + names + "."});
    } else {
        files.folder = games.front();
        files.disc_id = read_disc_id(files.folder);
        const std::string name = games.front().filename().string();
        std::error_code ignored;
        const bool complete = !files.disc_id.empty() && fs::is_directory(games.front() / "files", ignored);
        files.needs_disc = !complete && is_disc_id(name);
        if (files.needs_disc)
            files.missing.push_back({"The game's files are incomplete.", "Select the image of your own disc again."});
        else if (!complete)
            files.missing.push_back({"The game's files are incomplete.", "Delete the folder private/extracted/" + name +
                                                                             ", then select your disc image again."});
    }
    if (!files.disc_id.empty()) {
        check_derived_files(paths, files.disc_id, files);
        return files;
    }
    const std::vector<std::string> known = known_discs(paths);
    const bool one_is_complete = std::any_of(known.begin(), known.end(), [&paths](const std::string& id) {
        GameFiles derived;
        check_derived_files(paths, id, derived);
        return derived.missing.empty();
    });
    if (!one_is_complete)
        check_derived_files(paths, known.size() == 1 ? known.front() : std::string{}, files);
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

    std::vector<std::string> text = {"ALCHEMILLA_GX=aurora"};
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
        message = std::string("The game could not start: ") + std::strerror(error) + ".";
        return false;
    }
    m_process = process;
    return true;
}

SessionEnd Session::wait() {
    int status = 0;
    while (waitpid(m_process, &status, 0) < 0) {
        if (errno != EINTR)
            return {std::string("The launcher lost track of the game: ") + std::strerror(errno) + ".", {}, {}};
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
    if (WIFSIGNALED(status)) {
        std::fprintf(stderr, "the game was ended by signal %d (%s)\n", WTERMSIG(status), strsignal(WTERMSIG(status)));
        end.message = "The game crashed.";
    } else {
        end.message = "The game stopped because of a problem.";
    }
    if (!errors.empty() && !WIFSIGNALED(status))
        end.log_lines.assign(errors.size() > kLinesShown ? errors.end() - kLinesShown : errors.begin(), errors.end());
    else
        end.log_lines.assign(last.begin(), last.end());
    return end;
}

} // namespace launcher
