// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_KPAD_TUNING_H
#define THAWMERE_KPAD_TUNING_H

#include "sym_map.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The tuning numbers of KPAD, in the order the report lists them. */
typedef enum KpadTuneLabel {
    KPAD_TUNE_F1,
    KPAD_TUNE_N1,
    KPAD_TUNE_N2,
    KPAD_TUNE_C1,
    KPAD_TUNE_C2,
    KPAD_TUNE_T1,
    KPAD_TUNE_T2,
    KPAD_TUNE_L1,
    KPAD_TUNE_L2,
    KPAD_TUNE_COUNT,
} KpadTuneLabel;

/** Why a label holds its generic value; KPAD_TUNE_OK when it holds the value read from the game's data. */
typedef enum KpadTuneReason {
    KPAD_TUNE_OK,
    KPAD_TUNE_NO_FILE,
    KPAD_TUNE_NO_LINE,
    KPAD_TUNE_BAD_LINE,
    KPAD_TUNE_UNKNOWN_TYPE,
    KPAD_TUNE_WRONG_TYPE,
    KPAD_TUNE_NOT_IN_MAP,
    KPAD_TUNE_BAD_SIZE,
    KPAD_TUNE_OUTSIDE,
    KPAD_TUNE_BAD_VALUE,
    KPAD_TUNE_PARTNER,
} KpadTuneReason;

/**
 * The tuning numbers in use: the acc vertical follow rate f1, the stick and trigger dead zones and upper bounds in
 * counts (n1/n2 Nunchuk stick, c1/c2 Classic sticks, t1/t2 Classic triggers) and the per-axis acceleration limits in g
 * (l1 Remote, l2 Nunchuk; infinity means no limit). Per label: the address read, the 4 bytes read as a big-endian
 * word, the reason it falls back and the layout line that named it (0 for none).
 */
typedef struct KpadTuning {
    float f1;
    int32_t n1, n2;
    int32_t c1, c2;
    int32_t t1, t2;
    float l1, l2;
    uint32_t address[KPAD_TUNE_COUNT];
    uint32_t bits[KPAD_TUNE_COUNT];
    uint8_t reason[KPAD_TUNE_COUNT];
    uint32_t line[KPAD_TUNE_COUNT];
    uint32_t from_game;
    bool loaded;
} KpadTuning;

/** Returns host memory holding the 4 bytes of guest memory at address, or NULL when they are not all in guest memory.
 */
typedef const uint8_t* (*KpadTuningRead)(void* context, uint32_t address);

/**
 * Sets every value to rvlpad's generic value, chosen from the meaning of each number: no dead zones, the full width of
 * each raw field as upper bound (127 Nunchuk stick, 32767 Classic sticks, 255 triggers), no acceleration limit, a
 * follow rate of 0.125; every reason to KPAD_TUNE_NO_FILE.
 */
void kpad_tuning_generic(KpadTuning* tuning);

/**
 * Loads the tuning numbers from layout text (NULL: the layout file is missing or unreadable). Each line reads
 * "label = map name, type" with blanks around tokens ignored; '#' starts a comment; blank lines are ignored. A line
 * that does not parse counts as the line of the label named by its first token, if that is a label; a line with an
 * unknown label, and every line after the first for a label, is reported and ignored. The map name is looked up in
 * verified (the verified map's own rows, never the generated map; NULL: none); its row must have size 4 and read must
 * give its 4 bytes. Values are checked: f32 values finite, F1 above 0 and at most 1, L1 and L2 above 0, every dead zone
 * at least 0 and every upper bound above its dead zone. A label that fails falls back to its generic value; the two
 * labels of N, C and T fall back together. Writes one report line per ignored layout line and per label that falls
 * back (never a value) and a summary line to report (NULL: none). Returns how many labels came from the game's data.
 */
uint32_t kpad_tuning_load(KpadTuning* tuning, const char* layout_text, const SymMap* verified, KpadTuningRead read,
                          void* context, FILE* report);

/**
 * kpad_tuning_load with the layout file at layout_path and the verified map file at verified_path (a file that cannot
 * be opened gives no rows).
 */
uint32_t kpad_tuning_load_files(KpadTuning* tuning, const char* layout_path, const char* verified_path,
                                KpadTuningRead read, void* context, FILE* report);

/**
 * Reads again the 4 bytes of every label that came from the game's data and returns a mask (bit = label) of those whose
 * bytes differ from the ones loaded or can no longer be read, writing one line per such label (never a value) to report
 * (NULL: none).
 */
uint32_t kpad_tuning_changed(const KpadTuning* tuning, KpadTuningRead read, void* context, FILE* report);

/** Returns the label's name (F1, N1, ...), or "?" outside the labels. */
const char* kpad_tuning_label_name(uint32_t label);

/** Returns a reason as a short phrase for the report. */
const char* kpad_tuning_reason_text(uint32_t reason);

#ifdef __cplusplus
}
#endif

#endif
