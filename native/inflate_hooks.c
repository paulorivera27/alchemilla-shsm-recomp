// SPDX-License-Identifier: GPL-3.0-or-later
#include "inflate_hooks.h"

#include "hooks.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib-ng.h>

#define GUEST_STREAM_SIZE 56u
#define ZS_NEXT_IN 0x00u
#define ZS_AVAIL_IN 0x04u
#define ZS_TOTAL_IN 0x08u
#define ZS_NEXT_OUT 0x0Cu
#define ZS_AVAIL_OUT 0x10u
#define ZS_TOTAL_OUT 0x14u
#define ZS_MSG 0x18u
#define ZS_STATE 0x1Cu
#define ZS_DATA_TYPE 0x2Cu
#define ZS_ADLER 0x30u
#define DEFAULT_WINDOW_BITS 15
#define GUEST_ZLIB_MAJOR '1'
#define STREAMS_MAX INFLATE_HOOKS_STREAMS
#define DIGEST_START 0xCBF29CE484222325ull

typedef enum { MODE_NATIVE, MODE_DIGEST, MODE_CHECK, MODE_GAME } ZlibMode;

typedef struct {
    u32 guest;
    bool used;
    bool broken;
    bool raw;
    zng_stream z;
} Stream;

typedef struct {
    bool active;
    Stream* stream;
    u32 strm;
    u32 next_in;
    u32 avail_in;
    u32 next_out;
    u32 avail_out;
    int flush;
} PendingInflate;

static ZlibMode g_mode = MODE_NATIVE;
static Stream g_streams[STREAMS_MAX];
static Stream* g_last;
static u8* g_in_copy;
static u8* g_out_copy;
static u32 g_in_cap;
static u32 g_out_cap;
static PendingInflate g_pending;

static InflateHooksStats g_stats;
static u64 g_first_mismatch;
static char g_first_detail[160];

/** Folds size bytes into the output digest (FNV-1a, 64 bits). */
static void fold(const u8* bytes, u32 size) {
    u64 h = g_stats.digest;
    for (u32 i = 0; i < size; i++)
        h = (h ^ bytes[i]) * 0x100000001B3ull;
    g_stats.digest = h;
}

/** Folds a 32-bit value into the output digest, low byte first. */
static void fold32(u32 value) {
    const u8 b[4] = {(u8)value, (u8)(value >> 8), (u8)(value >> 16), (u8)(value >> 24)};
    fold(b, 4u);
}

/**
 * Folds the produced bytes of one inflate call as the guest sees them, and at a stream end its total_out and adler.
 * The digest does not depend on guest addresses, so digest and check runs can be compared.
 */
static void fold_call(CPUState* cpu, u32 strm, u32 out, u32 produced, int ret) {
    const u8* bytes = produced ? guest_range(cpu, out, produced) : NULL;
    if (bytes)
        fold(bytes, produced);
    else if (produced)
        g_stats.digest_gaps++;
    if (ret == Z_STREAM_END) {
        fold32(mem_read32(cpu, strm + ZS_TOTAL_OUT));
        fold32(mem_read32(cpu, strm + ZS_ADLER));
    }
}

/** Returns the stream bound to guest address strm, or NULL. */
static Stream* find_stream(u32 strm) {
    if (g_last && g_last->used && g_last->guest == strm)
        return g_last;
    for (u32 i = 0; i < STREAMS_MAX; i++) {
        if (g_streams[i].used && g_streams[i].guest == strm) {
            g_last = &g_streams[i];
            return g_last;
        }
    }
    return NULL;
}

/** Ends and frees the host stream of s. */
static void drop_stream(Stream* s) {
    zng_inflateEnd(&s->z);
    s->used = false;
    if (g_last == s)
        g_last = NULL;
}

/**
 * Returns true for the window bits zlib 1.x accepts from its init: 8 to 15, negated for a raw stream, plus 16 for a
 * gzip stream or 32 for automatic detection. Later zlib also accepts 0; the guest's version refuses it.
 */
