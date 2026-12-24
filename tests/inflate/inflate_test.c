// SPDX-License-Identifier: GPL-3.0-or-later
#include "hooks.h"
#include "inflate_hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <stdlib.h>
#include <string.h>
#include <zlib-ng.h>

#define FN_INIT 0x80001000u
#define FN_INIT2 0x80001100u
#define FN_RESET 0x80001200u
#define FN_INFLATE 0x80001300u
#define FN_END 0x80001400u
#define CALLER 0x80002000u
#define VERSION_ADDR 0x80003000u
#define BAD_VERSION_ADDR 0x80003010u
#define STRM 0x80004000u
#define STRM_STRIDE 0x40u
#define IN_ADDR 0x80100000u
#define OUT_ADDR 0x80200000u
#define DATA_SIZE 200000u
#define STREAM_SIZE 56u
#define STREAMS_MAX INFLATE_HOOKS_STREAMS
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

static u8 g_data[DATA_SIZE];
static u8 g_packed[DATA_SIZE * 2u];
static size_t g_packed_size;
static u8 g_raw[DATA_SIZE * 2u];
static size_t g_raw_size;
static u64 g_native_digest;

/** Calls the hooked function at fn with up to four arguments. Returns true when a hook handled it; r3 holds the result.
 */
static bool call(CPUState* cpu, u32 fn, u32 a0, u32 a1, u32 a2, u32 a3) {
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    cpu->gpr[6] = a3;
    cpu->lr = CALLER;
    cpu->pc = fn;
    return hooks_dispatch(cpu, fn);
}

/** Copies a host buffer into guest memory. */
static void put(CPUState* cpu, u32 addr, const u8* src, u32 size) {
    memcpy(guest_range(cpu, addr, size), src, size);
}

/** Sets the input and output fields of the guest stream at strm. */
static void set_buffers(CPUState* cpu, u32 strm, u32 next_in, u32 avail_in, u32 next_out, u32 avail_out) {
    mem_write32(cpu, strm + ZS_NEXT_IN, next_in);
    mem_write32(cpu, strm + ZS_AVAIL_IN, avail_in);
    mem_write32(cpu, strm + ZS_NEXT_OUT, next_out);
    mem_write32(cpu, strm + ZS_AVAIL_OUT, avail_out);
}

/** Fills the test data with compressible bytes and packs it as a zlib stream and as a raw deflate stream. */
static void make_data(void) {
    u32 x = 12345u;
    for (u32 i = 0; i < DATA_SIZE; i++) {
        x = x * 1103515245u + 12345u;
        g_data[i] = (u8)((i / 97u) ^ ((x >> 16) & 7u));
    }
    g_packed_size = sizeof(g_packed);
    zng_compress2(g_packed, &g_packed_size, g_data, DATA_SIZE, 6);
    zng_stream z = {0};
    zng_deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
    z.next_in = g_data;
    z.avail_in = DATA_SIZE;
    z.next_out = g_raw;
    z.avail_out = sizeof(g_raw);
    zng_deflate(&z, Z_FINISH);
    g_raw_size = z.total_out;
    zng_deflateEnd(&z);
}

/** Inflates src through the hooks in chunks of in_chunk and out_chunk bytes. Returns the last code; *out_size gets the
 * bytes written. */
static int run_stream(CPUState* cpu, u32 strm, const u8* src, u32 size, u32 in_chunk, u32 out_chunk, u32* out_size) {
    put(cpu, IN_ADDR, src, size);
    u32 fed = 0;
    u32 written = 0;
    int ret = Z_OK;
    while (ret == Z_OK) {
        const u32 in = size - fed < in_chunk ? size - fed : in_chunk;
        set_buffers(cpu, strm, IN_ADDR + fed, in, OUT_ADDR + written, out_chunk);
        if (!call(cpu, FN_INFLATE, strm, Z_NO_FLUSH, 0, 0))
            return 100;
        ret = (int)(s32)cpu->gpr[3];
        fed += in - mem_read32(cpu, strm + ZS_AVAIL_IN);
        written += out_chunk - mem_read32(cpu, strm + ZS_AVAIL_OUT);
        if (ret == Z_BUF_ERROR && fed < size)
            ret = Z_OK;
    }
    *out_size = written;
    return ret;
}

