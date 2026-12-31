// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc_import.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace fs = std::filesystem;

namespace launcher {

namespace {

constexpr std::chrono::milliseconds kPollTime{200};
/** How long a cancelled script may take to end before it is killed. */
constexpr std::chrono::seconds kPatience{10};
/** The script's exit code when it has no tool to read the image with. */
constexpr int kNoTool = 3;
constexpr std::size_t kLinesShown = 4;
/** More than the largest disc of one layer holds. */
constexpr std::uintmax_t kRoomNeeded = 4'800'000'000u;
/** The room for the translated and the compiled game together. */
constexpr std::uintmax_t kPreparingRoom = 1'000'000'000u;
constexpr std::size_t kTableEntry = 12;

/** The region a disc ID names with its fourth character; empty for one that is not known. */
std::string region_name(const std::string& disc_id) {
    switch (disc_id[3]) {
    case 'E':
        return "American";
    case 'J':
        return "Japanese";
    case 'K':
        return "Korean";
    case 'P':
        return "European";
    default:
        return {};
    }
}

/** A disc ID with its region. */
std::string described(const std::string& disc_id) {
    const std::string region = region_name(disc_id);
    return disc_id + (region.empty() ? "" : ", " + region);
}

std::uint32_t read_big_endian(const unsigned char* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) << 24 | static_cast<std::uint32_t>(bytes[1]) << 16 |
           static_cast<std::uint32_t>(bytes[2]) << 8 | bytes[3];
}

/** The bytes of all files below folder. */
std::uintmax_t bytes_below(const fs::path& folder) {
    std::uintmax_t bytes = 0;
    std::error_code error;
    for (fs::recursive_directory_iterator at(folder, error), end; !error && at != end; at.increment(error)) {
        std::error_code gone;
        const std::uintmax_t size = at->is_regular_file(gone) ? at->file_size(gone) : 0;
        if (!gone)
            bytes += size;
    }
    return bytes;
}

/** The lines of the script's output that say why it failed: the ones marked as errors, else the last ones. */
std::vector<std::string> reasons(const fs::path& log) {
    std::vector<std::string> errors;
    std::vector<std::string> lines;
    std::ifstream in(log);
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with("error:"))
            errors.push_back(line);
        if (!line.empty())
            lines.push_back(line);
    }
    std::vector<std::string>& chosen = errors.empty() ? lines : errors;
    if (chosen.size() > kLinesShown)
        chosen.erase(chosen.begin(), chosen.end() - kLinesShown);
    return chosen;
}

/** The last line of a file. */
std::string last_line(const fs::path& file) {
    std::string last;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);)
        last = line;
    return last;
}

} // namespace

fs::path find_image(const GamePaths& paths) {
    std::vector<fs::path> images;
    std::error_code error;
    for (fs::directory_iterator at(paths.data, error), end; !error && at != end; at.increment(error)) {
        std::error_code ignored;
        if (at->is_regular_file(ignored))
            images.push_back(at->path());
    }
    std::sort(images.begin(), images.end());
    for (const std::string_view kind : kImageKinds)
        for (const fs::path& image : images)
            if (image.extension() == "." + std::string(kind))
                return image;
    return {};
}

std::string disc_problem(const std::string& disc_id, const std::vector<std::string>& known) {
    if (disc_id.empty())
        return "This file is not a readable disc image.";
    if (!is_disc_id(disc_id))
        return "This disc image is for a different game (" + disc_id + ").";
    if (known.empty() || std::find(known.begin(), known.end(), disc_id) != known.end())
        return {};
    std::string wanted;
    std::string_view what = "This disc image is for a different game";
    for (const std::string& id : known) {
        wanted += (wanted.empty() ? "" : " or ") + described(id);
        if (id.compare(0, 4, disc_id, 0, 4) == 0)
            what = "This is a different edition of the game";
        else if (id.compare(0, 3, disc_id, 0, 3) == 0)
            what = "This is the right game, but from another region";
    }
    return std::string(what) + " (" + described(disc_id) + "). This computer is set up for " + wanted + ".";
}

