// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for the font read from the player's own game, with synthetic letters. */
#include "disc_font.hpp"

#include "scratch.hpp"
#include "test_util.h"

#include <cstdint>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <zlib-ng.h>

using namespace launcher;

namespace {

constexpr int kStride = 14;

void add(std::string& out, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; i++)
        out += static_cast<char>(value >> (8 * i) & 0xff);
}

/** A record of a letter with the fields in the order of the layout below. */
void add_letter(std::string& out, char code, int width, int height, int place, int size) {
    add(out, static_cast<std::uint32_t>(code), 2);
    add(out, static_cast<std::uint32_t>(width + 1), 1);
    add(out, static_cast<std::uint32_t>(-height), 1);
    add(out, static_cast<std::uint32_t>(width), 1);
    add(out, static_cast<std::uint32_t>(height), 1);
    add(out, static_cast<std::uint32_t>(place), 4);
    add(out, static_cast<std::uint32_t>(size), 2);
    add(out, 0, 2);
}

/** Writes the game's file: a full block of 8x10 pixels as "I", a ring of 8x8 as "O", a space, and one pair. */
void write_game(const Scratch& scratch, std::string& layout) {
    const std::string full = {static_cast<char>(-40), static_cast<char>(0xff)};
    std::string ring = {static_cast<char>(-8), static_cast<char>(0xff), 16};
    for (int row = 0; row < 4; row++)
        ring += {static_cast<char>(0xff), 0x11, 0x11, static_cast<char>(0xff)};
    ring += {static_cast<char>(-8), static_cast<char>(0xff)};
    std::string block;
    add_letter(block, 'O', 8, 8, static_cast<int>(full.size()), static_cast<int>(ring.size()));
    add_letter(block, 'I', 8, 10, 0, static_cast<int>(full.size()));
    add_letter(block, ' ', 0, 0, 0, 0);
    add(block, 'I', 2);
    add(block, 'O', 2);
    add(block, static_cast<std::uint32_t>(-2), 2);
    block += full + ring;
    std::string packed(zng_compressBound(block.size()), '\0');
    std::size_t size = packed.size();
    zng_compress(reinterpret_cast<std::uint8_t*>(packed.data()), &size,
                 reinterpret_cast<const std::uint8_t*>(block.data()), block.size());
    packed.resize(size);
    put(scratch / "game/files/data", "before" + packed);
    layout = "# a comment\nfile = files/data\nblock = 6\npacked = " + std::to_string(size) +
             "\nunpacked = " + std::to_string(block.size()) +
             "\nletters = 0\nletter_count = 3\nletter_stride = 14\ncode = 0\nadvance = 2\ntop = 3\nwidth = 4\n"
             "height = 5\ndata = 6\ndata_size = 10\nlift = 0\npairs = " +
             std::to_string(3 * kStride) + "\npair_count = 1\npictures = " + std::to_string(3 * kStride + 6) +
             "\ncapital = 10\n";
}

/** The font of this layout. */
std::vector<std::byte> read(const Scratch& scratch, const std::string& layout) {
    put(scratch / "layout", layout);
    return read_disc_font(scratch / "game", scratch / "layout");
}

/** The layout with one text replaced by another. */
std::string with(std::string layout, const std::string& from, const std::string& to) {
    return layout.replace(layout.find(from), from.size(), to);
}

/** Checks the letters as FreeType, which the pages use, reads them. */
void test_font(const std::vector<std::byte>& font) {
    FT_Library library = nullptr;
    FT_Face face = nullptr;
    FT_Init_FreeType(&library);
    const bool opened = FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(font.data()),
                                           static_cast<FT_Long>(font.size()), 0, &face) == 0;
    check(opened, "FreeType opens the font");
    if (opened) {
        const double pixel = face->units_per_EM * 0.714 / 10;
        const auto load = [&](FT_ULong code) {
            return FT_Get_Char_Index(face, code) != 0 && FT_Load_Char(face, code, FT_LOAD_NO_SCALE) == 0;
        };
        const auto near = [&](FT_Pos value, double pixels) { return std::abs(value / pixel - pixels) < 0.3; };
        const FT_GlyphSlot slot = face->glyph;
        check(load('I') && slot->outline.n_contours == 1, "the full letter has one outline");
        check(near(slot->metrics.width, 8) && near(slot->metrics.height, 10), "of its size");
        check(near(slot->metrics.horiBearingY, 10) && near(slot->metrics.horiAdvance, 9), "at its place");
        check(load('O') && slot->outline.n_contours == 2, "the ring has a hole");
        check(near(slot->metrics.height, 8), "and is lower");
        check(load(' ') && slot->outline.n_contours == 0 && near(slot->metrics.horiAdvance, 1), "a space is empty");
        check(!load('A'), "other letters are missing");
        FT_Vector distance = {};
        FT_Get_Kerning(face, FT_Get_Char_Index(face, 'I'), FT_Get_Char_Index(face, 'O'), FT_KERNING_UNSCALED,
                       &distance);
        check(near(distance.x, -2), "a pair stands closer");
        FT_Done_Face(face);
    }
    FT_Done_FreeType(library);
}

} // namespace

int main() {
    const Scratch scratch;
    std::string layout;
    write_game(scratch, layout);
    test_font(read(scratch, layout));
    check(read_disc_font(scratch / "game", scratch / "no layout").empty(), "no layout, no font");
    check(read_disc_font(scratch / "no game", scratch / "layout").empty(), "no game, no font");
    for (const auto& [from, to] : {std::pair{"block = 6", "block = 5"},
                                   {"block = 6", "block = 99999"},
                                   {"unpacked = ", "unpacked = 1"},
                                   {"packed = ", "packed = 4000000000"},
                                   {"letters = 0", "letters = 4294967295"},
                                   {"letter_count = 3", "letter_count = 99"},
                                   {"letter_count = 3", "letter_count = 0"},
                                   {"pictures = ", "pictures = 9"},
                                   {"top = 3", "top = x"},
                                   {"capital = 10", "capital = 0"},
                                   {"capital = 10", "capital = 1\nlift = 255"},
                                   {"capital = 10", ""}})
        check(read(scratch, with(layout, from, to)).empty(), "a layout that does not fit gives no font");
    return test_finish("launcher disc font: ok");
}