/** Native mode: init checks, chunked inflate, totals, reset, end, errors, raw streams and the stream table. */
static void test_native(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    check(inflate_hooks_init(map, "bogus"), "N1 an unknown mode falls back to native");
    check(call(cpu, FN_INIT, STRM, BAD_VERSION_ADDR, STREAM_SIZE, 0) && (s32)cpu->gpr[3] == Z_VERSION_ERROR,
          "N2 another major version is refused");
    check(call(cpu, FN_INIT, STRM, VERSION_ADDR, 60, 0) && (s32)cpu->gpr[3] == Z_VERSION_ERROR,
          "N3 another stream size is refused");
    check(call(cpu, FN_INIT, 0, VERSION_ADDR, STREAM_SIZE, 0) && (s32)cpu->gpr[3] == Z_STREAM_ERROR,
          "N4 a null stream is refused");
    check(!call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0), "N5 an unbound stream runs the game's inflate");

    mem_write32(cpu, STRM + ZS_TOTAL_IN, 77u);
    mem_write32(cpu, STRM + ZS_TOTAL_OUT, 77u);
    check(call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0) && cpu->gpr[3] == Z_OK && cpu->pc == CALLER,
          "N6 a valid init is handled and returns to the caller");
    check(mem_read32(cpu, STRM + ZS_STATE) && !mem_read32(cpu, STRM + ZS_MSG) && !mem_read32(cpu, STRM + ZS_TOTAL_IN) &&
              !mem_read32(cpu, STRM + ZS_TOTAL_OUT) && mem_read32(cpu, STRM + ZS_ADLER) == 1u,
          "N7 init sets state, msg, totals and adler");

    u32 out_size = 0;
    check(run_stream(cpu, STRM, g_packed, (u32)g_packed_size, 1000u, 4096u, &out_size) == Z_STREAM_END,
          "N8 a chunked stream ends with Z_STREAM_END");
    check(out_size == DATA_SIZE && memcmp(guest_range(cpu, OUT_ADDR, DATA_SIZE), g_data, DATA_SIZE) == 0,
          "N9 the output matches the data");
    check(mem_read32(cpu, STRM + ZS_TOTAL_IN) == g_packed_size && mem_read32(cpu, STRM + ZS_TOTAL_OUT) == DATA_SIZE,
          "N10 total_in and total_out count the stream");
    check(mem_read32(cpu, STRM + ZS_ADLER) == (u32)zng_adler32(zng_adler32(0, NULL, 0), g_data, DATA_SIZE),
          "N11 adler holds the data's checksum");
    check(mem_read32(cpu, STRM + ZS_NEXT_IN) == IN_ADDR + g_packed_size && !mem_read32(cpu, STRM + ZS_AVAIL_IN),
          "N12 next_in moved past the consumed input");

    set_buffers(cpu, STRM, IN_ADDR, 4u, 0, 16u);
    check(call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0) && (s32)cpu->gpr[3] == Z_STREAM_ERROR,
          "N13 a null output buffer is refused");
    set_buffers(cpu, STRM, IN_ADDR, 4u, OUT_ADDR, 0);
    check(call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0) && (s32)cpu->gpr[3] != Z_STREAM_ERROR &&
              mem_read32(cpu, STRM + ZS_NEXT_OUT) == OUT_ADDR,
          "N13b a zero-length output buffer at an address is accepted");
    set_buffers(cpu, STRM, IN_ADDR, 4u, 0x70000000u, 16u);
    check(call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0) && (s32)cpu->gpr[3] == Z_STREAM_ERROR &&
              inflate_hooks_stats().unmapped == 1u,
          "N14 an unmapped output buffer is refused and counted");

    check(call(cpu, FN_RESET, STRM, 0, 0, 0) && cpu->gpr[3] == Z_OK && !mem_read32(cpu, STRM + ZS_TOTAL_OUT),
          "N15 reset is handled and clears the totals");
    check(run_stream(cpu, STRM, g_packed, (u32)g_packed_size, 333u, 50000u, &out_size) == Z_STREAM_END &&
              out_size == DATA_SIZE && memcmp(guest_range(cpu, OUT_ADDR, DATA_SIZE), g_data, DATA_SIZE) == 0,
          "N16 a reset stream inflates again");

    check(call(cpu, FN_RESET, STRM, 0, 0, 0), "N17 a second reset is handled");
    u8 bad[64];
    memcpy(bad, g_packed, sizeof(bad));
    bad[2] ^= 0xFFu;
    put(cpu, IN_ADDR, bad, sizeof(bad));
    set_buffers(cpu, STRM, IN_ADDR, sizeof(bad), OUT_ADDR, 4096u);
    check(call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0) && (s32)cpu->gpr[3] == Z_DATA_ERROR,
          "N18 corrupt data returns Z_DATA_ERROR");

    check(call(cpu, FN_END, STRM, 0, 0, 0) && cpu->gpr[3] == Z_OK && !mem_read32(cpu, STRM + ZS_STATE),
          "N19 end is handled and clears state");
    check(!call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0) && !call(cpu, FN_END, STRM, 0, 0, 0),
          "N20 an ended stream runs the game's code");

    check(call(cpu, FN_INIT2, STRM, (u32)-15, VERSION_ADDR, STREAM_SIZE) && cpu->gpr[3] == Z_OK,
          "N21 a raw init with window bits -15 is handled");
    check(run_stream(cpu, STRM, g_raw, (u32)g_raw_size, 4096u, 8192u, &out_size) == Z_STREAM_END &&
              out_size == DATA_SIZE && memcmp(guest_range(cpu, OUT_ADDR, DATA_SIZE), g_data, DATA_SIZE) == 0,
          "N22 a raw stream inflates");
    check(mem_read32(cpu, STRM + ZS_ADLER) == 1u, "N22b a raw stream keeps adler at 1");
    check(call(cpu, FN_INIT2, STRM + STRM_STRIDE, 0, VERSION_ADDR, STREAM_SIZE) && (s32)cpu->gpr[3] == Z_STREAM_ERROR,
          "N22c window bits 0 are refused as by zlib 1.x");
    check(call(cpu, FN_INIT2, STRM + STRM_STRIDE, 47u, VERSION_ADDR, STREAM_SIZE) && cpu->gpr[3] == Z_OK &&
              call(cpu, FN_END, STRM + STRM_STRIDE, 0, 0, 0),
          "N22d automatic header detection with a 15-bit window is accepted");
    check(call(cpu, FN_INIT2, STRM + STRM_STRIDE, 3u, VERSION_ADDR, STREAM_SIZE) &&
              (s32)cpu->gpr[3] == Z_STREAM_ERROR && !mem_read32(cpu, STRM + STRM_STRIDE + ZS_STATE),
          "N23 invalid window bits are refused");
    check(call(cpu, FN_END, STRM, 0, 0, 0), "N24 the raw stream ends");

    for (u32 i = 0; i < STREAMS_MAX; i++)
        call(cpu, FN_INIT, STRM + i * STRM_STRIDE, VERSION_ADDR, STREAM_SIZE, 0);
    check(inflate_hooks_stats().left_to_game == 0, "N25 a full table holds every stream");
    check(!call(cpu, FN_INIT, STRM + STREAMS_MAX * STRM_STRIDE, VERSION_ADDR, STREAM_SIZE, 0) &&
              inflate_hooks_stats().left_to_game == 1u,
          "N26 a stream past the table is left to the game's zlib");
    check(call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0) && cpu->gpr[3] == Z_OK,
          "N27 a second init at a bound address replaces the stream");
    for (u32 i = 0; i < STREAMS_MAX; i++)
        call(cpu, FN_END, STRM + i * STRM_STRIDE, 0, 0, 0);
    check(inflate_hooks_stats().ends == STREAMS_MAX + 3u, "N28 every stream ends");

    hooks_init(map);
    inflate_hooks_init(map, NULL);
    const u64 empty = inflate_hooks_stats().digest;
    call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0);
    check(run_stream(cpu, STRM, g_packed, (u32)g_packed_size, 777u, 5000u, &out_size) == Z_STREAM_END &&
              inflate_hooks_stats().digest == empty,
          "N28b the default mode keeps no digest");
    hooks_init(map);
    check(inflate_hooks_init(map, "digest"), "N28c digest mode hooks the names");
    call(cpu, FN_INIT, STRM + STRM_STRIDE, VERSION_ADDR, STREAM_SIZE, 0);
    check(run_stream(cpu, STRM + STRM_STRIDE, g_packed, (u32)g_packed_size, 777u, 5000u, &out_size) == Z_STREAM_END,
          "N29 a stream at another address inflates");
    call(cpu, FN_END, STRM + STRM_STRIDE, 0, 0, 0);
    g_native_digest = inflate_hooks_stats().digest;
    check(g_native_digest != empty && !inflate_hooks_stats().digest_gaps, "N30 the stream is folded into the digest");
}

