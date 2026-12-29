// SPDX-License-Identifier: GPL-3.0-or-later
#include "paths.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <system_error>
#include <unistd.h>

namespace launcher {

namespace {

/** Writes all of text to fd and flushes it to the disk. */
bool write_all(int fd, std::string_view text) {
    while (!text.empty()) {
        const ssize_t count = write(fd, text.data(), text.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        text.remove_prefix(static_cast<size_t>(count));
    }
    return fsync(fd) == 0;
}

} // namespace

std::filesystem::path user_folder(const char* variable, std::string_view fallback) {
    const char* set = std::getenv(variable);
    if (set && set[0] == '/')
        return std::filesystem::path(set) / "Alchemilla";
    const char* home = std::getenv("HOME");
    if (home && home[0] == '/')
        return std::filesystem::path(home) / fallback / "Alchemilla";
    return {};
}

std::filesystem::path settings_file() {
    const std::filesystem::path folder = user_folder("XDG_CONFIG_HOME", ".config");
    return folder.empty() ? folder : folder / "settings.ini";
}

std::filesystem::path input_file() {
    const char* set = std::getenv("ALCHEMILLA_INPUT");
    if (set && *set)
        return set;
    const std::filesystem::path folder = user_folder("XDG_CONFIG_HOME", ".config");
    return folder.empty() ? folder : folder / "input.ini";
}

std::filesystem::path storage_folder() {
    const char* set = std::getenv("ALCHEMILLA_NAND");
    if (set) {
        std::error_code error;
        const std::filesystem::path folder =
            *set ? std::filesystem::absolute(set, error).lexically_normal() : std::filesystem::path();
        return folder.has_filename() ? folder : folder.parent_path();
    }
    const std::filesystem::path data = user_folder("XDG_DATA_HOME", ".local/share");
    return data.empty() ? data : data / "nand";
}

std::filesystem::path states_folder() {
    const std::filesystem::path data = user_folder("XDG_DATA_HOME", ".local/share");
    return data.empty() ? data : data / "states";
}

std::filesystem::path textures_folder() {
    const std::filesystem::path data = user_folder("XDG_DATA_HOME", ".local/share");
    return data.empty() ? data : data / "textures";
}

std::filesystem::path copies_folder() {
    const std::filesystem::path storage = storage_folder();
    return storage.empty() ? storage : storage.parent_path() / "backups";
}

std::string file_link(const std::filesystem::path& path) {
    constexpr std::string_view plain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~/";
    constexpr std::string_view digits = "0123456789ABCDEF";
    std::string link = "file://";
    for (const char letter : path.string()) {
        const auto byte = static_cast<unsigned char>(letter);
        if (plain.find(letter) != std::string_view::npos)
            link += letter;
        else
            link += {'%', digits[byte >> 4], digits[byte & 15]};
    }
    return link;
}

bool write_file(const std::filesystem::path& path, std::string_view text, std::string& reason) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const std::string temporary = path.string() + ".new";
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        reason = std::strerror(errno);
        return false;
    }
    bool written = write_all(fd, text);
    if (!written)
        reason = std::strerror(errno);
    if (close(fd) != 0 && written) {
        written = false;
        reason = std::strerror(errno);
    }
    if (written && rename(temporary.c_str(), path.c_str()) == 0)
        return true;
    if (written)
        reason = std::strerror(errno);
    unlink(temporary.c_str());
    return false;
}

} // namespace launcher