std::uintmax_t listed_bytes(const fs::path& table) {
    std::ifstream in(table, std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
    if (text.size() < kTableEntry)
        return 0;
    const std::size_t entries = read_big_endian(bytes + 8);
    if (entries > text.size() / kTableEntry)
        return 0;
    std::uintmax_t total = 0;
    for (std::size_t i = 1; i < entries; i++)
        if (bytes[i * kTableEntry] == 0)
            total += read_big_endian(bytes + i * kTableEntry + 8);
    return total;
}

DiscImport::DiscImport(GamePaths paths, fs::path log, std::function<void()> changed)
    : m_paths(std::move(paths)), m_log(std::move(log)), m_changed(std::move(changed)) {}

DiscImport::~DiscImport() {
    cancel();
    if (m_thread.joinable())
        m_thread.join();
}

ImportState DiscImport::state() const {
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

void DiscImport::set(ImportState state) {
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_state = std::move(state);
    }
    m_changed();
}

void DiscImport::fail(std::string message, bool with_log) {
    if (m_cancelled)
        set({ImportStep::Cancelled, {}, {}});
    else if (with_log && !m_start_error.empty())
        set({ImportStep::Failed, std::move(message), {m_start_error}});
    else
        set({ImportStep::Failed, std::move(message), with_log ? reasons(m_log) : std::vector<std::string>{}});
}

void DiscImport::begin(std::function<void()> work) {
    if (m_thread.joinable())
        m_thread.join();
    m_cancelled = false;
    m_thread = std::thread(std::move(work));
}

void DiscImport::start(const fs::path& image) {
    if (state().running())
        return;
    set({ImportStep::Checking, {}, {}});
    begin([this, image] { run(image); });
}

void DiscImport::prepare() {
    if (state().running())
        return;
    set({ImportStep::Preparing, {}, {}});
    begin([this] { run_preparing(); });
}

/**
 * Runs the script in a process group of its own with its output in the log, and calls poll with its process ID while
 * it runs. A cancelled script that does not end in time is killed while poll returns true, which it does until the
 * finished copy is in its place. Returns the exit code, or -1 when it did not start or did not end by itself.
 */
int DiscImport::run_script(const char* script, const std::vector<std::string>& arguments,
                           const std::function<bool(int)>& poll) {
    std::error_code ignored;
    fs::create_directories(m_log.parent_path(), ignored);
    std::vector<std::string> text = {(m_paths.source / "scripts" / script).string()};
    text.insert(text.end(), arguments.begin(), arguments.end());
    std::vector<char*> pointers;
    for (std::string& argument : text)
        pointers.push_back(argument.data());
    pointers.push_back(nullptr);

    std::string data = "ALCHEMILLA_DATA=" + (m_paths.tools.empty() ? std::string{} : m_paths.data.string());
    std::vector<char*> environment;
    for (char** entry = environ; *entry; entry++)
        if (!std::string_view(*entry).starts_with("ALCHEMILLA_DATA="))
            environment.push_back(*entry);
    environment.push_back(data.data());
    environment.push_back(nullptr);

    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, m_log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND,
                                     0644);
    posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
    posix_spawnattr_t group;
    posix_spawnattr_init(&group);
    posix_spawnattr_setflags(&group, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&group, 0);
    pid_t process = -1;
    const int error = posix_spawn(&process, pointers[0], &files, &group, pointers.data(), environment.data());
    posix_spawnattr_destroy(&group);
    posix_spawn_file_actions_destroy(&files);
    m_start_error.clear();
    if (error != 0) {
        m_start_error = "error: " + text[0] + " does not start, or " + m_log.string() +
                        " cannot be written: " + std::strerror(error);
        return -1;
    }
    std::chrono::steady_clock::time_point stopped{};
    for (;;) {
        int status = 0;
        const pid_t ended = waitpid(process, &status, WNOHANG);
        if (ended == process)
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (ended < 0 && errno != EINTR)
            return -1;
        const bool may_kill = poll(process);
        const auto now = std::chrono::steady_clock::now();
        if (m_cancelled && stopped == std::chrono::steady_clock::time_point{}) {
            kill(-process, SIGTERM);
            stopped = now;
        } else if (m_cancelled && may_kill && now - stopped > kPatience) {
            kill(-process, SIGKILL);
        }
        std::this_thread::sleep_for(kPollTime);
    }
}

/** Reports how much of the disc is in the script's working folder. */
void DiscImport::measure(const fs::path& stage) {
    ImportState now = state();
    if (now.total == 0)
        now.total = listed_bytes(stage / "sys/fst.bin");
    now.copied = bytes_below(stage / "files");
    if (now.total != 0)
        now.copied = std::min(now.copied, now.total);
    set(std::move(now));
}