typedef enum { FAULT_NONE, FAULT_BYTE, FAULT_AVAIL_OUT, FAULT_END_ADLER } Fault;

/**
 * Stands in for the game's inflate in check mode: runs host zlib-ng on game, writes the guest fields as zlib 1.x does
 * (a raw stream leaves adler alone) and returns.
 */
static void game_inflate(CPUState* cpu, zng_stream* game, u32 strm, bool raw, Fault fault) {
    const u32 next_in = mem_read32(cpu, strm + ZS_NEXT_IN);
    const u32 avail_in = mem_read32(cpu, strm + ZS_AVAIL_IN);
    const u32 next_out = mem_read32(cpu, strm + ZS_NEXT_OUT);
    const u32 avail_out = mem_read32(cpu, strm + ZS_AVAIL_OUT);
    game->next_in = guest_range(cpu, next_in, avail_in);
    game->avail_in = avail_in;
    game->next_out = guest_range(cpu, next_out, avail_out);
    game->avail_out = avail_out;
    const int ret = zng_inflate(game, Z_NO_FLUSH);
    const u32 produced = avail_out - game->avail_out;
    if (fault == FAULT_BYTE && produced)
        game->next_out[-1] ^= 1u;
    mem_write32(cpu, strm + ZS_NEXT_IN, next_in + (avail_in - game->avail_in));
    mem_write32(cpu, strm + ZS_NEXT_OUT, next_out + produced);
    mem_write32(cpu, strm + ZS_TOTAL_OUT, mem_read32(cpu, strm + ZS_TOTAL_OUT) + produced);
    mem_write32(cpu, strm + ZS_AVAIL_IN, game->avail_in);
    mem_write32(cpu, strm + ZS_AVAIL_OUT, game->avail_out + (fault == FAULT_AVAIL_OUT ? 1u : 0u));
    mem_write32(cpu, strm + ZS_DATA_TYPE, (u32)game->data_type);
    if (!raw)
        mem_write32(cpu, strm + ZS_ADLER,
                    (u32)game->adler ^ (fault == FAULT_END_ADLER && ret == Z_STREAM_END ? 1u : 0u));
    cpu->gpr[3] = (u32)ret;
    cpu->pc = cpu->lr;
}

