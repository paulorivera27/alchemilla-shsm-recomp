// SPDX-License-Identifier: GPL-3.0-or-later
#include "axprobe.h"

#include "audio_sink.h"
#include "boot.h"
#include "events.h"
#include "hooks.h"

#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VOICE_BYTES 0x400u
#define BLOCK_BYTES 0x100u
#define STACK_BYTES 0x2000u
#define SCRATCH_BYTES (VOICE_BYTES + BLOCK_BYTES + STACK_BYTES)
#define BLOCK_FILL 0xEEu
#define BLOCK_HALVES_MAX 20u
#define ARGS_MAX 6u
#define PASSES_MAX 5u
#define OTHER_LINES_MAX 8u

/** How a setter takes its arguments after the voice pointer. */
typedef enum Shape { SHAPE_WORDS, SHAPE_BLOCK, SHAPE_FLOAT } Shape;

/** One call to make: the setter, its argument values and the halfwords of its argument structure. */
typedef struct Case {
    const char* name;
    const char* label;
    Shape shape;
    u32 count;
    u32 words[ARGS_MAX];
    u16 block[BLOCK_HALVES_MAX];
    float value;
} Case;

static FILE* g_out;
static const SymMap* g_map;
static u32 g_voice;
static u32 g_block;
static u8* g_ram_before;
static u8* g_exram_before;
static bool g_done;
static u32 g_calls;
static u32 g_failed;
static u32 g_replaced_not_run;

/** Fills a structure of halves halfwords with distinct made-up values. */
static void counting_block(Case* c, u32 halves, u16 base) {
    c->count = halves;
    for (u32 i = 0; i < halves; i++)
        c->block[i] = (u16)(base + i * 0x0111u);
}

/**
 * Writes a line for every byte of the guest region [base, base + size) that differs from before, other than the
 * scratch memory (voice, argument block and stack). Returns the count so far, of which only the first few are written.
 */
static u32 report_other(const u8* now, const u8* before, u32 base, u32 size, u32 printed) {
    if (memcmp(now, before, size) == 0)
        return printed;
    for (u32 i = 0; i < size; i++) {
        if (now[i] == before[i] || base + i - g_voice < SCRATCH_BYTES)
            continue;
        if (printed < OTHER_LINES_MAX)
            fprintf(g_out, "  outside the scratch memory: %08" PRIx32 " %02x -> %02x\n", base + i, before[i], now[i]);
        printed++;
    }
    return printed;
}

/** Writes the count of changes outside the scratch memory when more were found than written line by line. */
static void report_total(u32 other) {
    if (other > OTHER_LINES_MAX)
        fprintf(g_out, "  outside the scratch memory: %" PRIu32 " bytes in all\n", other);
}

/** Snapshots guest memory before a call. */
static void snapshot(const CPUState* cpu) {
    memcpy(g_ram_before, cpu->ram, cpu->ram_size);
    if (g_exram_before)
        memcpy(g_exram_before, cpu->exram, cpu->exram_size);
}

/** Adds the changes outside the scratch memory since the last snapshot to other. */
static u32 changes_since_snapshot(const CPUState* cpu, u32 other) {
    other = report_other(cpu->ram, g_ram_before, 0x80000000u, cpu->ram_size, other);
    if (g_exram_before)
        other = report_other(cpu->exram, g_exram_before, 0x90000000u, cpu->exram_size, other);
    return other;
}

/**
 * Calls function on the scratch stack and counts the call, a call that did not return and a replacement that did not
 * answer.
 */
static bool call_on_scratch(CPUState* cpu, u32 function, const u32* args, u32 argc) {
    const u32 stack = cpu->gpr[1];
    cpu->gpr[1] = g_voice + SCRATCH_BYTES - 0x20u;
    const u64 handled = hooks_handled();
    const bool returned = events_call(cpu, function, args, argc);
    cpu->gpr[1] = stack;
    g_calls++;
    if (!returned)
        g_failed++;
    if (hooks_replaced(function) && hooks_handled() == handled)
        g_replaced_not_run++;
    return returned;
}