/** Reports how many files of the game are compiled in the script's working folder. */
void DiscImport::count(const fs::path& work) {
    ImportState now = state();
    if (now.total == 0)
        std::ifstream(work / "total") >> now.total;
    std::error_code error;
    std::uintmax_t done = 0;
    for (fs::directory_iterator at(work / "objects", error), end; !error && at != end; at.increment(error))
        done++;
    now.copied = std::max(now.copied, done);
    set(std::move(now));
}

void DiscImport::run(const fs::path& image) {
    if (!copy(image))
        return;
    if (find_game(m_paths).needs_preparing)
        return run_preparing();
    set({ImportStep::Done, {}, {}});
}

/** Why the data folder cannot take this many bytes or, in a package, run programs; empty when it can. */
std::string DiscImport::folder_problem(std::uintmax_t bytes, const char* what) const {
    std::error_code error;
    fs::create_directories(m_paths.data, error);
    if (error)
        return "The folder " + m_paths.data.string() + " cannot be made: " + error.message() + ".";
    struct statvfs drive{};
    if (!m_paths.tools.empty() && statvfs(m_paths.data.c_str(), &drive) == 0 && (drive.f_flag & ST_NOEXEC) != 0)
        return "The game cannot run from the folder " + m_paths.data.string() +
               ", because its drive does not allow programs.";
    const fs::path extracted = m_paths.data / "extracted";
    const fs::space_info room = fs::space(fs::exists(extracted, error) ? extracted : m_paths.data, error);
    if (error || room.available >= bytes)
        return {};
    char text[160];
    std::snprintf(text, sizeof(text), "There is not enough room %s: %.1f GB are free, %.1f are needed.", what,
                  static_cast<double>(room.available) / 1e9, static_cast<double>(bytes) / 1e9);
    return text;
}

void DiscImport::run_preparing() {
    const GameFiles game = find_game(m_paths);
    if (game.missing.empty())
        return set({ImportStep::Done, {}, {}});
    if (!game.needs_preparing)
        return fail("The game's files are missing.", false);
    const std::string obstacle = folder_problem(kPreparingRoom, "to prepare the game");
    if (!obstacle.empty())
        return fail(obstacle, false);
    set({ImportStep::Preparing, {}, {}});
    const fs::path modules = m_paths.build / "modules-o3" / game.disc_id;
    const auto poll = [&](int process) {
        count(modules / (".prepare." + std::to_string(process)));
        return true;
    };
    if (run_script("prepare-game.sh", {game.folder.string(), m_paths.build.string(), m_paths.tools.string()}, poll) !=
        0)
        return fail("The game could not be prepared for this computer.", true);
    set({ImportStep::Done, {}, {}});
}

/** Checks the image and copies its files; false, with the state set, when that failed or was cancelled. */
bool DiscImport::copy(const fs::path& image) {
    const auto stop = [this](std::string message, bool with_log) {
        fail(std::move(message), with_log);
        return false;
    };
    const std::string obstacle = folder_problem(kRoomNeeded, "for the game's files");
    if (!obstacle.empty())
        return stop(obstacle, false);
    const int checked = run_script("extract-disc.sh", {"--id", image.string()}, [](int) { return true; });
    if (checked != 0)
        return stop(checked == kNoTool ? "The tool that reads disc images is not available."
                                       : "The disc image could not be read.",
                    true);
    const std::string disc_id = last_line(m_log);
    const std::string problem = disc_problem(disc_id, known_discs(m_paths));
    if (!problem.empty())
        return stop(problem, false);
    const fs::path extracted = m_paths.data / "extracted";
    if (m_cancelled)
        return stop({}, false);
    set({ImportStep::Copying, {}, {}});
    bool begun = false;
    const auto poll = [&](int process) {
        const fs::path stage = extracted / ("." + disc_id + ".stage." + std::to_string(process));
        std::error_code ignored;
        const bool there = fs::exists(stage, ignored);
        begun = begun || there;
        if (there)
            measure(stage);
        return there || !begun;
    };
    if (run_script("extract-disc.sh", {image.string()}, poll) != 0)
        return stop("The game's files could not be copied from the disc image.", true);
    return true;
}

} // namespace launcher