/** A check-mode stream: opened by inflateInit_ or by inflateInit2_ with wbits, over src, reset once at call reset_at.
 */
typedef struct {
    bool init2;
    int wbits;
    const u8* src;
    u32 size;
    u32 reset_at;
} StreamSpec;

/** Returns a spec for the zlib test stream opened by inflateInit_, with no reset. */
static StreamSpec packed_spec(void) {
    const StreamSpec spec = {false, 15, g_packed, (u32)g_packed_size, UINT32_MAX};
    return spec;
}

/** Runs one check-mode stream with a stand-in game zlib that applies fault to call fault_at. */
static void check_stream_spec(CPUState* cpu, StreamSpec spec, u32 fault_at, Fault fault) {
    zng_stream game = {0};
    const bool handled = spec.init2 ? call(cpu, FN_INIT2, STRM, (u32)spec.wbits, VERSION_ADDR, STREAM_SIZE)
                                    : call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0);
    check(!handled && cpu->lr == HOOKS_RETURN_TRAP, "C1 check-mode init lets the game run and waits for its return");
    zng_inflateInit2(&game, spec.wbits);
    mem_write32(cpu, STRM + ZS_TOTAL_OUT, 0);
    mem_write32(cpu, STRM + ZS_ADLER, 1u);
    cpu->gpr[3] = Z_OK;
    cpu->pc = HOOKS_RETURN_TRAP;
    check(hooks_return(cpu) && cpu->pc == CALLER, "C2 init returns to the caller");
    put(cpu, IN_ADDR, spec.src, spec.size);
    u32 fed = 0;
    u32 written = 0;
    int ret = Z_OK;
    for (u32 n = 0; ret == Z_OK; n++) {
        if (n == spec.reset_at) {
            check(!call(cpu, FN_RESET, STRM, 0, 0, 0), "C11 check-mode reset lets the game run");
            zng_inflateReset(&game);
            mem_write32(cpu, STRM + ZS_TOTAL_OUT, 0);
            mem_write32(cpu, STRM + ZS_ADLER, 1u);
            fed = 0;
            written = 0;
        }
        const u32 in = spec.size - fed < 1500u ? spec.size - fed : 1500u;
        set_buffers(cpu, STRM, IN_ADDR + fed, in, OUT_ADDR + written, 3000u);
        check(!call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0), "C7 check-mode inflate lets the game run");
        game_inflate(cpu, &game, STRM, spec.wbits < 0, n == fault_at || fault == FAULT_END_ADLER ? fault : FAULT_NONE);
        ret = (int)(s32)cpu->gpr[3];
        fed += in - mem_read32(cpu, STRM + ZS_AVAIL_IN);
        written += 3000u - mem_read32(cpu, STRM + ZS_AVAIL_OUT);
        hooks_return(cpu);
    }
    zng_inflateEnd(&game);
    check(!call(cpu, FN_END, STRM, 0, 0, 0), "C3 check-mode end lets the game run");
}

