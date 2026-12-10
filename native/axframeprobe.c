// SPDX-License-Identifier: GPL-3.0-or-later
#include "axframeprobe.h"

#include "audio_sink.h"
#include "events.h"
#include "hooks.h"
#include "rvlax_layout.h"

#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AREA_MAX 0x200u
#define VOICE_MAX 0x400u
#define LAYOUT_TEXT_MAX 0x10000u
#define PRIORITY_HIGHEST 31u
#define SETTLE_FRAMES 2u
#define CASES_MAX 192u
#define BIT_COUNT 32u
#define POINTER_WORDS_END 0x08u
#define ADDRESS_STEP 0x20u

static const u32 kept_halves[] = {0x10u, 0x44u, 0xBAu, 0xC2u, 0xD6u, 0x114u};
#define RUNNING_HALF 0x10u
#define ADPCM_START 0x7Eu
#define ADPCM_END 0xA6u
static const u32 address_words[] = {0x72u, 0x76u, 0x7Au};

/** How a case makes the parameter area differ from the block. */
typedef enum Pattern {
    PATTERN_NONE,
    PATTERN_INVERT,
    PATTERN_XOR5A,
    PATTERN_ON_WORDS,
    PATTERN_ON_HIGH,
    PATTERN_RUNNING,
} Pattern;

/** One frame to measure: whether the voice runs, how its bytes differ and the flag word to write. */
typedef struct Case {
    bool running;
    Pattern pattern;
    u32 mask;
} Case;

/** Byte classes of one result, per parameter-relative offset. */
typedef struct Result {
    bool block_took[AREA_MAX];
    bool block_other[AREA_MAX];
    bool area_took[AREA_MAX];
    bool area_other[AREA_MAX];
    u32 flag_after;
} Result;

typedef enum Stage { STAGE_WAIT, STAGE_SETTLE, STAGE_CASES, STAGE_FREE, STAGE_DONE } Stage;

static FILE* g_out;
static RvlaxLayout g_layout;
static u32 g_acquire;
static u32 g_free;
static u32 g_at;
static u32 g_seen;
static Stage g_stage;
static u32 g_settle;
static u32 g_voice;
static u32 g_block;
static u32 g_area;
static u32 g_compare;
static u8 g_found_voice[VOICE_MAX];
static u8 g_found_block[AREA_MAX];
static u8* g_all_voices;
static u8* g_all_blocks;
static u8 g_base_voice[VOICE_MAX];
static u8 g_base_block[AREA_MAX];
static u8 g_set_area[AREA_MAX];
static u8 g_set_block[AREA_MAX];
static Case g_cases[CASES_MAX];
static u32 g_case_count;
static u32 g_case;
static bool g_case_armed;
static Result g_results[CASES_MAX];
static u32 g_frames;
static bool g_have_base;