static bool window_bits_ok(int wbits) {
    if (wbits < 0)
        return wbits >= -15 && wbits <= -8;
    return wbits < 48 && (wbits & 15) >= 8;
}

/**
 * Starts a host stream for guest strm with window bits wbits, replacing one already bound there. Returns zlib's code;
 * Z_MEM_ERROR with *out NULL when the table is full.
 */
static int open_stream(u32 strm, int wbits, Stream** out) {
    *out = NULL;
    if (!window_bits_ok(wbits))
        return Z_STREAM_ERROR;
    Stream* s = find_stream(strm);
    if (s)
        drop_stream(s);
    for (u32 i = 0; i < STREAMS_MAX && !s; i++) {
        if (!g_streams[i].used)
            s = &g_streams[i];
    }
    if (!s)
        return Z_MEM_ERROR;
    memset(&s->z, 0, sizeof(s->z));
    const int ret = zng_inflateInit2(&s->z, wbits);
    if (ret != Z_OK)
        return ret;
    s->guest = strm;
    s->used = true;
    s->broken = false;
    s->raw = wbits < 0;
    *out = s;
    return Z_OK;
}

/** Returns true when the guest version string and stream size match the zlib 1.x layout this adapter implements. */
static bool version_ok(CPUState* cpu, u32 version, u32 size) {
    return version && guest_range(cpu, version, 1u) && mem_read8(cpu, version) == (u8)GUEST_ZLIB_MAJOR &&
           size == GUEST_STREAM_SIZE;
}

/** Shared body of the two native init filters: binds a host stream or leaves the call to the game. */
static bool native_init(CPUState* cpu, u32 strm, int wbits, u32 version, u32 size) {
    if (!version_ok(cpu, version, size)) {
        hook_return(cpu, (u32)Z_VERSION_ERROR);
        return true;
    }
    if (!strm) {
        hook_return(cpu, (u32)Z_STREAM_ERROR);
        return true;
    }
    if (!guest_range(cpu, strm, GUEST_STREAM_SIZE)) {
        g_stats.left_to_game++;
        return false;
    }
    Stream* s = NULL;
    const int ret = open_stream(strm, wbits, &s);
    if (ret == Z_MEM_ERROR && !s) {
        g_stats.left_to_game++;
        return false;
    }
    mem_write32(cpu, strm + ZS_MSG, 0);
    if (ret != Z_OK) {
        g_stats.refused++;
        mem_write32(cpu, strm + ZS_STATE, 0);
        hook_return(cpu, (u32)ret);
        return true;
    }
    g_stats.inits++;
    mem_write32(cpu, strm + ZS_STATE, strm);
    mem_write32(cpu, strm + ZS_TOTAL_IN, 0);
    mem_write32(cpu, strm + ZS_TOTAL_OUT, 0);
    mem_write32(cpu, strm + ZS_ADLER, 1u);
    hook_return(cpu, Z_OK);
    return true;
}

/** Native inflateInit_(strm, version, stream_size). */
static bool native_init_(CPUState* cpu) {
    return native_init(cpu, hook_arg(cpu, 0), DEFAULT_WINDOW_BITS, hook_arg(cpu, 1), hook_arg(cpu, 2));
}

/** Native inflateInit2_(strm, windowBits, version, stream_size). */
static bool native_init2_(CPUState* cpu) {
    return native_init(cpu, hook_arg(cpu, 0), (int)hook_arg(cpu, 1), hook_arg(cpu, 2), hook_arg(cpu, 3));
}

/** Native inflateReset(strm) for a bound stream; other streams run the game's code. */
static bool native_reset(CPUState* cpu) {
    const u32 strm = hook_arg(cpu, 0);
    Stream* s = find_stream(strm);
    if (!s)
        return false;
    g_stats.resets++;
    zng_inflateReset(&s->z);
    mem_write32(cpu, strm + ZS_TOTAL_IN, 0);
    mem_write32(cpu, strm + ZS_TOTAL_OUT, 0);
    mem_write32(cpu, strm + ZS_MSG, 0);
    mem_write32(cpu, strm + ZS_ADLER, 1u);
    hook_return(cpu, Z_OK);
    return true;
}