/** Runs the zlib test stream in check mode with fault applied to call fault_at. */
static void check_stream(CPUState* cpu, u32 fault_at, Fault fault) {
    check_stream_spec(cpu, packed_spec(), fault_at, fault);
}

/** Resumes the pending return trap as the game's init returning code. */
static void game_init_returns(CPUState* cpu, int code) {
    cpu->gpr[3] = (u32)code;
    cpu->pc = HOOKS_RETURN_TRAP;
    hooks_return(cpu);
}

/** Return handler that only fills a pending-return slot. */
static void trap_filler(CPUState* cpu, void* context) {
    (void)cpu;
    (void)context;
}

/** Check mode's inflateInit2_ paths: direct raw stream, the tail branch from inflateInit_, a refused init, a reset. */
static void test_check_init2(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    inflate_hooks_init(map, "check");
    StreamSpec raw = {true, -15, g_raw, (u32)g_raw_size, UINT32_MAX};
    check_stream_spec(cpu, raw, UINT32_MAX, FAULT_NONE);
    InflateHooksStats stats = inflate_hooks_stats();
    check(stats.inits == 1u && stats.compared == stats.calls && stats.compared > 10u && !stats.mismatches,
          "C12 a raw stream opened by inflateInit2_ compares clean; its adler is not compared");

    hooks_init(map);
    inflate_hooks_init(map, "check");
    call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0);
    cpu->gpr[4] = 15u;
    cpu->gpr[5] = VERSION_ADDR;
    cpu->gpr[6] = STREAM_SIZE;
    cpu->pc = FN_INIT2;
    check(!hooks_dispatch(cpu, FN_INIT2) && inflate_hooks_stats().inits == 0 && !inflate_hooks_stats().left_to_game,
          "C13 inflateInit2_ reached by tail branch from inflateInit_ binds nothing itself");
    game_init_returns(cpu, Z_OK);
    check(inflate_hooks_stats().inits == 1u, "C14 inflateInit_'s return binds one stream");
    call(cpu, FN_END, STRM, 0, 0, 0);

    hooks_init(map);
    inflate_hooks_init(map, "check");
    call(cpu, FN_INIT2, STRM, 15u, VERSION_ADDR, STREAM_SIZE);
    check(inflate_hooks_stats().inits == 1u, "C15 a direct inflateInit2_ binds before the game's code");
    game_init_returns(cpu, Z_MEM_ERROR);
    set_buffers(cpu, STRM, IN_ADDR, 4u, OUT_ADDR, 16u);
    call(cpu, FN_INFLATE, STRM, Z_NO_FLUSH, 0, 0);
    stats = inflate_hooks_stats();
    check(stats.inits == 0 && stats.calls == 0, "C16 a game init that fails drops the shadow stream");
    call(cpu, FN_INIT2, STRM, 0, VERSION_ADDR, STREAM_SIZE);
    stats = inflate_hooks_stats();
    check(stats.refused == 1u && stats.inits == 0 && !stats.left_to_game,
          "C17 window bits zlib 1.x refuses count as refused, not as left to the game");

    hooks_init(map);
    inflate_hooks_init(map, "check");
    const u32 mark = hooks_returns_mark();
    for (u32 n = 0; n < 1000u; n++) {
        cpu->lr = CALLER;
        if (!hooks_after(cpu, trap_filler, NULL))
            break;
    }
    call(cpu, FN_INIT2, STRM, 15u, VERSION_ADDR, STREAM_SIZE);
    stats = inflate_hooks_stats();
    check(stats.inits == 0 && stats.left_to_game == 1u,
          "C19 a direct inflateInit2_ with no return slot left is counted");
    hooks_drop_returns(mark);

    hooks_init(map);
    inflate_hooks_init(map, "check");
    StreamSpec reset = packed_spec();
    reset.reset_at = 4u;
    check_stream_spec(cpu, reset, UINT32_MAX, FAULT_NONE);
    stats = inflate_hooks_stats();
    check(stats.resets == 1u && stats.compared == stats.calls && !stats.mismatches,
          "C18 a reset restarts the shadow stream with the game's");
}

