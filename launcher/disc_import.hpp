// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "game.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace launcher {

/** The endings of the disc images that can be read, without the dot. */
inline constexpr std::string_view kImageKinds[] = {"rvz", "wia", "iso", "wbfs", "ciso", "gcz", "nfs"};

/** The first disc image in the data folder, in the order of kImageKinds; empty when none. */
std::filesystem::path find_image(const GamePaths& paths);

/** Why the disc with this ID is not the one this computer has a compiled game or maps for; empty when it is. */
std::string disc_problem(const std::string& disc_id, const std::vector<std::string>& known);

/** The bytes of all files named by a disc's file table (sys/fst.bin); 0 when it cannot be read. */
std::uintmax_t listed_bytes(const std::filesystem::path& table);

enum class ImportStep { Idle, Checking, Copying, Preparing, Done, Cancelled, Failed };

/**
 * How far an import is. message and log_lines say why it failed. copied and total are bytes while copying and files
 * while preparing; total is 0 until it is known.
 */
struct ImportState {
    ImportStep step = ImportStep::Idle;
    std::string message;
    std::vector<std::string> log_lines;
    std::uintmax_t copied = 0;
    std::uintmax_t total = 0;

    bool running() const {
        return step == ImportStep::Checking || step == ImportStep::Copying || step == ImportStep::Preparing;
    }
};

/**
 * Copies the game's files out of a disc image with scripts/extract-disc.sh and, in a package, prepares the game from
 * them with scripts/prepare-game.sh, on a thread of its own.
 */
class DiscImport {
  public:
    /** log receives the script's output; changed is called from the import's thread after each step and progress. */
    DiscImport(GamePaths paths, std::filesystem::path log, std::function<void()> changed);
    /** Cancels an import that is still running and waits for it. */
    ~DiscImport();
    DiscImport(const DiscImport&) = delete;
    DiscImport& operator=(const DiscImport&) = delete;

    /** Checks the image and copies its files. Does nothing while an import is running. */
    void start(const std::filesystem::path& image);

    /** Prepares the game whose files are already there. Does nothing while an import is running. */
    void prepare();

    /** Stops the running import; the script removes what it had copied. */
    void cancel() { m_cancelled = true; }

    ImportState state() const;

    const std::filesystem::path& log() const { return m_log; }

  private:
    void begin(std::function<void()> work);
    bool copy(const std::filesystem::path& image);
    void run(const std::filesystem::path& image);
    void run_preparing();
    std::string folder_problem(std::uintmax_t bytes, const char* what) const;
    void set(ImportState state);
    void fail(std::string message, bool with_log);
    int run_script(const char* script, const std::vector<std::string>& arguments, const std::function<bool(int)>& poll);
    void measure(const std::filesystem::path& stage);
    void count(const std::filesystem::path& work);

    GamePaths m_paths;
    std::filesystem::path m_log;
    std::function<void()> m_changed;
    mutable std::mutex m_mutex;
    ImportState m_state;
    /** Why the last script did not start; empty when it did. */
    std::string m_start_error;
    std::atomic<bool> m_cancelled{false};
    std::thread m_thread;
};

} // namespace launcher