/** Returns host memory for a guest buffer; a zero-length buffer at a non-null address maps to a placeholder. */
static u8* map_buffer(CPUState* cpu, u32 addr, u32 size) {
    static u8 placeholder;
    if (!addr)
        return NULL;
    if (!size)
        return &placeholder;
    return guest_range(cpu, addr, size);
}

/** Native inflate(strm, flush) for a bound stream; other streams run the game's code. */
static bool native_inflate(CPUState* cpu) {
    const u32 strm = hook_arg(cpu, 0);
    Stream* s = find_stream(strm);
    if (!s)
        return false;
    g_stats.calls++;
    const u32 next_in = mem_read32(cpu, strm + ZS_NEXT_IN);
    const u32 avail_in = mem_read32(cpu, strm + ZS_AVAIL_IN);
    const u32 next_out = mem_read32(cpu, strm + ZS_NEXT_OUT);
    const u32 avail_out = mem_read32(cpu, strm + ZS_AVAIL_OUT);
    if (!next_out || (!next_in && avail_in)) {
        g_stats.errors++;
        hook_return(cpu, (u32)Z_STREAM_ERROR);
        return true;
    }
    u8* in = map_buffer(cpu, next_in, avail_in);
    u8* out = map_buffer(cpu, next_out, avail_out);
    if ((next_in && !in) || !out) {
        g_stats.unmapped++;
        g_stats.errors++;
        hook_return(cpu, (u32)Z_STREAM_ERROR);
        return true;
    }
    s->z.next_in = in;
    s->z.avail_in = avail_in;
    s->z.next_out = out;
    s->z.avail_out = avail_out;
    const int ret = zng_inflate(&s->z, (int)hook_arg(cpu, 1));
    const u32 consumed = avail_in - s->z.avail_in;
    const u32 produced = avail_out - s->z.avail_out;
    g_stats.bytes_in += consumed;
    g_stats.bytes_out += produced;
    if (ret < 0 && ret != Z_BUF_ERROR)
        g_stats.errors++;
    mem_write32(cpu, strm + ZS_NEXT_IN, next_in + consumed);
    mem_write32(cpu, strm + ZS_AVAIL_IN, s->z.avail_in);
    mem_write32(cpu, strm + ZS_TOTAL_IN, mem_read32(cpu, strm + ZS_TOTAL_IN) + consumed);
    mem_write32(cpu, strm + ZS_NEXT_OUT, next_out + produced);
    mem_write32(cpu, strm + ZS_AVAIL_OUT, s->z.avail_out);
    mem_write32(cpu, strm + ZS_TOTAL_OUT, mem_read32(cpu, strm + ZS_TOTAL_OUT) + produced);
    mem_write32(cpu, strm + ZS_DATA_TYPE, (u32)s->z.data_type);
    if (!s->raw)
        mem_write32(cpu, strm + ZS_ADLER, (u32)s->z.adler);
    if (g_mode == MODE_DIGEST)
        fold_call(cpu, strm, next_out, produced, ret);
    hook_return(cpu, (u32)ret);
    return true;
}

/** Native inflateEnd(strm) for a bound stream; other streams run the game's code. */
static bool native_end(CPUState* cpu) {
    const u32 strm = hook_arg(cpu, 0);
    Stream* s = find_stream(strm);
    if (!s)
        return false;
    g_stats.ends++;
    drop_stream(s);
    mem_write32(cpu, strm + ZS_STATE, 0);
    hook_return(cpu, Z_OK);
    return true;
}

/** Grows *buf to at least size bytes. Returns false when memory runs out. */
static bool reserve(u8** buf, u32* cap, u32 size) {
    if (size <= *cap)
        return true;
    u8* grown = realloc(*buf, size);
    if (!grown)
        return false;
    *buf = grown;
    *cap = size;
    return true;
}

/** Counts a mismatch; the first one's detail text is kept for the report. */
static void note_mismatch(const char* detail) {
    if (!g_stats.mismatches++) {
        g_first_mismatch = g_stats.compared;
        snprintf(g_first_detail, sizeof(g_first_detail), "%s", detail);
    }
}