/** Calls the case's setter once on the scratch voice; the voice and the argument block must be prepared. */
static bool invoke(CPUState* cpu, const Case* c, u32 function) {
    u32 args[ARGS_MAX + 1u] = {g_voice};
    u32 argc = 1;
    if (c->shape == SHAPE_BLOCK) {
        args[argc++] = g_block;
    } else if (c->shape == SHAPE_WORDS) {
        for (u32 i = 0; i < c->count; i++)
            args[argc++] = c->words[i];
    }
    const f64 fpr = cpu->fpr[1];
    const f64 ps1 = cpu->ps1[1];
    if (c->shape == SHAPE_FLOAT) {
        cpu->fpr[1] = (f64)c->value;
        cpu->ps1[1] = (f64)c->value;
    }
    const bool returned = call_on_scratch(cpu, function, args, argc);
    cpu->fpr[1] = fpr;
    cpu->ps1[1] = ps1;
    return returned;
}

/**
 * Prepares the argument block, calls the case's setter once on a scratch voice holding initial, copies the voice into
 * result and adds the changes outside the scratch memory to other.
 */
static void run_pass(CPUState* cpu, const Case* c, u32 function, const u8* initial, u8* result, u32* other) {
    u8* voice = get_ram_ptr(cpu, g_voice, SCRATCH_BYTES, NULL);
    u8* block = voice + VOICE_BYTES;
    memcpy(voice, initial, VOICE_BYTES);
    memset(block, BLOCK_FILL, BLOCK_BYTES);
    if (c->shape == SHAPE_BLOCK)
        for (u32 i = 0; i < c->count; i++) {
            block[2u * i] = (u8)(c->block[i] >> 8);
            block[2u * i + 1u] = (u8)c->block[i];
        }
    u8 prepared[BLOCK_BYTES];
    memcpy(prepared, block, BLOCK_BYTES);
    snapshot(cpu);
    if (!invoke(cpu, c, function))
        fprintf(g_out, "  the call did not return\n");
    memcpy(result, voice, VOICE_BYTES);
    for (u32 i = 0; i < BLOCK_BYTES; i++)
        if (block[i] != prepared[i])
            fprintf(g_out, "  argument block +0x%02" PRIx32 " %02x -> %02x\n", i, prepared[i], block[i]);
    *other = changes_since_snapshot(cpu, *other);
}

/** Fills a voice image so that every halfword holds value. */
static void fill_halfwords(u8* image, u16 value) {
    for (u32 i = 0; i < VOICE_BYTES; i += 2u) {
        image[i] = (u8)(value >> 8);
        image[i + 1u] = (u8)value;
    }
}

/**
 * For a setter with one argument word: for every halfword of the voice the fill passes changed, sets that halfword
 * alone to the argument in an otherwise 0xA5 and then 0x5A voice, calls again and writes what changed. This shows
 * whether a field already holding the argument changes what the call writes.
 */
static void run_presets(CPUState* cpu, const Case* c, u32 function, const bool* touched, u32* other) {
    u8 initial[VOICE_BYTES];
    u8 result[VOICE_BYTES];
    static const u8 backgrounds[] = {0xA5u, 0x5Au};
    for (u32 n = 0; n < VOICE_BYTES; n++) {
        const u32 at = n & ~1u;
        const u32 background = n & 1u;
        if (!touched[at] && !touched[at + 1u])
            continue;
        memset(initial, backgrounds[background], VOICE_BYTES);
        initial[at] = (u8)(c->words[0] >> 8);
        initial[at + 1u] = (u8)c->words[0];
        run_pass(cpu, c, function, initial, result, other);
        fprintf(g_out, "  preset +0x%03" PRIx32 "=%02x%02x over %02x:", at, initial[at], initial[at + 1u],
                backgrounds[background]);
        bool any = false;
        for (u32 offset = 0; offset < VOICE_BYTES; offset++)
            if (result[offset] != initial[offset]) {
                fprintf(g_out, " +0x%03" PRIx32 " %02x>%02x", offset, initial[offset], result[offset]);
                any = true;
            }
        fprintf(g_out, "%s\n", any ? "" : " no change");
    }
}

/**
 * Runs one case once per fill byte, and for a one-word argument once more with every halfword of the voice equal to
 * it, and writes which bytes of the scratch voice changed from the initial contents.
 */
