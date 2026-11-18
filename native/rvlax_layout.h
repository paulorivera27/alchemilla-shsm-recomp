// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_RVLAX_LAYOUT_H
#define THAWMERE_RVLAX_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RVLAX_VOICES_MAX 0x100u
#define RVLAX_LIST_WORDS_MAX 32u
#define RVLAX_NAME_MAX 64u
#define RVLAX_NAMES_MAX 96u
#define RVLAX_PURE_ADDRESSES_MAX 32u
#define RVLAX_CHANGE_RANGES_MAX 32u

#define RVLAX_PARAM_AREA_SIZE 0x128u

typedef struct RvlaxLayout {
    uint32_t array_base;
    uint32_t stride;
    uint32_t count;
    uint32_t index_word;
    uint32_t priority_word;
    uint32_t callback_word;
    uint32_t context_word;
    uint32_t flag_word;
    uint32_t param_area;
    uint32_t reset_flag_word;
    uint32_t link_words[2];
    uint32_t link_count;
    uint32_t internal_words[RVLAX_LIST_WORDS_MAX];
    uint32_t internal_count;
    uint32_t reset_zero_words[RVLAX_LIST_WORDS_MAX];
    uint32_t reset_zero_count;
    char range_first[RVLAX_NAME_MAX];
    char range_last[RVLAX_NAME_MAX];
    char verified_names[RVLAX_NAMES_MAX][RVLAX_NAME_MAX];
    uint32_t verified_count;
    char pure_names[RVLAX_NAMES_MAX][RVLAX_NAME_MAX];
    uint32_t pure_name_count;
    uint32_t pure_addresses[RVLAX_PURE_ADDRESSES_MAX];
    uint32_t pure_address_count;
    uint32_t change_mask[RVLAX_CHANGE_RANGES_MAX];
    uint32_t change_offset[RVLAX_CHANGE_RANGES_MAX];
    uint32_t change_size[RVLAX_CHANGE_RANGES_MAX];
    uint32_t change_count;
} RvlaxLayout;

/**
 * Reads the descriptor of the voice structures: the geometry in guest memory (offsets are relative to the start of a
 * voice structure) and the run-time lists the glue needs. Nothing in it is known at build time; tracked source and
 * tests carry only made-up values. Parses "key = value" lines; '#' starts a comment and unknown keys are ignored.
 * Required keys: voice_array_base, voice_stride, voice_count, index_word, priority_word, callback_word, context_word,
 * flag_word, param_area and param_variant (only L3 is accepted). Optional: reset_flag_word, link_a, link_b (a word
 * offset each), internal_words and reset_zero_words (lists of offsets), range_first and range_last (names bounding the
 * library's code), verified_names and pure_names (lists of names), pure_addresses (list of addresses) and change_map
 * (a list of mask@offset+size tokens: a flag-word bit in mask marks the bytes offset to offset + size of the parameter
 * area as written by the client; the offset is relative to the parameter area; a bit may appear in several tokens).
 * Numbers are decimal (no leading zero) or 0x hexadecimal. Returns false and writes a one-line reason to error when a
 * required key is missing, a known key has a malformed value or the geometry does not hold together (see
 * rvlax_layout_check).
 */
bool rvlax_layout_parse(const char* text, RvlaxLayout* layout, char* error, size_t error_size);

/**
 * Checks the geometry: a non-zero count of at most RVLAX_VOICES_MAX, a stride that is a multiple of 4 and holds the
 * whole parameter area, 4-aligned word offsets that lie inside the stride, and no overlap between the parameter
 * area and the index, priority, callback, context and flag words.
 */
bool rvlax_layout_check(const RvlaxLayout* layout, char* error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
