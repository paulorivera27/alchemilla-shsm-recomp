// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc_data.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <zlib-ng.h>

namespace launcher {

namespace {

/** Larger blocks are taken for a mistake in the layout. */
constexpr std::size_t kLargestBlock = 32u << 20;

std::string trimmed(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r");
    return first == std::string_view::npos
               ? std::string()
               : std::string(text.substr(first, text.find_last_not_of(" \t\r") - first + 1));
}

} // namespace

DiscLayout::DiscLayout(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error("cannot be read");
    for (std::string line; std::getline(in, line);) {
        line.resize(std::min(line.find('#'), line.size()));
        if (const std::size_t equals = line.find('='); equals != std::string::npos)
            m_values[trimmed(line.substr(0, equals))] = trimmed(line.substr(equals + 1));
    }
}

const std::string& DiscLayout::text(const std::string& name) const {
    const auto at = m_values.find(name);
    if (at == m_values.end())
        throw std::runtime_error("has no " + name);
    return at->second;
}

std::size_t DiscLayout::number(const std::string& name, std::size_t most) const {
    const std::string& value = text(name);
    std::uint32_t number = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
    if (error != std::errc() || end != value.data() + value.size() || number > most)
        throw std::runtime_error("has no usable number for " + name);
    return number;
}

DiscBlock::DiscBlock(const std::filesystem::path& game, const DiscLayout& layout)
    : m_bytes(layout.number("unpacked", kLargestBlock)) {
    std::vector<std::uint8_t> packed(layout.number("packed", kLargestBlock));
    std::ifstream in(game / layout.text("file"), std::ios::binary);
    in.seekg(static_cast<std::streamoff>(layout.number("block")));
    if (!in.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(packed.size())))
        throw std::runtime_error("names a place the game's file does not have");
    std::size_t size = m_bytes.size();
    if (zng_uncompress(m_bytes.data(), &size, packed.data(), packed.size()) != Z_OK || size != m_bytes.size())
        throw std::runtime_error("names a place that is not such a block");
}

std::uint32_t DiscBlock::read(std::size_t place, int bytes) const {
    if (place > m_bytes.size() || m_bytes.size() - place < static_cast<std::size_t>(bytes))
        throw std::runtime_error("names a place outside the block");
    std::uint32_t value = 0;
    for (int i = 0; i < bytes; i++)
        value |= static_cast<std::uint32_t>(m_bytes[place + i]) << (8 * i);
    return value;
}

} // namespace launcher