/** Reads a big-endian u32. */
static u32 be32(const u8* p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

/** Writes a big-endian u32. */
static void put_be32(u8* p, u32 v) {
    p[0] = (u8)(v >> 24);
    p[1] = (u8)(v >> 16);
    p[2] = (u8)(v >> 8);
    p[3] = (u8)v;
}

/** Returns a host pointer to size guest bytes at address, accepting a physical address too. */
static u8* guest(CPUState* cpu, u32 address, u32 size) {
    if (address < 0x80000000u)
        address |= 0x80000000u;
    return get_ram_ptr(cpu, address, size, NULL);
}

/** Returns true when parameter offset o lies in one of the halfwords a scrambled pass keeps equal. */
static bool kept(u32 o) {
    for (u32 i = 0; i < sizeof(kept_halves) / sizeof(kept_halves[0]); i++)
        if (o == kept_halves[i] || o == kept_halves[i] + 1u)
            return true;
    return false;
}

/** Names a pattern for the output. */
static const char* pattern_name(Pattern p) {
    switch (p) {
    case PATTERN_NONE:
        return "untouched";
    case PATTERN_INVERT:
        return "invert";
    case PATTERN_XOR5A:
        return "xor5a";
    case PATTERN_ON_WORDS:
        return "on-words";
    case PATTERN_ON_HIGH:
        return "on-words-high";
    case PATTERN_RUNNING:
        return "adpcm+addresses";
    }
    return "?";
}

/** Adds a case to the list. */
static void add_case(bool running, Pattern pattern, u32 mask) {
    if (g_case_count < CASES_MAX)
        g_cases[g_case_count++] = (Case){running, pattern, mask};
}

/** Builds the case list: controls first, then every single bit in three passes, then the running-voice cases. */
static void build_cases(void) {
    add_case(false, PATTERN_NONE, 0);
    add_case(false, PATTERN_INVERT, 0);
    add_case(false, PATTERN_XOR5A, 0);
    add_case(false, PATTERN_ON_WORDS, 0);
    add_case(false, PATTERN_ON_HIGH, 0);
    for (u32 b = 0; b < BIT_COUNT; b++) {
        add_case(false, PATTERN_INVERT, 1u << b);
        add_case(false, PATTERN_XOR5A, 1u << b);
        add_case(false, PATTERN_ON_WORDS, 1u << b);
        add_case(false, PATTERN_ON_HIGH, 1u << b);
    }
    add_case(false, PATTERN_INVERT, 0xFFFFFFFFu);
    add_case(false, PATTERN_ON_WORDS, 0xFFFFFFFFu);
    add_case(false, PATTERN_ON_HIGH, 0xFFFFFFFFu);
    static const u32 running_masks[] = {0, 0};
    add_case(true, PATTERN_NONE, 0);
    for (u32 i = 0; i < sizeof(running_masks) / sizeof(running_masks[0]); i++)
        add_case(true, PATTERN_RUNNING, running_masks[i]);
}

/**
 * Prepares g_set_area and g_set_block for case c from the state two frames after the acquire: the block as it was, or
 * with the running word set for a running case, and the parameter area made to differ from it where the pattern says.
 */
static void prepare(const Case* c) {
    memcpy(g_set_block, g_base_block, g_compare);
    memcpy(g_set_area, g_base_voice + g_layout.param_area, g_area);
    if (c->running) {
        g_set_block[RUNNING_HALF] = 0;
        g_set_block[RUNNING_HALF + 1u] = 1;
        g_set_area[RUNNING_HALF] = 0;
        g_set_area[RUNNING_HALF + 1u] = 1;
    }
    switch (c->pattern) {
    case PATTERN_NONE:
        break;
    case PATTERN_INVERT:
    case PATTERN_XOR5A: {
        const u8 x = c->pattern == PATTERN_INVERT ? 0xFFu : 0x5Au;
        for (u32 o = POINTER_WORDS_END; o < g_area; o++)
            g_set_area[o] = kept(o) ? g_set_block[o] : (u8)(g_set_block[o] ^ x);
        break;
    }
    case PATTERN_ON_WORDS:
    case PATTERN_ON_HIGH: {
        const u32 byte = c->pattern == PATTERN_ON_WORDS ? 1u : 0u;
        memcpy(g_set_area, g_set_block, g_area);
        for (u32 i = 0; i < sizeof(kept_halves) / sizeof(kept_halves[0]); i++)
            if (kept_halves[i] + 1u < g_area)
                g_set_area[kept_halves[i] + byte] ^= 1u;
        break;
    }
    case PATTERN_RUNNING:
        memcpy(g_set_area, g_set_block, g_area);
        for (u32 o = ADPCM_START; o < ADPCM_END && o < g_area; o++)
            g_set_area[o] = (u8)(g_set_block[o] ^ 0xFFu);
        for (u32 i = 0; i < sizeof(address_words) / sizeof(address_words[0]); i++)
            if (address_words[i] + 4u <= g_area)
                put_be32(g_set_area + address_words[i], be32(g_set_block + address_words[i]) + ADDRESS_STEP);
        break;
    }
}

/** Writes the prepared area and block and the case's mask into guest memory. */
static void arm(CPUState* cpu, const Case* c) {
    u8* voice = guest(cpu, g_voice, g_layout.stride);
    u8* block = guest(cpu, g_block, g_compare);
    if (!voice || !block)
        return;
    memcpy(voice + g_layout.param_area, g_set_area, g_area);
    memcpy(block, g_set_block, g_compare);
    put_be32(voice + g_layout.flag_word, c->mask);
}

/** Puts parameter area, flag word, stop-pending word and block back as they were two frames after the acquire. */
static void restore(CPUState* cpu) {
    if (!g_have_base)
        return;
    u8* voice = guest(cpu, g_voice, g_layout.stride);
    u8* block = guest(cpu, g_block, g_compare);
    if (!voice || !block)
        return;
    memcpy(voice + g_layout.param_area, g_base_voice + g_layout.param_area, g_area);
    memcpy(voice + g_layout.flag_word, g_base_voice + g_layout.flag_word, 4);
    if (g_layout.has_stop_pending_word)
        memcpy(voice + g_layout.stop_pending_word, g_base_voice + g_layout.stop_pending_word, 4);
    memcpy(block, g_base_block, g_compare);
}

/**
 * Returns true when a voice byte outside the parameter area, the flag word and the stop-pending word differs from the
 * state two frames after the acquire, writing each such byte.
 */
static bool header_moved(const u8* voice) {
    bool moved = false;
    for (u32 o = 0; o < g_layout.stride; o++) {
        if (o >= g_layout.param_area && o < g_layout.param_area + g_area)
            continue;
        if (o >= g_layout.flag_word && o < g_layout.flag_word + 4u)
            continue;
        if (g_layout.has_stop_pending_word && o >= g_layout.stop_pending_word && o < g_layout.stop_pending_word + 4u)
            continue;
        if (voice[o] != g_base_voice[o]) {
            fprintf(g_out, "  voice +0x%03" PRIx32 " %02x -> %02x outside the parameter area\n", o, g_base_voice[o],
                    voice[o]);
            moved = true;
        }
    }
    return moved;
}

/** Writes the runs of offsets marked in set as offset+length tokens after label, or nothing when none is marked. */
static void write_runs(const char* label, const bool* set, u32 end) {
    bool any = false;
    for (u32 o = 0; o < end;) {
        if (!set[o]) {
            o++;
            continue;
        }
        u32 n = o;
        while (n < end && set[n])
            n++;
        if (!any)
            fprintf(g_out, "  %s:", label);
        fprintf(g_out, " 0x%" PRIx32 "+%" PRIu32, o, n - o);
        any = true;
        o = n;
    }
    if (any)
        fprintf(g_out, "\n");
}

/** Classifies the bytes of the armed case after one frame, writes them and stores them in r. */
static void evaluate(CPUState* cpu, const Case* c, Result* r) {
    const u8* voice = guest(cpu, g_voice, g_layout.stride);
    const u8* block = guest(cpu, g_block, g_compare);
    memset(r, 0, sizeof(*r));
    if (!voice || !block)
        return;
    const u8* area = voice + g_layout.param_area;
    r->flag_after = be32(voice + g_layout.flag_word);
    for (u32 o = 0; o < g_compare; o++) {
        const bool differs = o < g_area && g_set_area[o] != g_set_block[o];
        if (differs && block[o] == g_set_area[o])
            r->block_took[o] = true;
        else if (block[o] != g_set_block[o])
            r->block_other[o] = true;
    }
    for (u32 o = 0; o < g_area; o++) {
        if (area[o] == g_set_area[o])
            continue;
        if (area[o] == g_set_block[o])
            r->area_took[o] = true;
        else
            r->area_other[o] = true;
    }
    fprintf(g_out, "case %" PRIu32 " %s %s mask 0x%08" PRIx32 ": flag after 0x%08" PRIx32 "\n", g_case,
            c->running ? "running" : "stopped", pattern_name(c->pattern), c->mask, r->flag_after);
    write_runs("block took the area's bytes", r->block_took, g_compare);
    write_runs("block changed to other values", r->block_other, g_compare);
    write_runs("area took the block's bytes", r->area_took, g_area);
    write_runs("area changed to other values", r->area_other, g_area);
    for (u32 o = 0; o < g_compare; o++)
        if (r->block_other[o] || (o < g_area && r->area_other[o]))
            fprintf(g_out, "    +0x%03" PRIx32 " area %02x>%02x block %02x>%02x\n", o, g_set_area[o],
                    o < g_area ? area[o] : 0u, g_set_block[o], block[o]);
}

/** Finds the result of the stopped case with pattern and mask, or NULL. */
static const Result* find(Pattern pattern, u32 mask) {
    for (u32 i = 0; i < g_case_count; i++)
        if (!g_cases[i].running && g_cases[i].pattern == pattern && g_cases[i].mask == mask)
            return &g_results[i];
    return NULL;
}

/**
 * Writes, per mask, the block bytes taken in both scrambled passes and those taken in the two on-word passes (low and
 * high byte); a byte that only one scrambled pass shows as taken is listed apart.
 */
static void summarise(void) {
    fprintf(g_out, "summary per mask: bytes the block took (both scrambled passes; on-word pass)\n");
    for (u32 b = 0; b <= BIT_COUNT; b++) {
        const u32 mask = b == BIT_COUNT ? 0u : 1u << b;
        const Result* a = find(PATTERN_INVERT, mask);
        const Result* x = find(PATTERN_XOR5A, mask);
        const Result* w = find(PATTERN_ON_WORDS, mask);
        const Result* h = find(PATTERN_ON_HIGH, mask);
        if (!a || !x || !w || !h)
            continue;
        bool both[AREA_MAX] = {false};
        bool one[AREA_MAX] = {false};
        for (u32 o = 0; o < g_compare; o++) {
            both[o] = a->block_took[o] && x->block_took[o];
            one[o] = a->block_took[o] != x->block_took[o];
        }
        fprintf(g_out, "mask 0x%08" PRIx32 "\n", mask);
        write_runs("taken", both, g_compare);
        write_runs("taken in one pass only", one, g_compare);
        write_runs("on-word pass taken", w->block_took, g_compare);
        write_runs("on-word high-byte pass taken", h->block_took, g_compare);
    }
}

/** Closes the output and frees the snapshot if it is still held. */
static void finish(void) {
    free(g_all_voices);
    free(g_all_blocks);
    g_all_voices = NULL;
    g_all_blocks = NULL;
    const bool written = !ferror(g_out);
    if (fclose(g_out) != 0 || !written)
        fprintf(stderr, "[axframeprobe] the output file could not be written\n");
    g_out = NULL;
    g_stage = STAGE_DONE;
}

/** Stops the cases early: restores the voice and moves on to freeing it. */
static void stop_cases(CPUState* cpu, const char* why) {
    fprintf(g_out, "stopped: %s\n", why);
    fprintf(stderr, "[axframeprobe] stopped: %s\n", why);
    restore(cpu);
    g_case_armed = false;
    g_stage = STAGE_FREE;
}

static void acquire_or_free(CPUState* cpu);

/**
 * Shortens g_compare so that it ends at the nearest other voice's block above the probed one, as the blocks the voices'
 * parameter areas name show; returns false when the voice array cannot be read.
 */
static bool limit_to_next_block(CPUState* cpu) {
    const u8* voices = guest(cpu, g_layout.array_base, g_layout.stride * g_layout.count);
    if (!voices)
        return false;
    const u32 own = g_block | 0x80000000u;
    for (u32 i = 0; i < g_layout.count; i++) {
        const u32 other = be32(voices + i * g_layout.stride + g_layout.param_area + 4u) | 0x80000000u;
        if (other > own && other - own < g_compare)
            g_compare = other - own;
    }
    return true;
}

/**
 * Filter on the frame function's entry: acquires the voice at the chosen frame, settles, evaluates the armed case and
 * arms the next one, and frees the voice at the frame after the last case.
 */
static bool on_frame(CPUState* cpu) {
    g_seen++;
    if ((g_stage == STAGE_WAIT && g_seen >= g_at) || g_stage == STAGE_FREE) {
        acquire_or_free(cpu);
        return false;
    }
    if (g_stage == STAGE_SETTLE) {
        if (g_settle > 0) {
            g_settle--;
            return false;
        }
        const u8* voice = guest(cpu, g_voice, g_layout.stride);
        if (!voice) {
            fprintf(g_out, "stopped: the voice cannot be read\n");
            g_stage = STAGE_FREE;
            return false;
        }
        g_block = be32(voice + g_layout.param_area + 4u);
        if (!limit_to_next_block(cpu)) {
            fprintf(g_out, "stopped: the voice array cannot be read\n");
            g_stage = STAGE_FREE;
            return false;
        }
        if (g_compare < g_area) {
            fprintf(g_out, "stopped: another voice's block starts 0x%" PRIx32 " bytes after this one's\n", g_compare);
            g_stage = STAGE_FREE;
            return false;
        }
        const u8* block = guest(cpu, g_block, g_compare);
        if (!block || be32(block + 4u) != g_block) {
            fprintf(g_out, "stopped: the block address 0x%08" PRIx32 " in the parameter area is not the block's own\n",
                    g_block);
            g_stage = STAGE_FREE;
            return false;
        }
        memcpy(g_base_voice, voice, g_layout.stride);
        memcpy(g_base_block, block, g_compare);
        g_have_base = true;
        fprintf(g_out,
                "voice 0x%08" PRIx32 " block 0x%08" PRIx32 " span 0x%" PRIx32 " flag word after settling 0x%08" PRIx32
                "\n",
                g_voice, g_block, g_compare, be32(voice + g_layout.flag_word));
        g_stage = STAGE_CASES;
        g_case = 0;
    } else if (g_stage == STAGE_CASES && g_case_armed) {
        g_frames++;
        evaluate(cpu, &g_cases[g_case], &g_results[g_case]);
        const u8* voice = guest(cpu, g_voice, g_layout.stride);
        if (!voice || header_moved(voice)) {
            stop_cases(cpu, "a voice word outside the parameter area changed");
            return false;
        }
        const u8* block = guest(cpu, g_block, g_compare);
        if (!block || be32(block + 4u) != g_block) {
            stop_cases(cpu, "the block's own address changed");
            return false;
        }
        restore(cpu);
        g_case_armed = false;
        g_case++;
    } else {
        return false;
    }
    if (g_case >= g_case_count) {
        summarise();
        g_stage = STAGE_FREE;
        return false;
    }
    prepare(&g_cases[g_case]);
    arm(cpu, &g_cases[g_case]);
    g_case_armed = true;
    return false;
}

/**
 * Copies every voice, and the block each voice's parameter area names, before the acquire changes one of them; a block
 * that cannot be read is kept as zeros.
 */
static void snapshot_all(CPUState* cpu) {
    const u8* voices = guest(cpu, g_layout.array_base, g_layout.stride * g_layout.count);
    if (!voices)
        return;
    memcpy(g_all_voices, voices, g_layout.stride * g_layout.count);
    for (u32 i = 0; i < g_layout.count; i++) {
        const u8* block = guest(cpu, be32(voices + i * g_layout.stride + g_layout.param_area + 4u), g_compare);
        if (block)
            memcpy(g_all_blocks + i * g_compare, block, g_compare);
    }
}

/** At the chosen frame: acquires the voice; after the cases: frees it and compares it with the voice as found. */
static void acquire_or_free(CPUState* cpu) {
    if (g_stage == STAGE_WAIT) {
        snapshot_all(cpu);
        const u32 args[] = {PRIORITY_HIGHEST, 0, 0};
        u32 voice = 0;
        if (!events_call_value(cpu, g_acquire, args, 3, &voice) || !voice) {
            fprintf(g_out, "stopped: the acquire returned no voice\n");
            finish();
            return;
        }
        const u32 offset = voice - g_layout.array_base;
        if (voice < g_layout.array_base || offset % g_layout.stride != 0 ||
            offset / g_layout.stride >= g_layout.count) {
            fprintf(g_out, "stopped: the acquire returned 0x%08" PRIx32 ", not a voice of the array\n", voice);
            finish();
            return;
        }
        g_voice = voice;
        memcpy(g_found_voice, g_all_voices + offset, g_layout.stride);
        memcpy(g_found_block, g_all_blocks + offset / g_layout.stride * g_compare, g_compare);
        free(g_all_voices);
        free(g_all_blocks);
        g_all_voices = NULL;
        g_all_blocks = NULL;
        fprintf(g_out, "acquired voice %" PRIu32 " at frame %" PRIu32 "\n", offset / g_layout.stride, g_seen);
        g_settle = SETTLE_FRAMES;
        g_stage = STAGE_SETTLE;
    } else if (g_stage == STAGE_FREE) {
        restore(cpu);
        const u32 args[] = {g_voice};
        if (!events_call(cpu, g_free, args, 1))
            fprintf(g_out, "the free did not return\n");
        const u8* voice = guest(cpu, g_voice, g_layout.stride);
        const u8* block = g_have_base ? guest(cpu, g_block, g_compare) : NULL;
        u32 differ = 0;
        for (u32 o = 0; voice && o < g_layout.stride; o++)
            if (voice[o] != g_found_voice[o]) {
                fprintf(g_out, "after the free: voice +0x%03" PRIx32 " %02x, before the acquire %02x\n", o, voice[o],
                        g_found_voice[o]);
                differ++;
            }
        for (u32 o = 0; block && o < g_compare; o++)
            if (block[o] != g_found_block[o]) {
                fprintf(g_out, "after the free: block +0x%03" PRIx32 " %02x, before the acquire %02x\n", o, block[o],
                        g_found_block[o]);
                differ++;
            }
        fprintf(g_out,
                "freed at frame %" PRIu32 "; %" PRIu32 " frames measured; %" PRIu32
                " bytes differ from before the acquire\n",
                g_seen, g_frames, differ);
        fprintf(stderr, "[axframeprobe] done: %" PRIu32 " frames measured, %" PRIu32 " bytes differ after the free\n",
                g_frames, differ);
        finish();
    }
}

/** Reads a whole small text file, or returns NULL. */
static char* read_text(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f)
        return NULL;
    char* text = (char*)malloc(LAYOUT_TEXT_MAX + 1u);
    const size_t n = text ? fread(text, 1, LAYOUT_TEXT_MAX, f) : 0;
    const bool whole = text && feof(f) && !ferror(f);
    fclose(f);
    if (!whole) {
        free(text);
        return NULL;
    }
    text[n] = '\0';
    return text;
}

