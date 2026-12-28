// SPDX-License-Identifier: GPL-3.0-or-later
#include "states.hpp"

#include "clock.hpp"

#include <sys/stat.h>
#include <system_error>
#include <utility>

namespace launcher {

States::States(std::filesystem::path folder, std::string disc_id)
    : m_folder(std::move(folder)), m_disc_id(std::move(disc_id)) {}

std::vector<SavedState> States::list() const {
    std::vector<SavedState> states;
    if (m_folder.empty() || m_disc_id.empty())
        return states;
    for (int slot = 1; slot <= kStateSlots; slot++) {
        for (const bool previous : {false, true}) {
            const std::filesystem::path file =
                m_folder / (m_disc_id + "-" + std::to_string(slot) + (previous ? "-before.state" : ".state"));
            struct stat status{};
            if (stat(file.c_str(), &status) == 0 && S_ISREG(status.st_mode))
                states.push_back(
                    {file, slot, previous, local_time(status.st_mtime), static_cast<std::uintmax_t>(status.st_size)});
        }
    }
    return states;
}

bool States::remove(const SavedState& state, std::string& reason) {
    std::error_code error;
    if (std::filesystem::remove(state.file, error))
        return true;
    reason = error ? error.message() : "it is not there any more";
    return false;
}

} // namespace launcher
