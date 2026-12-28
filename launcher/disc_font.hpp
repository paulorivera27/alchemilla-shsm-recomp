// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Reads the small letters of the player's own game into a font for the pages. Nothing of it is written to disk.
 */
#pragma once

#include "game.hpp"

#include <cstddef>
#include <filesystem>
#include <vector>

namespace launcher {

/**
 * Reads the letters from the extracted game in this folder, at the places a layout file (disc_data.hpp) names, and
 * returns them as a TrueType font; empty when a file is missing or does not fit. Places count from the start of the
 * layout's block:
 * - letters, letter_count, letter_stride: the records of the letters, little-endian;
 * - code (16 bits), advance (8), top (8, signed), width (8), height (8), data (32), data_size (16): the fields' places
 *   in a record; lift is added to every top;
 * - pictures: where data counts from. A picture is a list of runs: a signed byte, then the byte to repeat that often
 *   when it is negative, else that many bytes. Each byte has two pixels, the low half first, 1 empty to 15 full;
 * - pairs, pair_count: records of three 16-bit numbers, two codes and their extra distance (optional);
 * - capital: the height of a capital in pixels.
 */
std::vector<std::byte> read_disc_font(const std::filesystem::path& game, const std::filesystem::path& layout);

/** read_disc_font() for the game that was found, with the layout from the folder of the private maps. */
std::vector<std::byte> read_disc_font(const GamePaths& paths, const GameFiles& game);

} // namespace launcher
