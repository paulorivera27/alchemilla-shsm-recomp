// SPDX-License-Identifier: GPL-3.0-or-later
#include "backups.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

namespace launcher {

namespace {

constexpr std::string_view kAutomatic = "auto";
constexpr std::string_view kManual = "manual";
constexpr std::string_view kPartial = ".partial-";
constexpr std::string_view kStaged = ".restore";
/** YYYYMMDD-HHMMSS, and the two digits that number the copies of one second. */
constexpr std::size_t kStampLength = 15;
constexpr std::size_t kPrefixLength = kStampLength + 4;

/** The files and folders below root as paths relative to it, sorted. Throws for anything else, links included. */
std::vector<fs::path> entries_below(const fs::path& root) {
    std::vector<fs::path> entries;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(root)) {
        const fs::file_status status = entry.symlink_status();
        if (!fs::is_regular_file(status) && !fs::is_directory(status))
            throw std::runtime_error(entry.path().string() + " is neither a file nor a folder");
        entries.push_back(entry.path().lexically_relative(root));
    }
    std::sort(entries.begin(), entries.end());
    return entries;
}

/** Reads a whole file; throws when it cannot be read. */
std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string content(std::istreambuf_iterator<char>(in), {});
    if (!in.is_open() || in.bad() || content.size() != fs::file_size(path))
        throw std::runtime_error("cannot read " + path.string());
    return content;
}

/** True when both folders hold the same files with the same content. */
bool same_content(const fs::path& left, const fs::path& right) {
    const std::vector<fs::path> entries = entries_below(left);
    if (entries != entries_below(right))
        return false;
    return std::all_of(entries.begin(), entries.end(), [&](const fs::path& entry) {
        const bool folder = fs::is_directory(left / entry);
        if (folder != fs::is_directory(right / entry))
            return false;
        return folder || read_file(left / entry) == read_file(right / entry);
    });
}

/** True when a copy holds the same as the save; a copy that cannot be read does not. */
bool equals_copy(const fs::path& save, const fs::path& copy) {
    try {
        return same_content(save, copy);
    } catch (const std::exception&) {
        return false;
    }
}

/** Writes a file or folder to the disk; throws when that fails. */
void flush(const fs::path& path) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    const bool flushed = fd >= 0 && fsync(fd) == 0;
    const int error = errno;
    if (fd >= 0)
        close(fd);
    if (!flushed)
        throw std::runtime_error("cannot write " + path.string() + ": " + std::strerror(error));
}

/** Copies the folder from to the new folder to with its permissions, and compares the two. */
void copy_folder(const fs::path& from, const fs::path& to) {
    const std::vector<fs::path> entries = entries_below(from);
    fs::create_directories(to);
    for (const fs::path& entry : entries) {
        if (fs::is_directory(from / entry)) {
            fs::create_directory(to / entry);
        } else {
            fs::copy_file(from / entry, to / entry);
            flush(to / entry);
        }
    }
    for (const fs::path& entry : entries) {
        if (fs::is_directory(from / entry)) {
            fs::permissions(to / entry, fs::status(from / entry).permissions());
            flush(to / entry);
        }
    }
    fs::permissions(to, fs::status(from).permissions());
    flush(to);
    if (!same_content(from, to))
        throw std::runtime_error("the copy of " + from.string() + " differs from it");
}

/** Removes a folder this file made, if it exists; what cannot be removed stays. */
void discard(const fs::path& path) {
    std::error_code ignored;
    fs::remove_all(path, ignored);
}

/** The number in text's digits from at on; -1 when one of them is not a digit. */
int digits_at(const std::string& text, std::size_t at, std::size_t count) {
    int number = 0;
    for (std::size_t i = at; i < at + count; i++) {
        if (text[i] < '0' || text[i] > '9')
            return -1;
        number = number * 10 + (text[i] - '0');
    }
    return number;
}

/** The time in the first part of a copy's name, YYYYMMDD-HHMMSS in UTC; -1 when it is not one. */
std::time_t read_stamp(const std::string& name) {
    if (name.size() < kStampLength || name[8] != '-')
        return -1;
    const int date = digits_at(name, 0, 8);
    const int time = digits_at(name, 9, 6);
    if (date < 0 || time < 0)
        return -1;
    std::tm utc{};
    utc.tm_year = date / 10000 - 1900;
    utc.tm_mon = date / 100 % 100 - 1;
    utc.tm_mday = date % 100;
    utc.tm_hour = time / 10000;
    utc.tm_min = time / 100 % 100;
    utc.tm_sec = time % 100;
    return timegm(&utc);
}

/** Reads a copy's folder name, YYYYMMDD-HHMMSS-NN-kind in UTC; false for any other name. */
bool read_name(const std::string& name, SaveCopy& copy) {
    if (name.size() <= kPrefixLength || name[kStampLength] != '-' || name[kPrefixLength - 1] != '-')
        return false;
    const std::time_t moment = read_stamp(name);
    const std::string_view kind = std::string_view(name).substr(kPrefixLength);
    if (moment < 0 || digits_at(name, kStampLength + 1, 2) < 0 || (kind != kAutomatic && kind != kManual))
        return false;
    std::tm local{};
    char text[32];
    if (!localtime_r(&moment, &local) || std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local) == 0)
        return false;
    copy.name = name;
    copy.kind = kind == kManual ? CopyKind::Manual : CopyKind::Automatic;
    copy.time = text;
    return true;
}