/** Counts a mismatch of a value the game and the host stream both report. */
static void note_value_mismatch(const char* what, long game, long host) {
    char detail[sizeof(g_first_detail)];
    snprintf(detail, sizeof(detail), "%s game %ld host %ld", what, game, host);
    note_mismatch(detail);
}

/** After a successful game init, binds a shadow host stream to the guest stream. */
static void check_init_done(CPUState* cpu, void* context) {
    const u32 strm = (u32)(uintptr_t)context;
    if ((s32)cpu->gpr[3] != Z_OK)
        return;
    Stream* s = NULL;
    const int ret = open_stream(strm, DEFAULT_WINDOW_BITS, &s);
    if (ret == Z_OK)
        g_stats.inits++;
    else if (ret == Z_MEM_ERROR && !s)
        g_stats.left_to_game++;
    else
        g_stats.refused++;
}

/** After the game's init with explicit window bits, drops the shadow stream when the game refused the call. */
static void check_init2_done(CPUState* cpu, void* context) {
    Stream* s = find_stream((u32)(uintptr_t)context);
    if (s && (s32)cpu->gpr[3] != Z_OK) {
        drop_stream(s);
        g_stats.inits--;
    }
}

/** Check-mode filter on inflateInit_: lets the game run and binds a shadow stream at return. */
static bool check_init_(CPUState* cpu) {
    const u32 strm = hook_arg(cpu, 0);
    if (!hooks_after(cpu, check_init_done, (void*)(uintptr_t)strm))
        g_stats.left_to_game++;
    return false;
}

/**
 * Check-mode filter on inflateInit2_: binds a shadow stream with the call's window bits before the game's code. Reached
 * by tail branch from inflateInit_, the return trap is already set, so hooks_after refuses and the shadow is dropped;
 * inflateInit_'s return binds it instead. A refusal for any other reason leaves the stream to the game's zlib
 * unchecked.
 */
static bool check_init2_(CPUState* cpu) {
    const u32 strm = hook_arg(cpu, 0);
    Stream* s = NULL;
    const int ret = open_stream(strm, (int)hook_arg(cpu, 1), &s);
    if (ret == Z_MEM_ERROR && !s)
        g_stats.left_to_game++;
    else if (ret != Z_OK)
        g_stats.refused++;
    else if (hooks_after(cpu, check_init2_done, (void*)(uintptr_t)strm))
        g_stats.inits++;
    else {
        drop_stream(s);
        if (cpu->lr != HOOKS_RETURN_TRAP)
            g_stats.left_to_game++;
    }
    return false;
}

/** Check-mode filter on inflateReset: resets the shadow stream and lets the game run. */
static bool check_reset(CPUState* cpu) {
    Stream* s = find_stream(hook_arg(cpu, 0));
    if (s) {
        g_stats.resets++;
        zng_inflateReset(&s->z);
    }
    return false;
}

