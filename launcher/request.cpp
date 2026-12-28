// SPDX-License-Identifier: GPL-3.0-or-later
#include "request.hpp"

#include "paths.hpp"

#include <fstream>
#include <string_view>
#include <system_error>

namespace launcher {

namespace {

constexpr std::string_view kRestart = "restart";
constexpr std::string_view kRestore = "restore ";

} // namespace

bool write_request(const std::filesystem::path& file, const Request& request, std::string& reason) {
    std::string text;
    if (request.kind == RequestKind::Restart)
        text = kRestart;
    else if (request.kind == RequestKind::Restore)
        text = std::string(kRestore) + request.copy;
    return write_file(file, text + "\n", reason);
}

Request take_request(const std::filesystem::path& file) {
    std::string line;
    std::getline(std::ifstream(file), line);
    std::error_code error;
    if (!std::filesystem::remove(file, error))
        return {};
    if (line == kRestart)
        return {RequestKind::Restart, {}};
    if (line.starts_with(kRestore) && line.size() > kRestore.size())
        return {RequestKind::Restore, line.substr(kRestore.size())};
    return {};
}

} // namespace launcher