/** A name another module already hooks: nothing is hooked and no stream binds. */
static bool foreign_filter(CPUState* cpu) {
    (void)cpu;
    return false;
}

/** Registration is all-or-nothing for the stream calls. */
static void test_registration(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    hooks_filter(map, "inflate", foreign_filter);
    check(!inflate_hooks_init(map, NULL), "R1 an already hooked name is reported");
    check(!call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0), "R2 then no init is handled");
    hooks_init(map);
    hooks_filter(map, "inflateInit2_", foreign_filter);
    check(!inflate_hooks_init(map, NULL) && !hooks_has_handler(FN_INFLATE) && !hooks_has_handler(FN_INIT),
          "R3 an already hooked init leaves every name unhooked");
    inflate_hooks_report();
}

/** Check mode: a faithful stand-in compares clean; a flipped output byte is a mismatch that breaks the stream. */
static void test_check(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    check(inflate_hooks_init(map, "check"), "C4 check mode hooks the names");
    check_stream(cpu, UINT32_MAX, FAULT_NONE);
    InflateHooksStats stats = inflate_hooks_stats();
    check(stats.compared == stats.calls && stats.compared > 10u && !stats.mismatches && !stats.broken &&
              stats.bytes_out == DATA_SIZE && stats.ends == 1u,
          "C5 a faithful stream compares clean on every call");
    check(stats.digest == g_native_digest && !stats.digest_gaps,
          "C9 the game's output folds to the native digest, other chunks and address notwithstanding");
    check_stream(cpu, 5u, FAULT_BYTE);
    stats = inflate_hooks_stats();
    check(stats.mismatches == 1u && stats.broken == 1u && stats.not_checked > 0,
          "C6 a flipped byte is one mismatch and later calls go unchecked");
    check_stream(cpu, 3u, FAULT_AVAIL_OUT);
    stats = inflate_hooks_stats();
    check(stats.mismatches == 2u && stats.broken == 2u, "C8 a wrong avail_out is a mismatch");
    hooks_init(map);
    inflate_hooks_init(map, "check");
    check_stream(cpu, UINT32_MAX, FAULT_END_ADLER);
    stats = inflate_hooks_stats();
    check(stats.digest != g_native_digest && stats.mismatches == 1u, "C10 a wrong final adler changes the digest");
    inflate_hooks_report();
}

/** Game mode and a missing name: nothing is hooked. */
static void test_game(CPUState* cpu, const SymMap* map, const SymMap* partial) {
    hooks_init(map);
    check(inflate_hooks_init(map, "game"), "G1 game mode succeeds");
    check(!call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0), "G2 game mode hooks nothing");
    hooks_init(partial);
    check(!inflate_hooks_init(partial, NULL), "G3 a missing name is reported");
    check(!call(cpu, FN_INIT, STRM, VERSION_ADDR, STREAM_SIZE, 0), "G4 a missing name hooks nothing");
    inflate_hooks_report();
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    make_data();
    put(&cpu, VERSION_ADDR, (const u8*)"1.0", 4u);
    put(&cpu, BAD_VERSION_ADDR, (const u8*)"2.0.0", 6u);

    SymMap map = {0};
    map.capacity = 8u;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    SymMap partial = {0};
    partial.capacity = 8u;
    partial.entries = (SymMapEntry*)calloc(partial.capacity, sizeof(SymMapEntry));
    test_sym_add(&map, FN_INIT, 0x10, "inflateInit_");
    test_sym_add(&map, FN_INIT2, 0x10, "inflateInit2_");
    test_sym_add(&map, FN_RESET, 0x10, "inflateReset");
    test_sym_add(&map, FN_INFLATE, 0x10, "inflate");
    test_sym_add(&map, FN_END, 0x10, "inflateEnd");
    test_sym_add(&partial, FN_INIT, 0x10, "inflateInit_");
    test_sym_add(&partial, FN_INFLATE, 0x10, "inflate");

    test_native(&cpu, &map);
    test_check(&cpu, &map);
    test_check_init2(&cpu, &map);
    test_registration(&cpu, &map);
    test_game(&cpu, &map, &partial);

    free(map.entries);
    free(partial.entries);
    cpu_free(&cpu);
    return test_finish("inflate hooks: all checks passed");
}
