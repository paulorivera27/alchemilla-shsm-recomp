// SPDX-License-Identifier: GPL-3.0-or-later
/** @file What the menu in the game asks of the launcher when it ends the game: a line in a file. */
#pragma once

#include <filesystem>
#include <string>

namespace launcher {

/** The variable that names the request file to the game; without it the menu cannot ask for anything. */
inline constexpr const char* kRequestVariable = "ALCHEMILLA_MENU_REQUEST";

/** Restart starts the game again, Restore does so after putting back the copy of the save with the given name. */
enum class RequestKind { None, Restart, Restore };

struct Request {
    RequestKind kind = RequestKind::None;
    std::string copy;
};

/** Writes the request to the file. Returns false with the reason when that fails. */
bool write_request(const std::filesystem::path& file, const Request& request, std::string& reason);

/**
 * Reads the request and removes the file. A missing file, an unknown text or a file that cannot be
 * removed, which would count again, is no request.
 */
Request take_request(const std::filesystem::path& file);

} // namespace launcher