/**
 * The first part of a new copy's name, YYYYMMDD-HHMMSS-NN-, from the present time in UTC. When the newest copy's name
 * is not older, because the clock was set back or in the same second, it is the next name after that one: the order of
 * the names is always the order the copies were made in.
 */
std::string next_prefix(const std::vector<SaveCopy>& newest_first) {
    std::time_t moment = std::time(nullptr);
    int number = 0;
    if (!newest_first.empty()) {
        const std::string& newest = newest_first.front().name;
        const std::time_t last = read_stamp(newest);
        if (last >= moment) {
            moment = last;
            number = digits_at(newest, kStampLength + 1, 2) + 1;
        }
    }
    if (number > 99) {
        moment++;
        number = 0;
    }
    std::tm utc{};
    gmtime_r(&moment, &utc);
    char stamp[kStampLength + 1];
    char digits[8];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &utc);
    std::snprintf(digits, sizeof(digits), "-%02d-", number);
    return std::string(stamp) + digits;
}

} // namespace

Backups::Backups(fs::path save, fs::path folder) : m_save(std::move(save)), m_folder(std::move(folder)) {}

BackupResult Backups::fail(std::string reason) {
    m_error = std::move(reason);
    return BackupResult::Failed;
}

BackupResult Backups::copy_save(CopyKind kind) {
    if (m_save.empty() || !fs::exists(m_save))
        return BackupResult::NoSave;
    if (entries_below(m_save).empty())
        return BackupResult::NoSave;
    for (const SaveCopy& copy : list()) {
        if (kind == CopyKind::Manual && copy.kind != CopyKind::Manual)
            continue;
        if (equals_copy(m_save, m_folder / copy.name))
            return BackupResult::Unchanged;
        break;
    }
    fs::create_directories(m_folder);
    for (const fs::directory_entry& entry : fs::directory_iterator(m_folder))
        if (entry.path().filename().string().starts_with(kPartial))
            discard(entry.path());

    const std::string prefix = next_prefix(list());
    const fs::path partial = m_folder / (std::string(kPartial) + prefix);
    try {
        copy_folder(m_save, partial);
        fs::rename(partial, m_folder / (prefix + std::string(kind == CopyKind::Manual ? kManual : kAutomatic)));
        flush(m_folder);
        return BackupResult::Done;
    } catch (...) {
        discard(partial);
        throw;
    }
}

BackupResult Backups::make(CopyKind kind, std::size_t keep) {
    try {
        const BackupResult result = copy_save(kind);
        if (result == BackupResult::Done && kind == CopyKind::Automatic)
            prune(keep);
        return result;
    } catch (const std::exception& reason) {
        return fail(reason.what());
    }
}

BackupResult Backups::restore(const std::string& name, std::size_t keep) {
    SaveCopy copy;
    const fs::path staged = m_save.parent_path() / kStaged;
    try {
        if (!read_name(name, copy) || !fs::is_directory(m_folder / name))
            return fail("there is no copy named " + name);
        discard(staged);
        copy_folder(m_folder / name, staged);
        const BackupResult current = copy_save(CopyKind::Automatic);
        const bool replaced = fs::exists(m_save)
                                  ? renameat2(AT_FDCWD, staged.c_str(), AT_FDCWD, m_save.c_str(), RENAME_EXCHANGE) == 0
                                  : ::rename(staged.c_str(), m_save.c_str()) == 0;
        if (!replaced)
            throw std::runtime_error(std::string("cannot replace the save folder: ") + std::strerror(errno));
        try {
            flush(m_save.parent_path());
        } catch (const std::exception& reason) {
            std::fprintf(stderr, "the save was replaced, but maybe not on the disk yet: %s\n", reason.what());
        }
        discard(staged);
        if (current == BackupResult::Done)
            prune(keep, name);
        return BackupResult::Done;
    } catch (const std::exception& reason) {
        discard(staged);
        return fail(reason.what());
    }
}

std::vector<SaveCopy> Backups::list() const {
    std::vector<SaveCopy> copies;
    std::error_code error;
    for (fs::directory_iterator at(m_folder, error), end; !error && at != end; at.increment(error)) {
        SaveCopy copy;
        std::error_code ignored;
        if (!read_name(at->path().filename().string(), copy) || !at->is_directory(ignored))
            continue;
        for (fs::recursive_directory_iterator file(at->path(), ignored), last; !ignored && file != last;
             file.increment(ignored)) {
            std::error_code unreadable;
            const std::uintmax_t bytes = file->is_regular_file(unreadable) ? file->file_size(unreadable) : 0;
            copy.bytes += unreadable ? 0 : bytes;
        }
        copies.push_back(copy);
    }
    std::sort(copies.begin(), copies.end(),
              [](const SaveCopy& left, const SaveCopy& right) { return left.name > right.name; });
    return copies;
}

/** Removes the oldest automatic copies beyond keep, except the spared one. */
void Backups::prune(std::size_t keep, const std::string& spared) const {
    std::size_t automatic = 0;
    for (const SaveCopy& copy : list())
        if (copy.kind == CopyKind::Automatic && ++automatic > keep && copy.name != spared)
            discard(m_folder / copy.name);
}

} // namespace launcher
