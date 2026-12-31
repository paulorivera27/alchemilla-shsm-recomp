// SPDX-License-Identifier: GPL-3.0-or-later
#include "game.hpp"

#include "app_paths.h"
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
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

namespace launcher {

namespace {

/** How the kernel's names of instruction sets begin. */
constexpr std::string_view kInstructionSets[] = {"sse", "ssse",  "avx", "fma",    "f16c",   "bmi",
                                                 "abm", "movbe", "aes", "vaes",   "pclmul", "vpclmul",
                                                 "sha", "gfni",  "adx", "popcnt", "xop",    "tbm"};

constexpr std::size_t kLinesShown = 6;
constexpr std::string_view kWindowLine = "window size at the end: ";

/** The endings of the maps the runner reads from maps/. */
constexpr std::string_view kMapKinds[] = {"map", "verified.map", "ax-layout", "gx-layout", "kpad-layout"};

/** The extracted games below the data folder: folders that hold sys/main.dol. The script's hidden ones do not count. */
std::vector<fs::path> extracted_games(const fs::path& data) {
    std::vector<fs::path> games;
    std::error_code error;
    for (fs::directory_iterator at(data / "extracted", error), end; !error && at != end; at.increment(error)) {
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
        !fs::is_regular_file(module, ignored) || !is_current_module(paths, files.folder, module)) {
        files.needs_preparing = !paths.tools.empty();
        files.missing.push_back({"The game has not been prepared for this computer yet.",
                                 files.needs_preparing ? "This is done once and takes several minutes."
                                                       : "Follow \"Building from source\" in the README."});
    }
    std::string names;
    for (const std::string_view kind : kMapKinds) {
        const std::string name = disc_id + "." + std::string(kind);
        if (disc_id.empty() || !fs::is_regular_file(paths.source / "maps" / name, ignored))
            names += (names.empty() ? "" : ", ") + (disc_id.empty() ? "*" + name : name);
    }
    if (!names.empty())
        files.missing.push_back(
            {"Some setup files are missing.", "They belong in the folder maps. Missing: " + names + "."});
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

/** The value of the line key=value in a file; empty when there is none. */
std::string value_in(const fs::path& file, std::string_view key) {
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);)
        if (line.size() > key.size() && line.starts_with(key) && line[key.size()] == '=')
            return line.substr(key.size() + 1);
    return {};
}

/** What the kernel says of the first processor under key; empty when it says nothing. */
std::string processor(std::string_view key) {
    std::ifstream in("/proc/cpuinfo");
    for (std::string line; std::getline(in, line);) {
        const std::size_t colon = line.find(':');
        if (line.starts_with(key) && colon != std::string::npos)
            return line.substr(std::min(line.find_first_not_of(' ', colon + 1), line.size()));
    }
    return {};
}

/** The instruction sets of the processor that a compiler can use; scripts/prepare-game.sh picks the same. */
std::string instruction_sets() {
    std::istringstream names(processor("flags"));
    std::string sets;
    for (std::string name; names >> name;)
        if (std::any_of(std::begin(kInstructionSets), std::end(kInstructionSets),
                        [&name](std::string_view start) { return name.starts_with(start); }))
            sets += name + " ";
    return sets;
}

/** True when both files can be read and have the same content. */
bool same_content(const fs::path& one, const fs::path& other) {
    std::error_code error;
    if (fs::file_size(one, error) != fs::file_size(other, error) || error)
        return false;
    std::ifstream a(one, std::ios::binary);
    std::ifstream b(other, std::ios::binary);
    return a && b && std::equal(std::istreambuf_iterator<char>(a), {}, std::istreambuf_iterator<char>(b), {});
}

} // namespace

GamePaths own_paths() {
    const AppPaths& own = *app_paths();
    const fs::path programs = own.programs;
    return {own.resources, own.data, own.build,
            own.packaged ? programs / "alchemilla-native" : fs::path(own.build) / "native/alchemilla-native",
            own.packaged ? programs : fs::path()};
}

bool is_current_module(const GamePaths& paths, const fs::path& game, const fs::path& module) {
    if (paths.tools.empty())
        return true;
    std::string version;
    std::ifstream in(paths.source / "packaged");
    std::getline(in, version);
    const fs::path manifest = module.parent_path() / "manifest.txt";
    return value_in(manifest, "version") == version && value_in(manifest, "cpu") == processor("model name") &&
           value_in(manifest, "features") == instruction_sets() &&
           (game.empty() || same_content(game / "sys/main.dol", module.parent_path() / "main.dol"));
}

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
    look(paths.source / "maps", [](const fs::path& file) -> std::string {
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
        files.missing.push_back(
            {"Alchemilla is not completely set up.",
             paths.tools.empty() ? "Follow \"Building from source\" in the README." : "Download it again."});
    const std::vector<fs::path> games = extracted_games(paths.data);
    if (games.empty()) {
        files.needs_disc = true;
        files.missing.push_back({"The game's files are missing.", "Select the image of your own disc."});
    } else if (games.size() > 1) {
        std::string names;
        for (const fs::path& game : games)
            names += (names.empty() ? "" : ", ") + game.filename().string();
        files.missing.push_back(
            {"There is more than one game.",
             "Keep only one of these folders in " + (paths.data / "extracted").string() + ": " + names + "."});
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
            files.missing.push_back({"The game's files are incomplete.", "Delete the folder " + games.front().string() +
                                                                             ", then select your disc image again."});
    }
    if (!files.disc_id.empty()) {
        check_derived_files(paths, files.disc_id, files);
        files.needs_preparing = files.needs_preparing && !files.needs_disc;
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
    files.needs_preparing = false;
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
