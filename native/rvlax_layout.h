// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_RVLAX_LAYOUT_H
#define ALCHEMILLA_RVLAX_LAYOUT_H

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
#define RVLAX_UNKNOWN_SETTERS_MAX 8u

/** The functions the library can replace natively when the descriptor's native_setters lists them. */
typedef enum RvlaxSetter {
    RVLAX_SETTER_STATE,
    RVLAX_SETTER_TYPE,
    RVLAX_SETTER_SRC_TYPE,
    RVLAX_SETTER_ADDR,
    RVLAX_SETTER_CURRENT_ADDR,
    RVLAX_SETTER_ADPCM,
    RVLAX_SETTER_ADPCM_LOOP,
    RVLAX_SETTER_SRC,
    RVLAX_SETTER_SRC_RATIO,
    RVLAX_SETTER_LPF,
    RVLAX_SETTER_LPF_COEFS,
    RVLAX_SETTER_BIQUAD,
    RVLAX_SETTER_BIQUAD_COEFS,
    RVLAX_SETTER_RMT_ON,
    RVLAX_SETTER_GET_LPF_COEFS,
    RVLAX_SETTER_COUNT,
} RvlaxSetter;

typedef struct RvlaxSetterEntry {
    uint32_t set;
    uint32_t clear;
    bool listed;
    bool bad_set;
    bool bad_clear;
} RvlaxSetterEntry;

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
    uint32_t stop_pending_word;
    bool has_stop_pending_word;
    RvlaxSetterEntry setters[RVLAX_SETTER_COUNT];
    char unknown_setters[RVLAX_UNKNOWN_SETTERS_MAX][RVLAX_NAME_MAX];
    uint32_t unknown_setter_count;
} RvlaxLayout;

/**
 * Reads the descriptor of the voice structures: the geometry in guest memory (offsets are relative to the start of a
 * voice structure) and the run-time lists the glue needs. Nothing in it is known at build time; tracked source and
 * tests carry only synthetic values. Parses "key = value" lines; '#' starts a comment and unknown keys are ignored.
 * Required keys: voice_array_base, voice_stride, voice_count, index_word, priority_word, callback_word, context_word,
 * flag_word, param_area and param_variant (only L3 is accepted). Optional: reset_flag_word, link_a, link_b (a word
 * offset each), internal_words and reset_zero_words (lists of offsets), range_first and range_last (names bounding the
 * library's code), verified_names and pure_names (lists of names), pure_addresses (list of addresses) and change_map
 * (a list of mask@offset+size tokens: a flag-word bit in mask marks the bytes offset to offset + size of the parameter
 * area as written by the client; the offset is relative to the parameter area; a bit may appear in several tokens),
 * native_setters (names of the functions of RvlaxSetter to replace natively), setter_flag.NAME and setter_clear.NAME
 * (the flag-word bits the setter NAME sets and removes) and stop_pending_word (a word offset the state setter needs).
 * A malformed value of one of these last four keys is no parse error: it makes the functions that need it unusable
 * (see rvlax_layout_setter_problem). A name in native_setters that is none of the functions is counted in
 * unknown_setter_count and the first RVLAX_UNKNOWN_SETTERS_MAX are kept.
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

/** Returns the public name of a function of RvlaxSetter, or NULL for a number outside it. */
const char* rvlax_setter_name(uint32_t setter);

/**
 * Returns NULL when the descriptor holds what the native form of a function of RvlaxSetter needs, otherwise a
 * one-line reason. Every function but AXGetLpfCoefs, which takes no masks, needs a readable non-zero set mask and a
 * readable clear mask that shares no bit with it. AXSetVoiceState also needs a stop_pending_word that is 4-aligned,
 * inside the stride, outside the parameter area and none of the named words. Does not look at the listed mark.
 */
const char* rvlax_layout_setter_problem(const RvlaxLayout* layout, uint32_t setter);

#ifdef __cplusplus
}
#endif

#endif