static void run_case(CPUState* cpu, const Case* c) {
    const u32 function = sym_map_address_of(g_map, c->name);
    fprintf(g_out, "case %s %s\n", c->name, c->label);
    if (!function) {
        fprintf(g_out, "  not in the map\n");
        return;
    }
    static const u8 fills[] = {0x00u, 0xFFu, 0xA5u, 0x5Au};
    const u32 fill_count = sizeof(fills);
    const bool one_word = c->shape == SHAPE_WORDS && c->count == 1u;
    const u32 pass_count = fill_count + (one_word ? 1u : 0u);
    u8 initial[PASSES_MAX][VOICE_BYTES];
    u8 results[PASSES_MAX][VOICE_BYTES];
    u32 other = 0;
    for (u32 f = 0; f < pass_count; f++) {
        if (f < fill_count)
            memset(initial[f], fills[f], VOICE_BYTES);
        else
            fill_halfwords(initial[f], (u16)c->words[0]);
        run_pass(cpu, c, function, initial[f], results[f], &other);
    }
    bool touched[VOICE_BYTES] = {false};
    for (u32 offset = 0; offset < VOICE_BYTES; offset++) {
        for (u32 f = 0; f < pass_count; f++)
            touched[offset] = touched[offset] || results[f][offset] != initial[f][offset];
        if (!touched[offset])
            continue;
        fprintf(g_out, "  +0x%03" PRIx32, offset);
        for (u32 f = 0; f < pass_count; f++)
            fprintf(g_out, " %02x>%02x", initial[f][offset], results[f][offset]);
        fprintf(g_out, "\n");
    }
    if (one_word)
        run_presets(cpu, c, function, touched, &other);
    report_total(other);
}

/** Runs a case whose arguments after the voice are the given words. */
static void run_words(CPUState* cpu, const char* name, u32 count, const u32* words) {
    char label[96] = "";
    Case c = {name, label, SHAPE_WORDS, count, {0}, {0}, 0.0f};
    for (u32 i = 0; i < count; i++) {
        c.words[i] = words[i];
        const size_t used = strlen(label);
        snprintf(label + used, sizeof(label) - used, "%s0x%" PRIx32, i ? "," : "", words[i]);
    }
    run_case(cpu, &c);
}

/** Runs a case that passes a pointer to a structure of made-up halfwords, with the first halfwords given. */
static void run_block(CPUState* cpu, const char* name, u32 halves, u32 lead_count, const u16* lead) {
    char label[96] = "";
    Case c = {name, label, SHAPE_BLOCK, 0, {0}, {0}, 0.0f};
    counting_block(&c, halves, 0x1234u);
    snprintf(label, sizeof(label), "block of %" PRIu32 " halfwords from 0x1234 step 0x111", halves);
    for (u32 i = 0; i < lead_count; i++) {
        c.block[i] = lead[i];
        const size_t used = strlen(label);
        snprintf(label + used, sizeof(label) - used, ", [%" PRIu32 "]=0x%x", i, lead[i]);
    }
    run_case(cpu, &c);
}

/** Runs every one-argument setter case. */
static void probe_words(CPUState* cpu) {
    static const u32 values[] = {0,       1,       2,        3,        4,        5,           0x0101u,
                                 0x1234u, 0xFFFFu, 0x10000u, 0x10001u, 0x20000u, 0xFFFF0000u, 0xFFFFFFFFu};
    static const char* const names[] = {"AXSetVoiceState", "AXSetVoiceType", "AXSetVoiceSrcType", "AXSetVoiceRmtOn",
                                        "AXSetVoiceCurrentAddr"};
    for (u32 n = 0; n < sizeof(names) / sizeof(names[0]); n++)
        for (u32 v = 0; v < sizeof(values) / sizeof(values[0]); v++)
            run_words(cpu, names[n], 1, &values[v]);
    static const u32 addresses[] = {0x12345678u, 0x80000000u, 0xC0000000u};
    for (u32 v = 0; v < sizeof(addresses) / sizeof(addresses[0]); v++)
        run_words(cpu, "AXSetVoiceCurrentAddr", 1, &addresses[v]);
    static const u32 pair[] = {0x1234u, 0x5678u};
    static const u32 wide_pair[] = {0x1ABCDu, 0xFFFF5678u};
    run_words(cpu, "AXSetVoiceLpfCoefs", 2, pair);
    run_words(cpu, "AXSetVoiceLpfCoefs", 2, wide_pair);
    static const u32 five[] = {0x1111u, 0x2222u, 0x3333u, 0x4444u, 0x5555u};
    static const u32 wide_five[] = {0x1ABCDu, 0xFFFF0001u, 0x28000u, 0x7FFFFFFFu, 0x10000u};
    run_words(cpu, "AXSetVoiceBiquadCoefs", 5, five);
    run_words(cpu, "AXSetVoiceBiquadCoefs", 5, wide_five);
}

