// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The files of the save states; the runner writes them and native/state.h describes their names. */
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

/** The number of slots; they count from 1. */
constexpr int kStateSlots = 9;

/** One save state. time is when it was saved, YYYY-MM-DD HH:MM:SS in local time. */
struct SavedState {
    std::filesystem::path file;
    int slot = 0;
    /** True for the state the slot held before its last save. */
    bool previous = false;
    std::string time;
    std::uintmax_t bytes = 0;
};

/** The save states of one game in the folder the runner keeps them in. */
class States {
  public:
    /** folder may be empty or missing; without a disc ID there are no states. */
    States(std::filesystem::path folder, std::string disc_id);

    /** Whether it is known which game's states these are. */
    bool known() const { return !m_disc_id.empty(); }

    /** The states by slot, the one before after the one it was replaced by. Other files are left out. */
    std::vector<SavedState> list() const;

    /** Deletes the file of a state from list(). Returns false with the reason when that fails. */
    static bool remove(const SavedState& state, std::string& reason);

  private:
    std::filesystem::path m_folder;
    std::string m_disc_id;
};

} // namespace launcher
