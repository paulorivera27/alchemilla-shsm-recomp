// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Reads numbers from a packed block of the player's own game, at the places a layout file names. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace launcher {

/**
 * The names and values of a layout file: lines "name = value", '#' starts a comment. Everything that does not fit
 * throws std::runtime_error with a text that goes on after the layout's path.
 */
class DiscLayout {
  public:
    explicit DiscLayout(const std::filesystem::path& path);

    const std::string& text(const std::string& name) const;
    /** A whole number that is not above most. */
    std::size_t number(const std::string& name, std::size_t most = UINT32_MAX) const;
    bool has(const std::string& name) const { return m_values.contains(name); }

  private:
    std::map<std::string, std::string> m_values;
};

/**
 * The zlib block of the game the layout names with "file", relative to the game's folder, "block", its place in the
 * file, "packed" and "unpacked", its sizes. A place outside it throws like DiscLayout.
 */
class DiscBlock {
  public:
    DiscBlock(const std::filesystem::path& game, const DiscLayout& layout);

    /** The little-endian number of 1 to 4 bytes at this place. */
    std::uint32_t read(std::size_t place, int bytes) const;

  private:
    std::vector<std::uint8_t> m_bytes;
};

} // namespace launcher
