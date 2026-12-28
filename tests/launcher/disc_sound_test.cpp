// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for the sound read from the player's own game, with synthetic samples. */
#include "disc_sound.hpp"

#include "scratch.hpp"
#include "test_util.h"

#include <zlib-ng.h>

using namespace launcher;

int main() {
    const Scratch scratch;
    /* The coefficients of predictor 0 are 0 and 0, those of predictor 1 are 1 and 0 (2048 parts). */
    std::string block(32, '\0');
    block[4] = 8;
    block += {0x04, 0x12, 0x70, static_cast<char>(0x8f), 0, 0, 0, 0};
    block += {0x10, 0x11, static_cast<char>(0xf0), 0, 0, 0, 0, 0};
    std::string packed(zng_compressBound(block.size()), '\0');
    std::size_t size = packed.size();
    zng_compress(reinterpret_cast<std::uint8_t*>(packed.data()), &size,
                 reinterpret_cast<const std::uint8_t*>(block.data()), block.size());
    put(scratch / "game/data", packed.substr(0, size));
    const auto read = [&](const std::string& changed) {
        put(scratch / "layout", "file = data\nblock = 0\npacked = " + std::to_string(size) +
                                    "\nunpacked = 48\nsamples = 32\nsamples_size = 16\ncoefficients = 0\n"
                                    "sample_count = 20\nrate = 22050\n" +
                                    changed);
        return read_disc_sound(scratch / "game", scratch / "layout");
    };
    const DiscSound sound = read("");
    check(sound.rate == 22050 && sound.samples.size() == 20, "the rate and the length");
    if (sound.samples.size() == 20) {
        check(sound.samples[0] == 16 && sound.samples[1] == 32 && sound.samples[2] == 112, "scaled samples");
        check(sound.samples[4] == -128 && sound.samples[5] == -16, "negative samples");
        check(sound.samples[14] == 1 && sound.samples[15] == 2 && sound.samples[16] == 1 && sound.samples[19] == 1,
              "a predictor goes on from the sample before");
    }
    check(read("sample_count = 9999\n").samples.size() == 28, "no more samples than there are");
    for (const char* changed :
         {"samples = 40\n", "coefficients = 47\n", "rate = 96000\n", "unpacked = 47\n", "block = 1\n"})
        check(read(changed).samples.empty(), "a layout that does not fit gives no sound");
    check(read_disc_sound(scratch / "game", scratch / "none").samples.empty(), "no layout, no sound");
    return test_finish("launcher disc sound: ok");
}
