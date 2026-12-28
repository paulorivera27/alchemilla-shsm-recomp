// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Makes a TrueType font in memory from small grey pictures of letters. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace launcher {

/** One letter: its picture, row by row, and its place on the line, in pixels of the picture. */
struct LetterPicture {
    char16_t code = 0;
    int width = 0;
    int height = 0;
    /** The first row's distance from the base line, negative above it. */
    int top = 0;
    /** The distance to the next letter. */
    int advance = 0;
    /** The coverage of each pixel, 0 to 1. */
    std::vector<float> pixels;
};

/** How much closer (negative) or farther two letters stand when they follow each other, in pixels. */
struct LetterPair {
    char16_t left = 0;
    char16_t right = 0;
    int distance = 0;
};

/**
 * Traces the letters where their smoothed pictures are half covered and returns them as a TrueType font in which
 * capital_height pixels are as tall as the capitals of common text fonts. Empty when there are no letters,
 * capital_height is not positive or a letter is too large for the format.
 */
std::vector<std::byte> make_outline_font(std::vector<LetterPicture> letters, std::vector<LetterPair> pairs,
                                         int capital_height);

} // namespace launcher
