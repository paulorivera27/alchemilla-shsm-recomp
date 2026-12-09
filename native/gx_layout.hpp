// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>

namespace gx_layout {

/** The game-specific words the shadow hook handlers read; every value comes from a private layout file. */
struct Layout {
    uint32_t lib_lo = 0;
    uint32_t lib_hi = 0;
    int32_t state_pointer_r2 = 0;
    uint32_t z_offset_word = 0;
    uint32_t z_scale_word = 0;
    uint32_t texobj_mode0 = 0;
    uint32_t texobj_mode1 = 0;
    uint32_t texobj_image0 = 0;
    uint32_t texobj_image3 = 0;
    uint32_t texobj_format = 0;
    uint32_t texobj_tlut = 0;
    uint32_t texobj_flags = 0;
    uint32_t light_color = 0;
    uint32_t light_params = 0;
};

/**
 * Reads a layout file of key = value lines ('#' starts a comment). Returns false and describes the first problem in
 * error when the file cannot be read, a key is missing, not a number or out of range (state pointer: -0x8000 to 0x7fff;
 * words and offsets: 0 to 0xffff), or the library range is empty or past 32 bits.
 */
bool load(const char* path, Layout* out, std::string* error);

/**
 * Reads the functions of a map file (columns: address, size, name; comments and short lines skipped) into
 * name -> address. A name listed twice keeps its last address; a "-" row removes every name at its address. Unlike the
 * symbol map, which keys by address, a renamed address keeps both names here.
 */
bool load_addresses(const char* path, std::map<std::string, uint32_t>* addresses);

/** Splits a comma-separated list into names, skipping blanks. */
std::set<std::string> split_names(const char* list);

} // namespace gx_layout
