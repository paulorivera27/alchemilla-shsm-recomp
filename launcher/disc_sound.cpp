// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc_sound.hpp"

#include "disc_data.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>

namespace launcher {

namespace {

/** A frame is a byte with the predictor and the scale, then 14 samples of 4 bits, the high half first. */
constexpr std::size_t kFrameBytes = 8;
constexpr std::size_t kFrameSamples = 14;
constexpr int kHighestRate = 48000;

DiscSound decode(const DiscBlock& block, const DiscLayout& layout) {
    std::array<int, 16> coefficients{};
    const std::size_t table = layout.number("coefficients");
    for (std::size_t i = 0; i < coefficients.size(); i++)
        coefficients[i] =
            static_cast<std::int16_t>(block.read(table + 2 * i, 1) << 8 | block.read(table + 2 * i + 1, 1));
    DiscSound sound;
    sound.rate = static_cast<int>(layout.number("rate", kHighestRate));
    const std::size_t first = layout.number("samples");
    const std::size_t frames = layout.number("samples_size") / kFrameBytes;
    const std::size_t count = std::min(layout.number("sample_count"), frames * kFrameSamples);
    std::int64_t last = 0;
    std::int64_t before = 0;
    for (std::size_t i = 0; i < count; i++) {
        const std::size_t frame = first + i / kFrameSamples * kFrameBytes;
        const std::size_t place = i % kFrameSamples;
        const std::uint32_t header = block.read(frame, 1);
        const std::uint32_t pair = block.read(frame + 1 + place / 2, 1);
        const int half = static_cast<int>(place % 2 == 0 ? pair >> 4 : pair & 15);
        const std::size_t predictor = (header >> 4 & 7) * 2;
        const std::int64_t step = static_cast<std::int64_t>(half > 7 ? half - 16 : half) * (1 << (header & 15));
        const std::int64_t value =
            (step * 2048 + 1024 + coefficients[predictor] * last + coefficients[predictor + 1] * before) >> 11;
        before = last;
        last = std::clamp<std::int64_t>(value, INT16_MIN, INT16_MAX);
        sound.samples.push_back(static_cast<std::int16_t>(last));
    }
    return sound;
}

} // namespace

DiscSound read_disc_sound(const std::filesystem::path& game, const std::filesystem::path& layout_file) {
    std::error_code ignored;
    if (!std::filesystem::exists(layout_file, ignored))
        return {};
    try {
        const DiscLayout layout(layout_file);
        return decode(DiscBlock(game, layout), layout);
    } catch (const std::exception& reason) {
        std::fprintf(stderr, "the game's sound is not used: %s %s\n", layout_file.c_str(), reason.what());
        return {};
    }
}

DiscSound read_disc_sound(const GamePaths& paths, const GameFiles& game) {
    if (!is_disc_id(game.disc_id))
        return {};
    return read_disc_sound(game.folder, paths.source / "private/maps" / (game.disc_id + ".sound-layout"));
}

} // namespace launcher