/** After the game's inflate returns, runs the shadow stream on the saved input and compares. */
static void check_inflate_done(CPUState* cpu, void* context) {
    PendingInflate* p = context;
    Stream* s = p->stream;
    p->active = false;
    p->stream = NULL;
    const int game_ret = (int)(s32)cpu->gpr[3];
    const u32 game_in = mem_read32(cpu, p->strm + ZS_AVAIL_IN);
    const u32 game_out = mem_read32(cpu, p->strm + ZS_AVAIL_OUT);
    fold_call(cpu, p->strm, p->next_out, game_out <= p->avail_out ? p->avail_out - game_out : 0, game_ret);
    if (!s || !s->used || s->guest != p->strm || s->broken) {
        g_stats.not_checked++;
        return;
    }
    if (!reserve(&g_out_copy, &g_out_cap, p->avail_out ? p->avail_out : 1u)) {
        g_stats.not_checked++;
        return;
    }
    s->z.next_in = g_in_copy;
    s->z.avail_in = p->avail_in;
    s->z.next_out = g_out_copy;
    s->z.avail_out = p->avail_out;
    const int ret = zng_inflate(&s->z, p->flush);
    g_stats.compared++;
    const u32 produced = p->avail_out - s->z.avail_out;
    g_stats.bytes_in += p->avail_in - s->z.avail_in;
    g_stats.bytes_out += produced;
    bool same = true;
    if (ret != game_ret) {
        note_value_mismatch("return", game_ret, ret);
        same = false;
    } else if (s->z.avail_in != game_in) {
        note_value_mismatch("avail_in", (long)game_in, (long)s->z.avail_in);
        same = false;
    } else if (s->z.avail_out != game_out) {
        note_value_mismatch("avail_out", (long)game_out, (long)s->z.avail_out);
        same = false;
    } else {
        const u8* game_bytes = produced ? guest_range(cpu, p->next_out, produced) : NULL;
        u32 at = 0;
        while (game_bytes && at < produced && game_bytes[at] == g_out_copy[at])
            at++;
        if (produced && (!game_bytes || at < produced)) {
            char detail[sizeof(g_first_detail)];
            snprintf(detail, sizeof(detail), "output differs at byte %u of %u", at, produced);
            note_mismatch(detail);
            same = false;
        } else if (!s->raw && mem_read32(cpu, p->strm + ZS_ADLER) != (u32)s->z.adler) {
            note_value_mismatch("adler", (long)mem_read32(cpu, p->strm + ZS_ADLER), (long)(u32)s->z.adler);
            same = false;
        } else if (mem_read32(cpu, p->strm + ZS_DATA_TYPE) != (u32)s->z.data_type) {
            g_stats.type_diffs++;
        }
    }
    if (!same) {
        s->broken = true;
        g_stats.broken++;
    }
}

/** Check-mode filter on inflate: saves the input and output state and compares at return. */
static bool check_inflate(CPUState* cpu) {
    const u32 strm = hook_arg(cpu, 0);
    Stream* s = find_stream(strm);
    if (!s)
        return false;
    g_stats.calls++;
    if (g_pending.active) {
        g_stats.not_checked++;
        g_stats.digest_gaps++;
        return false;
    }
    PendingInflate* p = &g_pending;
    p->strm = strm;
    p->next_in = mem_read32(cpu, strm + ZS_NEXT_IN);
    p->avail_in = mem_read32(cpu, strm + ZS_AVAIL_IN);
    p->next_out = mem_read32(cpu, strm + ZS_NEXT_OUT);
    p->avail_out = mem_read32(cpu, strm + ZS_AVAIL_OUT);
    p->flush = (int)hook_arg(cpu, 1);
    const u8* in = map_buffer(cpu, p->next_in, p->avail_in);
    const bool copied = !s->broken && p->next_out && (!p->avail_in || in) &&
                        reserve(&g_in_copy, &g_in_cap, p->avail_in ? p->avail_in : 1u);
    if (copied && p->avail_in)
        memcpy(g_in_copy, in, p->avail_in);
    p->stream = copied ? s : NULL;
    p->active = hooks_after(cpu, check_inflate_done, p);
    if (!p->active) {
        p->stream = NULL;
        g_stats.not_checked++;
        g_stats.digest_gaps++;
    }
    return false;
}

/** Check-mode filter on inflateEnd: frees the shadow stream and lets the game run. */
static bool check_end(CPUState* cpu) {
    Stream* s = find_stream(hook_arg(cpu, 0));
    if (s) {
        g_stats.ends++;
        drop_stream(s);
    }
    return false;
}

/** Parses ALCHEMILLA_ZLIB; an unknown value is reported and the default used. */
static ZlibMode parse_mode(const char* mode) {
    if (!mode || !*mode || strcmp(mode, "native") == 0)
        return MODE_NATIVE;
    if (strcmp(mode, "digest") == 0)
        return MODE_DIGEST;
    if (strcmp(mode, "check") == 0)
        return MODE_CHECK;
    if (strcmp(mode, "game") == 0)
        return MODE_GAME;
    fprintf(stderr, "[zlib] ALCHEMILLA_ZLIB=%s is not native, digest, check or game; using native\n", mode);
    return MODE_NATIVE;
}

