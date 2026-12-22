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
    bool has_bp_sent_not = false;
    uint32_t bp_sent_not = 0;
    bool has_dirty_state = false;
    uint32_t dirty_state = 0;
    bool has_dirty_vat = false;
    uint32_t dirty_vat = 0;
    bool has_tlut_regions = false;
    uint32_t tlut_callback_word = 0;
    uint32_t tlut_regions = 0;
    uint32_t tlut_region_size = 0;
    uint32_t tlut_region_count = 0;
    uint32_t tlut_region_register = 0;
    bool has_fifo = false;
    uint32_t fifo_object_size = 0;
    uint32_t fifo_base = 0;
    uint32_t fifo_size = 0;
    uint32_t fifo_read = 0;
    uint32_t fifo_write = 0;
    uint32_t fifo_count = 0;
    bool has_render_mode = false;
    uint32_t rm_tv_mode = 0;
    uint32_t rm_fb_width = 0;
    uint32_t rm_efb_height = 0;
    std::map<std::string, int> replace;
};

/**
 * Reads a layout file of key = value lines ('#' starts a comment). Returns false and describes the first problem in
 * error when the file cannot be read, a key is missing, not a number or out of range (state pointer: -0x8000 to 0x7fff;
 * words and offsets: 0 to 0xffff), or the library range is empty or past 32 bits. Optional keys: bp_sent_not (a
 * halfword offset in the state block), dirty_state (the offset of the dirty-state word) and dirty_vat (the offset of
 * the dirty-VAT byte), the five TLUT region keys, all or none (tlut_callback_word: the state word holding the TLUT
 * region callback; tlut_regions: the offset of the default callback's region array; tlut_region_size and
 * tlut_region_count: its record size and record count; tlut_region_register: the offset in a record of the TLUT
 * register word, which must end inside the record), the six FIFO object keys, all or none (fifo_object_size: the
 * size of the game's FIFO object, a multiple of 4 from 4 to 64; fifo_base, fifo_size, fifo_read, fifo_write and
 * fifo_count: the offsets of its base address, size, read pointer, write pointer and count words, each inside the
 * object), the three render mode keys, all or none (rm_tv_mode: the offset of the TV mode word in the game's render
 * mode object, a multiple of 4; rm_fb_width and rm_efb_height: the offsets of the embedded frame buffer width and
 * height halfwords, even), 0 to 0xffff each, and byname_replace, a comma-separated list of
 * name:value entries naming the functions the by-name mode replaces, where value is the halfword the game's function
 * stores at bp_sent_not (0 or 1) or '-' when it stores none. An entry without ':value', with another value, listed
 * twice, or a 0/1 value without bp_sent_not fails.
 */
bool load(const char* path, Layout* out, std::string* error);

/**
 * Reads only the three render mode keys of a layout file, whatever the state of its other keys, and checks them as
 * load does. Returns false and describes the problem when the file cannot be read, a key is not a number from 0 to
 * 0xffff, the keys are not all present (a file with none says so) or they are misaligned.
 */
bool load_render_mode(const char* path, uint32_t* tv_mode, uint32_t* fb_width, uint32_t* efb_height,
                      std::string* error);

/**
 * Reads only the bp_sent_not key of a layout file, whatever the state of its other keys. Returns false and describes
 * the problem when the file cannot be read or the key is not a number from 0 to 0xffff; a file without the key gives
 * true with has false.
 */
bool load_bp_sent_not(const char* path, bool* has, uint32_t* value, std::string* error);

/**
 * Reads the functions of a map file (columns: address, size, name; comments and short lines skipped) into
 * name -> address. A name listed twice keeps its last address; a "-" row removes every name at its address. Unlike the
 * symbol map, which keys by address, a renamed address keeps both names here.
 */
bool load_addresses(const char* path, std::map<std::string, uint32_t>* addresses);

/** Splits a comma-separated list into names, skipping blanks. */
std::set<std::string> split_names(const char* list);

} // namespace gx_layout