/**
 * Opens path for writing, without truncating it, only if its last component is, or becomes, a regular file and not a
 * link. created tells whether this call made the file.
 */
static FILE* open_output(const char* path, bool* created) {
    const int flags = O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;
    int fd = open(path, flags | O_CREAT | O_EXCL, 0600);
    *created = fd >= 0;
    if (fd < 0)
        fd = open(path, flags);
    if (fd < 0)
        return NULL;
    struct stat info;
    FILE* file = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) ? fdopen(fd, "w") : NULL;
    if (!file) {
        close(fd);
        if (*created)
            unlink(path);
    }
    return file;
}

/** Reports why the probe does not start. */
static void refuse(const char* why) {
    fprintf(stderr, "[axframeprobe] %s, not probing\n", why);
}

void axframeprobe_init(CPUState* cpu, const SymMap* map, const char* private_dir, const char* layout_path) {
    (void)cpu;
    const char* path = getenv("THAWMERE_AXFRAMEPROBE");
    if (!path || !*path)
        return;
    static const char* const others[] = {"THAWMERE_RVLAX", "THAWMERE_AXTRACE", "THAWMERE_AXPROBE"};
    for (u32 i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        const char* value = getenv(others[i]);
        if (value && *value && strcmp(value, "0") != 0) {
            char why[96];
            snprintf(why, sizeof(why), "%s is set", others[i]);
            refuse(why);
            return;
        }
    }
    if (!audio_sink_path_allowed(private_dir, path)) {
        refuse("the output file is not inside the private directory");
        return;
    }
    char* text = read_text(layout_path);
    char error[256] = "";
    const bool read = text != NULL;
    const bool parsed = read && rvlax_layout_parse(text, &g_layout, error, sizeof(error));
    free(text);
    if (!parsed) {
        char why[320];
        snprintf(why, sizeof(why), "the voice layout descriptor cannot be read (%s)",
                 read ? error : "no readable file");
        refuse(why);
        return;
    }
    g_area = RVLAX_PARAM_AREA_SIZE;
    g_compare = g_layout.stride - g_layout.param_area;
    if (g_layout.stride > VOICE_MAX || g_compare > AREA_MAX || g_compare < g_area) {
        refuse("the voice layout does not fit the probe's buffers");
        return;
    }
    const char* at = getenv("THAWMERE_AXFRAMEPROBE_AT");
    g_at = 3000;
    if (at && *at) {
        char* end = NULL;
        const unsigned long v = strtoul(at, &end, 10);
        if (*end || v == 0 || v > 1000000ul) {
            refuse("THAWMERE_AXFRAMEPROBE_AT is not a frame number from 1 to 1000000");
            return;
        }
        g_at = (u32)v;
    }
    g_acquire = sym_map_address_of(map, "AXAcquireVoice");
    g_free = sym_map_address_of(map, "AXFreeVoice");
    const u32 frame = sym_map_address_of(map, "__AXOutNewFrame");
    if (!g_acquire || !g_free || !frame) {
        refuse("a function the probe needs is not in the map");
        return;
    }
    if (hooks_has_handler(frame) || hooks_replaced(g_acquire) || hooks_replaced(g_free)) {
        refuse("a function the probe needs is already hooked");
        return;
    }
    g_all_voices = (u8*)calloc(g_layout.count, g_layout.stride);
    g_all_blocks = (u8*)calloc(g_layout.count, g_compare);
    if (!g_all_voices || !g_all_blocks) {
        free(g_all_voices);
        free(g_all_blocks);
        g_all_voices = NULL;
        g_all_blocks = NULL;
        refuse("no memory for the snapshot");
        return;
    }
    bool created = false;
    g_out = open_output(path, &created);
    if (!g_out) {
        free(g_all_voices);
        free(g_all_blocks);
        g_all_voices = NULL;
        g_all_blocks = NULL;
        refuse("the output file cannot be opened");
        return;
    }
    if (ftruncate(fileno(g_out), 0) != 0 || !hooks_filter(map, "__AXOutNewFrame", on_frame)) {
        fclose(g_out);
        g_out = NULL;
        if (created)
            unlink(path);
        free(g_all_voices);
        free(g_all_blocks);
        g_all_voices = NULL;
        g_all_blocks = NULL;
        refuse("the output file or a hook cannot be set up");
        return;
    }
    build_cases();
    g_stage = STAGE_WAIT;
}
