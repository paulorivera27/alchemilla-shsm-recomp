// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Reads one sound of the player's own game for the launcher. Nothing of it is written to disk. */
#pragma once

#include "game.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

/** One channel of samples. */
struct DiscSound {
    int rate = 0;
    std::vector<std::int16_t> samples;
};

/**
 * Reads the sound a layout file (disc_data.hpp) names from the extracted game in this folder; without samples when a
 * file is missing or does not fit. The sound is in the console's 4-bit ADPCM: "samples" and "samples_size" are its
 * place in the block and its bytes, "coefficients" the place of its 16 big-endian coefficients, "sample_count" its
 * length and "rate" its samples per second.
 */
DiscSound read_disc_sound(const std::filesystem::path& game, const std::filesystem::path& layout);

/** read_disc_sound() for the game that was found, with the layout from the folder of the private maps. */
DiscSound read_disc_sound(const GamePaths& paths, const GameFiles& game);

} // namespace launcher