/** Runs the ratio setter over ordinary and edge values. */
static void probe_ratio(CPUState* cpu) {
    const float values[] = {0.0f,  1.0f,     0.5f,      1.5f,  0.333333f, 3.999999f,  4.0f,       100.0f,
                            1e-6f, -0.0f,    -1e-6f,    -1.0f, 65535.0f,  65535.996f, 65536.0f,   70000.0f,
                            1e20f, INFINITY, -INFINITY, NAN,   -NAN,      2.0000153f, 0.0000153f, 0.99999994f};
    for (u32 v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
        char label[48];
        snprintf(label, sizeof(label), "%.9g", (double)values[v]);
        const Case c = {"AXSetVoiceSrcRatio", label, SHAPE_FLOAT, 0, {0}, {0}, values[v]};
        run_case(cpu, &c);
    }
}

/** Runs every setter that takes a pointer to a structure. */
static void probe_blocks(CPUState* cpu) {
    static const u16 formats[] = {0x0000u, 0x000Au, 0x0019u, 0x0001u, 0x0002u, 0x0009u, 0x000Bu,
                                  0x0018u, 0x001Au, 0x00FFu, 0x0100u, 0x010Au, 0x0A00u, 0xFFFFu};
    for (u32 f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
        for (u16 loop = 0; loop < 2u; loop++) {
            const u16 lead[] = {loop, formats[f]};
            run_block(cpu, "AXSetVoiceAddr", 8, 2, lead);
        }
    run_block(cpu, "AXSetVoiceAdpcm", 20, 0, NULL);
    run_block(cpu, "AXSetVoiceSrc", 7, 0, NULL);
    run_block(cpu, "AXSetVoiceAdpcmLoop", 3, 0, NULL);
    for (u16 on = 0; on < 3u; on++) {
        run_block(cpu, "AXSetVoiceLpf", 4, 1, &on);
        run_block(cpu, "AXSetVoiceBiquad", 10, 1, &on);
    }
}

/** Calls the low-pass coefficient helper over a range of frequencies and writes both results. */
static void probe_coefficients(CPUState* cpu) {
    const u32 function = sym_map_address_of(g_map, "AXGetLpfCoefs");
    fprintf(g_out, "case AXGetLpfCoefs frequency -> first and second output\n");
    if (!function) {
        fprintf(g_out, "  not in the map\n");
        return;
    }
    static const u32 frequencies[] = {0,    1,     10,    100,   250,   500,   1000,  2000,  4000,  6000,
                                      8000, 12000, 15999, 16000, 16001, 20000, 24000, 32000, 48000, 65535};
    u8* block = get_ram_ptr(cpu, g_block, BLOCK_BYTES, NULL);
    for (u32 i = 0; i < sizeof(frequencies) / sizeof(frequencies[0]); i++) {
        memset(block, BLOCK_FILL, BLOCK_BYTES);
        const u32 args[] = {frequencies[i], g_block, g_block + 8u};
        snapshot(cpu);
        if (!call_on_scratch(cpu, function, args, 3)) {
            fprintf(g_out, "  %" PRIu32 ": the call did not return\n", frequencies[i]);
            continue;
        }
        report_total(changes_since_snapshot(cpu, 0));
        for (u32 k = 0; k < BLOCK_BYTES; k++)
            if (k != 0 && k != 1u && k != 8u && k != 9u && block[k] != BLOCK_FILL)
                fprintf(g_out, "  argument block +0x%02" PRIx32 " %02x -> %02x\n", k, BLOCK_FILL, block[k]);
        fprintf(g_out, "  %" PRIu32 " -> %02x%02x %02x%02x\n", frequencies[i], block[0], block[1], block[8], block[9]);
    }
}

/** Calls the low-pass coefficient helper with every 16-bit frequency and writes each pair of results. */
static void sweep_coefficients(CPUState* cpu) {
    const u32 function = sym_map_address_of(g_map, "AXGetLpfCoefs");
    if (!function)
        return;
    fprintf(g_out, "sweep AXGetLpfCoefs frequency first second\n");
    u8* block = get_ram_ptr(cpu, g_block, BLOCK_BYTES, NULL);
    for (u32 frequency = 0; frequency <= 0xFFFFu; frequency++) {
        memset(block, BLOCK_FILL, BLOCK_BYTES);
        const u32 args[] = {frequency, g_block, g_block + 8u};
        if (!call_on_scratch(cpu, function, args, 3)) {
            fprintf(g_out, "  %" PRIu32 ": the call did not return\n", frequency);
            return;
        }
        fprintf(g_out, "  %" PRIu32 " %02x%02x %02x%02x\n", frequency, block[0], block[1], block[8], block[9]);
    }
}

/** Closes the output if it is open and frees the memory snapshots. */
static void release(void) {
    if (g_out)
        fclose(g_out);
    g_out = NULL;
    free(g_ram_before);
    free(g_exram_before);
    g_ram_before = NULL;
    g_exram_before = NULL;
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

/** Gives up before probing: reports why, removes the output file when this run made it and releases everything. */
static void abandon(const char* path, bool created, const char* why) {
    fprintf(stderr, "[axprobe] %s, not probing\n", why);
    g_done = true;
    if (created)
        unlink(path);
    release();
}

/** Filter on the retrace wait: runs every case once, then lets the wait run. */
static bool probe_once(CPUState* cpu) {
    if (g_done)
        return false;
    g_done = true;
    probe_words(cpu);
    probe_ratio(cpu);
    probe_blocks(cpu);
    probe_coefficients(cpu);
    sweep_coefficients(cpu);
    const bool written = !ferror(g_out);
    if (fclose(g_out) != 0 || !written)
        fprintf(stderr, "[axprobe] the output file could not be written\n");
    g_out = NULL;
    release();
    fprintf(stderr, "[axprobe] done: %" PRIu32 " calls, %" PRIu32 " not returned, %" PRIu32 " replacements not run\n",
            g_calls, g_failed, g_replaced_not_run);
    return false;
}

void axprobe_init(CPUState* cpu, const SymMap* map, const char* private_dir) {
    const char* path = getenv("THAWMERE_AXPROBE");
    if (!path || !*path)
        return;
    const char* trace = getenv("THAWMERE_AXTRACE");
    if (trace && *trace) {
        fprintf(stderr, "[axprobe] THAWMERE_AXTRACE is set and would record the probe's calls, not probing\n");
        return;
    }
    if (!audio_sink_path_allowed(private_dir, path)) {
        fprintf(stderr, "[axprobe] %s is not inside the private directory, not probing\n", path);
        return;
    }
    const u32 wait = sym_map_address_of(map, "VIWaitForRetrace");
    if (!wait || hooks_has_handler(wait)) {
        fprintf(stderr, "[axprobe] the retrace wait cannot be hooked, not probing\n");
        return;
    }
    g_ram_before = (u8*)malloc(cpu->ram_size);
    g_exram_before = cpu->exram ? (u8*)malloc(cpu->exram_size) : NULL;
    bool created = false;
    g_out = open_output(path, &created);
    if (!g_ram_before || (cpu->exram && !g_exram_before) || !g_out) {
        abandon(path, created, "no memory or output file");
        return;
    }
    if (!hooks_filter(map, "VIWaitForRetrace", probe_once)) {
        abandon(path, created, "the retrace wait cannot be hooked");
        return;
    }
    const u32 scratch = boot_reserve(cpu, SCRATCH_BYTES);
    if (!scratch || !get_ram_ptr(cpu, scratch, SCRATCH_BYTES, NULL)) {
        abandon(path, created, "no scratch memory");
        return;
    }
    if (ftruncate(fileno(g_out), 0) != 0) {
        abandon(path, created, "the output file cannot be emptied");
        return;
    }
    g_voice = scratch;
    g_block = scratch + VOICE_BYTES;
    g_map = map;
}
