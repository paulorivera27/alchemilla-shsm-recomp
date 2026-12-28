// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc_font.hpp"

#include "disc_data.hpp"
#include "outline_font.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace launcher {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMostRecords = 4096;
/** The pixels of all letters; more would take long to trace. */
constexpr std::size_t kMostPixels = 1u << 16;
constexpr std::size_t kPairSize = 6;

/** Unpacks the runs of a picture into its pixels; what the runs do not cover is empty. */
std::vector<float> read_picture(const DiscBlock& block, std::size_t place, std::size_t size, std::size_t pixels) {
    std::vector<float> picture;
    const auto add = [&](std::uint32_t pair) {
        for (const std::uint32_t level : {pair & 15, pair >> 4})
            if (picture.size() < pixels)
                picture.push_back(level > 1 ? static_cast<float>(level - 1) / 14 : 0.0f);
    };
    for (const std::size_t end = place + size; place < end && picture.size() < pixels;) {
        const int count = static_cast<std::int8_t>(block.read(place++, 1));
        for (int i = 0; i < std::abs(count); i++)
            add(block.read(count < 0 ? place : place + i, 1));
        place += count < 0 ? 1 : count;
    }
    picture.resize(pixels);
    return picture;
}

std::vector<LetterPicture> read_letters(const DiscBlock& block, const DiscLayout& layout) {
    const std::size_t code = layout.number("code"), advance = layout.number("advance"), top = layout.number("top"),
                      width = layout.number("width"), height = layout.number("height"), data = layout.number("data"),
                      data_size = layout.number("data_size"), pictures = layout.number("pictures"),
                      stride = layout.number("letter_stride");
    const int lift = static_cast<int>(layout.number("lift", 255));
    std::vector<LetterPicture> letters(layout.number("letter_count", kMostRecords));
    std::size_t record = layout.number("letters");
    std::size_t pixels = 0;
    for (LetterPicture& letter : letters) {
        letter.code = static_cast<char16_t>(block.read(record + code, 2));
        letter.advance = static_cast<int>(block.read(record + advance, 1));
        letter.top = static_cast<std::int8_t>(block.read(record + top, 1)) + lift;
        letter.width = static_cast<int>(block.read(record + width, 1));
        letter.height = static_cast<int>(block.read(record + height, 1));
        pixels += static_cast<std::size_t>(letter.width) * letter.height;
        if (pixels > kMostPixels)
            throw std::runtime_error("names letters that are too large");
        letter.pixels = read_picture(block, pictures + block.read(record + data, 4), block.read(record + data_size, 2),
                                     static_cast<std::size_t>(letter.width) * letter.height);
        record += stride;
    }
    return letters;
}

std::vector<LetterPair> read_pairs(const DiscBlock& block, const DiscLayout& layout) {
    if (!layout.has("pairs"))
        return {};
    std::vector<LetterPair> pairs(layout.number("pair_count", kMostRecords));
    std::size_t record = layout.number("pairs");
    for (LetterPair& pair : pairs) {
        pair = {static_cast<char16_t>(block.read(record, 2)), static_cast<char16_t>(block.read(record + 2, 2)),
                static_cast<std::int16_t>(block.read(record + 4, 2))};
        record += kPairSize;
    }
    return pairs;
}

} // namespace

std::vector<std::byte> read_disc_font(const fs::path& game, const fs::path& layout_file) {
    std::error_code ignored;
    if (!fs::exists(layout_file, ignored))
        return {};
    try {
        const DiscLayout layout(layout_file);
        const DiscBlock block(game, layout);
        return make_outline_font(read_letters(block, layout), read_pairs(block, layout),
                                 static_cast<int>(layout.number("capital", 255)));
    } catch (const std::exception& reason) {
        std::fprintf(stderr, "the game's font is not used: %s %s\n", layout_file.c_str(), reason.what());
        return {};
    }
}

std::vector<std::byte> read_disc_font(const GamePaths& paths, const GameFiles& game) {
    if (!is_disc_id(game.disc_id))
        return {};
    return read_disc_font(game.folder, paths.source / "private/maps" / (game.disc_id + ".font-layout"));
}

} // namespace launcher
