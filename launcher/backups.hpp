// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Copies of the game's save folder. */
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

/** Who made a copy: the launcher around a play session or a restore, or the player. */
enum class CopyKind { Automatic, Manual };

/** One copy. name is its folder; time is when it was made, YYYY-MM-DD HH:MM:SS in local time. */
struct SaveCopy {
    std::string name;
    std::string time;
    CopyKind kind = CopyKind::Automatic;
    std::uintmax_t bytes = 0;
};

/** What a request did. NoSave: there is no save yet. Unchanged: a copy with the same content exists already. */
enum class BackupResult { Done, NoSave, Unchanged, Failed };

/**
 * The copies of one save folder. A copy is made under a temporary name, compared with the save and then renamed, so a
 * folder with a copy's name is always complete. The game must not run while any of the functions that write is called.
 */
class Backups {
  public:
    /**
     * save is the game's save folder; folder holds the copies and is made with the first one. An empty save is one that
     * does not exist.
     */
    Backups(std::filesystem::path save, std::filesystem::path folder);

    /**
     * Copies the save. An automatic copy is made only when the save differs from the newest copy, and then the oldest
     * automatic copies beyond keep are removed; a manual one only when it differs from the newest manual copy. On
     * Failed no copy was made and none removed; error() has the reason.
     */
    BackupResult make(CopyKind kind, std::size_t keep);

    /**
     * Replaces the save by the copy with this name in one step, after an automatic copy of the current save. The
     * copy itself is not among those removed for that one. On Failed the current save is untouched; error() has the
     * reason.
     */
    BackupResult restore(const std::string& name, std::size_t keep);

    /** The copies, newest first. */
    std::vector<SaveCopy> list() const;

    /** The reason of the last Failed. */
    const std::string& error() const { return m_error; }

    const std::filesystem::path& folder() const { return m_folder; }

  private:
    BackupResult fail(std::string reason);
    BackupResult copy_save(CopyKind kind);
    void prune(std::size_t keep, const std::string& spared = {}) const;

    std::filesystem::path m_save;
    std::filesystem::path m_folder;
    std::string m_error;
};

} // namespace launcher