InflateHooksStats inflate_hooks_stats(void) {
    return g_stats;
}

bool inflate_hooks_init(const SymMap* map, const char* mode) {
    enum { HOOK_COUNT = 5, STREAM_CALLS = 3 };
    static const char* const names[HOOK_COUNT] = {"inflate", "inflateEnd", "inflateReset", "inflateInit_",
                                                  "inflateInit2_"};
    for (u32 i = 0; i < STREAMS_MAX; i++) {
        if (g_streams[i].used)
            drop_stream(&g_streams[i]);
    }
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.digest = DIGEST_START;
    memset(&g_pending, 0, sizeof(g_pending));
    g_first_mismatch = 0;
    g_first_detail[0] = 0;
    g_mode = parse_mode(mode);
    if (g_mode == MODE_GAME)
        return true;
    for (u32 i = 0; i < HOOK_COUNT; i++) {
        const u32 address = sym_map_address_of(map, names[i]);
        if (!address || hooks_has_handler(address)) {
            fprintf(stderr, "[zlib] %s is %s; the game's zlib runs\n", names[i],
                    address ? "already hooked" : "not in the map");
            g_mode = MODE_GAME;
            return false;
        }
    }
    const bool native = g_mode != MODE_CHECK;
    const HookFilterFn fns[HOOK_COUNT] = {
        native ? native_inflate : check_inflate, native ? native_end : check_end,
        native ? native_reset : check_reset,     native ? native_init_ : check_init_,
        native ? native_init2_ : check_init2_,
    };
    for (u32 i = 0; i < HOOK_COUNT; i++) {
        if (!hooks_filter(map, names[i], fns[i])) {
            fprintf(stderr, "[zlib] could not hook %s; the game's zlib runs%s\n", names[i],
                    i < STREAM_CALLS ? "" : " for the streams it opens");
            if (i < STREAM_CALLS)
                g_mode = MODE_GAME;
            return false;
        }
    }
    return true;
}

void inflate_hooks_report(void) {
    if (g_mode == MODE_GAME) {
        printf("[zlib] the game's zlib ran\n");
        return;
    }
    printf("[zlib] %s: %llu streams, %llu resets, %llu ends, %llu inflate calls, %llu bytes in, %llu bytes out, "
           "%llu streams left to the game's zlib, %llu inits refused, %llu errors (%llu unmapped buffers)\n",
           g_mode == MODE_CHECK ? "check" : "native", (unsigned long long)g_stats.inits,
           (unsigned long long)g_stats.resets, (unsigned long long)g_stats.ends, (unsigned long long)g_stats.calls,
           (unsigned long long)g_stats.bytes_in, (unsigned long long)g_stats.bytes_out,
           (unsigned long long)g_stats.left_to_game, (unsigned long long)g_stats.refused,
           (unsigned long long)g_stats.errors, (unsigned long long)g_stats.unmapped);
    if (g_mode == MODE_NATIVE)
        return;
    printf("[zlib] output digest %016llx over the bound streams (%llu calls not folded)\n",
           (unsigned long long)g_stats.digest, (unsigned long long)g_stats.digest_gaps);
    if (g_mode != MODE_CHECK)
        return;
    printf("[zlib] check: %llu calls compared, %llu mismatches, %llu data_type differences, %llu streams broken, "
           "%llu calls not checked\n",
           (unsigned long long)g_stats.compared, (unsigned long long)g_stats.mismatches,
           (unsigned long long)g_stats.type_diffs, (unsigned long long)g_stats.broken,
           (unsigned long long)g_stats.not_checked);
    if (g_stats.mismatches)
        printf("[zlib] check: first mismatch at comparison %llu: %s\n", (unsigned long long)g_first_mismatch,
               g_first_detail);
}

bool inflate_hooks_busy(void) {
    if (g_pending.active)
        return true;
    for (u32 i = 0; i < STREAMS_MAX; i++)
        if (g_streams[i].used)
            return true;
    return false;
}
