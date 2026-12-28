// SPDX-License-Identifier: GPL-3.0-or-later
#include "kpadprobe.h"

#include "audio_sink.h"
#include "boot.h"
#include "events.h"
#include "hooks.h"
#include "kpad_tuning.h"
#include "timers.h"
#include "wpad.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KPAD_DUMP_MAX 100000u
#define REC_SIZE 0xB0u
#define REC_MAX 16u
#define SCRATCH_BYTES (REC_SIZE * REC_MAX + 0x40u)

static const SymMap* g_map;
static bool g_log;
static u32 g_dump_left;
static u32 g_read_buf;
static u32 g_read_chan;
static bool g_in_probe;
static bool g_probe_armed;
static bool g_probe_done;
static bool g_seen_record;
static FILE* g_out;
static u32 g_scratch;
static u32 g_kpad_read;
static u32 g_kpad_set_pos;
static u32 g_kpad_revise;
static u32 g_kpad_aiming;
static u64 g_calls;
static u64 g_failed;
static bool g_game_pos_seen;
static double g_game_radius;
static double g_game_sensitivity;
static bool g_game_revise_seen;
static s32 g_game_revise;
static u32 g_chan;
static u32 g_setup_calls[WPAD_CHANNELS];
static CPUState* g_cpu;
static KpadTuning g_tuning;
static bool g_tuning_at_init;
static char g_verified_path[4400];
static char g_layout_path[4400];

typedef enum ProbeCases { CASES_STAGE1, CASES_VALUES, CASES_STAGE2 } ProbeCases;
static ProbeCases g_cases;
static bool g_init_case_done;

static void run_cases(CPUState* cpu);
static void probe_now(CPUState* cpu);

/** Reads a big-endian f32 from guest memory. */
static float rd_f32(CPUState* cpu, u32 address) {
    const u32 bits = mem_read32(cpu, address);
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

/** Writes one record as text: every field of the public layout, the extension part as floats and as words. */
static void print_record(FILE* out, CPUState* cpu, u32 r) {
    fprintf(out, "h=%04x t=%04x r=%04x acc=(%.7g %.7g %.7g) av=%.7g as=%.7g pos=(%.7g %.7g) vec=(%.7g %.7g) sp=%.7g",
            mem_read32(cpu, r), mem_read32(cpu, r + 4), mem_read32(cpu, r + 8), rd_f32(cpu, r + 0x0C),
            rd_f32(cpu, r + 0x10), rd_f32(cpu, r + 0x14), rd_f32(cpu, r + 0x18), rd_f32(cpu, r + 0x1C),
            rd_f32(cpu, r + 0x20), rd_f32(cpu, r + 0x24), rd_f32(cpu, r + 0x28), rd_f32(cpu, r + 0x2C),
            rd_f32(cpu, r + 0x30));
    fprintf(out, " hz=(%.7g %.7g) hv=(%.7g %.7g) hs=%.7g d=%.7g dv=%.7g ds=%.7g avert=(%.7g %.7g)",
            rd_f32(cpu, r + 0x34), rd_f32(cpu, r + 0x38), rd_f32(cpu, r + 0x3C), rd_f32(cpu, r + 0x40),
            rd_f32(cpu, r + 0x44), rd_f32(cpu, r + 0x48), rd_f32(cpu, r + 0x4C), rd_f32(cpu, r + 0x50),
            rd_f32(cpu, r + 0x54), rd_f32(cpu, r + 0x58));
    fprintf(out, " dev=%u err=%d valid=%d fmt=%u ext=(", mem_read8(cpu, r + 0x5C), (s8)mem_read8(cpu, r + 0x5D),
            (s8)mem_read8(cpu, r + 0x5E), mem_read8(cpu, r + 0x5F));
    for (u32 i = 0; i < 9u; i++)
        fprintf(out, i ? " %.7g" : "%.7g", rd_f32(cpu, r + 0x60 + i * 4u));
    fprintf(out, ") words=(");
    for (u32 i = 0; i < 20u; i++)
        fprintf(out, i ? " %08x" : "%08x", mem_read32(cpu, r + 0x60 + i * 4u));
    fprintf(out, ")\n");
}

/** After the game's KPADRead returns: prints the records it wrote. */
static void read_done(CPUState* cpu, void* context) {
    (void)context;
    const s32 n = (s32)cpu->gpr[3];
    if (n <= 0)
        return;
    g_seen_record = true;
    if (!g_dump_left)
        return;
    g_dump_left--;
    fprintf(stderr, "[kpad] r%" PRIu64 " read ch%u -> %d\n", timers_retraces(), g_read_chan, n);
    for (s32 i = 0; i < n && i < (s32)REC_MAX; i++) {
        fprintf(stderr, "[kpad]   %d ", i);
        print_record(stderr, cpu, g_read_buf + (u32)i * REC_SIZE);
    }
}

/** Filter on the game's KPADRead: lets it run and looks at what it wrote when it returns. */
static bool kpad_read(CPUState* cpu) {
    if (g_in_probe)
        return false;
    if (g_probe_armed && g_seen_record && !g_probe_done)
        probe_now(cpu);
    if (!g_dump_left && g_seen_record)
        return false;
    g_read_chan = hook_arg(cpu, 0);
    g_read_buf = hook_arg(cpu, 1);
    if (!hooks_return_pending(&g_read_buf))
        hooks_after(cpu, read_done, &g_read_buf);
    return false;
}

/** Observer of the game's KPADSetPosParam: keeps its last channel-0 pair for the probe and logs it when asked. */
static void watch_set_pos(CPUState* cpu) {
    if (g_in_probe)
        return;
    if (hook_arg(cpu, 0) < WPAD_CHANNELS)
        g_setup_calls[hook_arg(cpu, 0)]++;
    if (hook_arg(cpu, 0) == 0u) {
        g_game_pos_seen = true;
        g_game_radius = cpu->fpr[1];
        g_game_sensitivity = cpu->fpr[2];
    }
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADSetPosParam(%u, %.9g, %.9g)\n", timers_retraces(), hook_arg(cpu, 0),
                cpu->fpr[1], cpu->fpr[2]);
}

/** Observer of the game's KPADSetReviseMode: keeps its last channel-0 mode for the probe and logs it when asked. */
static void watch_revise(CPUState* cpu) {
    if (g_in_probe)
        return;
    if (hook_arg(cpu, 0) < WPAD_CHANNELS)
        g_setup_calls[hook_arg(cpu, 0)]++;
    if (hook_arg(cpu, 0) == 0u) {
        g_game_revise_seen = true;
        g_game_revise = (s32)hook_arg(cpu, 1);
    }
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADSetReviseMode(%u, %d)\n", timers_retraces(), hook_arg(cpu, 0),
                (s32)hook_arg(cpu, 1));
}

static void log_aiming(CPUState* cpu) {
    if (g_log && !g_in_probe)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADEnableAimingMode(%u)\n", timers_retraces(), hook_arg(cpu, 0));
}

/** Returns host memory for the 4 bytes of guest memory at address (context: the CPU), or NULL. */
static const u8* read_guest(void* context, u32 address) {
    return guest_range((CPUState*)context, address, 4u);
}

/** Reads the tuning numbers by name through the layout file, once; the loader's report goes to stderr. */
static void load_tuning(CPUState* cpu) {
    if (g_tuning.loaded)
        return;
    kpad_tuning_load_files(&g_tuning, g_layout_path, g_verified_path, read_guest, cpu, stderr);
}

static void init_returned(CPUState* cpu, void* context);

/**
 * Filter on the game's KPADInit (the function runs): reads the tuning numbers at its first call, logs the call when
 * asked, and with the stage-2 cases arranges case (d) for its return.
 */
static bool init_filter(CPUState* cpu) {
    if (g_in_probe)
        return false;
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADInit()\n", timers_retraces());
    if (!g_tuning.loaded) {
        g_tuning_at_init = true;
        load_tuning(cpu);
    }
    if (g_probe_armed && g_cases == CASES_STAGE2 && !g_init_case_done && !hooks_return_pending(&g_init_case_done))
        hooks_after(cpu, init_returned, &g_init_case_done);
    return false;
}

/** Runs the experiments once, saving and restoring the guest registers around them. */
static void probe_now(CPUState* cpu) {
    g_probe_done = true;
    const u32 saved[8] = {cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6],
                          cpu->gpr[7], cpu->gpr[8], cpu->lr,     cpu->pc};
    g_in_probe = true;
    run_cases(cpu);
    g_in_probe = false;
    const bool written = !ferror(g_out);
    if (fclose(g_out) != 0 || !written)
        fprintf(stderr, "[kpadprobe] the output file could not be written\n");
    g_out = NULL;
    fprintf(stderr, "[kpadprobe] done: %" PRIu64 " guest calls, %" PRIu64 " not returned\n", g_calls, g_failed);
    for (u32 i = 0; i < 6u; i++)
        cpu->gpr[3u + i] = saved[i];
    cpu->lr = saved[6];
    cpu->pc = saved[7];
}

void kpadprobe_init(CPUState* cpu, const SymMap* map, const char* private_dir, const char* verified_path,
                    const char* layout_path) {
    g_map = map;
    g_cpu = cpu;
    g_chan = 0;
    memset(g_setup_calls, 0, sizeof(g_setup_calls));
    memset(&g_tuning, 0, sizeof(g_tuning));
    g_tuning_at_init = false;
    g_init_case_done = false;
    snprintf(g_verified_path, sizeof(g_verified_path), "%s", verified_path ? verified_path : "");
    snprintf(g_layout_path, sizeof(g_layout_path), "%s", layout_path ? layout_path : "");
    const char* cases = getenv("THAWMERE_KPADPROBE_CASES");
    g_cases = CASES_STAGE1;
    if (cases && strcmp(cases, "values") == 0)
        g_cases = CASES_VALUES;
    else if (cases && strcmp(cases, "stage2") == 0)
        g_cases = CASES_STAGE2;
    else if (cases && *cases && strcmp(cases, "stage1") != 0)
        fprintf(stderr, "THAWMERE_KPADPROBE_CASES=%s is not stage1, values or stage2; stage1\n", cases);
    const char* log = getenv("THAWMERE_KPAD_LOG");
    g_log = log && strcmp(log, "1") == 0;
    const char* dump = getenv("THAWMERE_KPAD_DUMP");
    g_dump_left = 0;
    g_game_pos_seen = false;
    g_game_revise_seen = false;
    if (dump && *dump && !wpad_parse_unsigned(dump, 0, KPAD_DUMP_MAX, &g_dump_left))
        fprintf(stderr, "THAWMERE_KPAD_DUMP=%s is not a number up to %u (digits only); no records are printed\n", dump,
                KPAD_DUMP_MAX);
    if (log && *log && !g_log && strcmp(log, "0") != 0)
        fprintf(stderr, "THAWMERE_KPAD_LOG=%s is not 0 or 1; off\n", log);
    const char* path = getenv("THAWMERE_KPADPROBE");
    g_kpad_read = sym_map_address_of(map, "KPADRead");
    g_kpad_set_pos = sym_map_address_of(map, "KPADSetPosParam");
    g_kpad_revise = sym_map_address_of(map, "KPADSetReviseMode");
    g_kpad_aiming = sym_map_address_of(map, "KPADEnableAimingMode");
    const bool probing = path && *path;
    if (g_log || probing) {
        hooks_observe(map, "KPADSetPosParam", watch_set_pos);
        hooks_observe(map, "KPADSetReviseMode", watch_revise);
    }
    if (g_log)
        hooks_observe(map, "KPADEnableAimingMode", log_aiming);
    hooks_filter(map, "KPADInit", init_filter);
    if (g_dump_left || probing)
        hooks_filter(map, "KPADRead", kpad_read);
    if (!probing)
        return;
    if (!audio_sink_path_allowed(private_dir, path)) {
        fprintf(stderr, "[kpadprobe] %s is not inside the private directory, not probing\n", path);
        return;
    }
    g_scratch = boot_reserve(cpu, SCRATCH_BYTES);
    g_out = fopen(path, "w");
    if (!g_scratch || !g_out || !g_kpad_read || !g_kpad_set_pos) {
        fprintf(stderr, "[kpadprobe] no scratch memory, output file or KPAD names, not probing\n");
        g_probe_done = true;
        return;
    }
    g_probe_armed = true;
}

#define PROBE_CHANNEL 0u
#define BUTTON_A 0x0800u
#define BUTTON_B 0x0400u
#define BUTTON_NUNCHUK_Z 0x2000u
#define BUTTON_NUNCHUK_C 0x4000u

static WpadRaw g_rest;

/** Calls a guest function and counts the call and a call that did not return. */
static bool call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    g_calls++;
    const bool returned = events_call(cpu, fn, args, argc);
    if (!returned)
        g_failed++;
    return returned;
}

/** Makes n samples of raw on the probe channel, each delivered to KPAD's sampling callback. */
static void feed(CPUState* cpu, const WpadRaw* raw, u32 n) {
    for (u32 i = 0; i < n; i++) {
        wpad_set_raw(g_chan, raw);
        wpad_store_sample(g_chan);
        const u32 cb = wpad_sampling_callback(g_chan);
        const u32 args[1] = {g_chan};
        if (cb)
            call(cpu, cb, args, 1);
    }
}

/** Calls the game's KPADRead on the scratch buffer and returns the number of records. */
static s32 kread(CPUState* cpu, u32 count) {
    const u32 args[3] = {g_chan, g_scratch, count};
    u32 value = 0;
    g_calls++;
    if (!events_call_value(cpu, g_kpad_read, args, 3, &value))
        g_failed++;
    return (s32)value;
}

/** Writes record i of the last read with a label. */
static void show(CPUState* cpu, const char* label, s32 i) {
    fprintf(g_out, "%s [%d] ", label, i);
    print_record(g_out, cpu, g_scratch + (u32)i * REC_SIZE);
}

/** Writes every record of a read of n. */
static void show_all(CPUState* cpu, const char* label, s32 n) {
    fprintf(g_out, "%s: read returned %d\n", label, n);
    for (s32 i = 0; i < n && i < (s32)REC_MAX; i++)
        show(cpu, label, i);
}

/** Runs the requests completed meanwhile (pointer command, info) synchronously. */
static void flush_replies(CPUState* cpu) {
    u32 fn = 0;
    u32 args[2] = {0, 0};
    u32 argc = 0;
    while (wpad_take_reply(&fn, args, &argc))
        call(cpu, fn, args, argc);
}

/** Calls a KPAD setter that takes the channel and two f32 values. */
static void set_pos_param(CPUState* cpu, double radius, double sensitivity) {
    const double f1 = cpu->fpr[1], f2 = cpu->fpr[2], p1 = cpu->ps1[1], p2 = cpu->ps1[2];
    cpu->fpr[1] = cpu->ps1[1] = (double)(float)radius;
    cpu->fpr[2] = cpu->ps1[2] = (double)(float)sensitivity;
    const u32 args[1] = {g_chan};
    call(cpu, g_kpad_set_pos, args, 1);
    cpu->fpr[1] = f1;
    cpu->fpr[2] = f2;
    cpu->ps1[1] = p1;
    cpu->ps1[2] = p2;
    fprintf(g_out, "set pos param (%g, %g)\n", radius, sensitivity);
}

static void set_revise(CPUState* cpu, s32 mode) {
    const u32 args[2] = {g_chan, (u32)mode};
    if (g_kpad_revise)
        call(cpu, g_kpad_revise, args, 2);
    fprintf(g_out, "set revise mode %d\n", mode);
}

/** Places two pointer objects around (cx, cy), separation d pixels, turned by angle degrees. */
static void place_pair(WpadRaw* raw, double cx, double cy, double d, double angle) {
    const double a = angle * 3.14159265358979323846 / 180.0;
    const double dx = cos(a) * d / 2.0;
    const double dy = sin(a) * d / 2.0;
    memset(raw->objects, 0, sizeof(raw->objects));
    raw->objects[0] = (WpadObject){(s16)lround(cx - dx), (s16)lround(cy - dy), 2, 0};
    raw->objects[1] = (WpadObject){(s16)lround(cx + dx), (s16)lround(cy + dy), 2, 1};
}

/** Feeds n samples of raw and reads after each, writing the newest record each time. */
static void series(CPUState* cpu, const char* label, const WpadRaw* raw, u32 n) {
    for (u32 k = 0; k < n; k++) {
        feed(cpu, raw, 1);
        const s32 got = kread(cpu, REC_MAX);
        char tag[96];
        snprintf(tag, sizeof(tag), "%s k=%u n=%d", label, k, got);
        if (got > 0)
            show(cpu, tag, 0);
        else
            fprintf(g_out, "%s: no record\n", tag);
    }
}

/** Settles KPAD on raw (many samples) and empties its queue. */
static void settle(CPUState* cpu, const WpadRaw* raw) {
    feed(cpu, raw, 40);
    kread(cpu, REC_MAX);
}

/** Writes n bytes of guest memory at address as hex words, 16 bytes per line. */
static void hexdump(CPUState* cpu, u32 address, u32 n) {
    for (u32 off = 0; off < n; off += 16u) {
        fprintf(g_out, "  +%03x:", off);
        for (u32 w = 0; w < 16u && off + w < n; w += 4u)
            fprintf(g_out, " %08x", mem_read32(cpu, address + off + w));
        fprintf(g_out, "\n");
    }
}

static void case_layout(CPUState* cpu) {
    fprintf(
        g_out,
        "\n# E-1 layout: 4 samples (buttons 1,2,4,8; raw acc x 10,20,30,40), one read of 16 into 0xEE-filled memory\n");
    WpadRaw raw = g_rest;
    settle(cpu, &raw);
    for (u32 i = 0; i < REC_SIZE * REC_MAX; i += 4u)
        mem_write32(cpu, g_scratch + i, 0xEEEEEEEEu);
    for (u32 i = 0; i < 4u; i++) {
        raw.buttons = (u16)(1u << i);
        raw.acc[0] = (s16)(10 * (i + 1u));
        feed(cpu, &raw, 1);
    }
    const s32 n = kread(cpu, REC_MAX);
    fprintf(g_out, "E-1 read returned %d\n", n);
    hexdump(cpu, g_scratch, REC_SIZE * 5u);
    raw.buttons = 0;
    raw.acc[0] = g_rest.acc[0];
    settle(cpu, &raw);
}

static void case_baseline(CPUState* cpu) {
    fprintf(g_out, "\n# E0 baseline: the queue at probe start, then one rest sample\n");
    show_all(cpu, "E0 queue", kread(cpu, REC_MAX));
    feed(cpu, &g_rest, 1);
    show_all(cpu, "E0 rest", kread(cpu, REC_MAX));
}

static void case_acc_axes(CPUState* cpu) {
    fprintf(g_out, "\n# E1 acceleration: one gravity unit (100 counts) on each raw axis, Remote and Nunchuk\n");
    static const s16 values[] = {100, -100, 200, 50};
    for (u32 axis = 0; axis < 3u; axis++) {
        for (u32 v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
            WpadRaw raw = g_rest;
            memset(raw.acc, 0, sizeof(raw.acc));
            memset(raw.ext_acc, 0, sizeof(raw.ext_acc));
            raw.acc[axis] = values[v];
            raw.ext_acc[axis] = values[v];
            settle(cpu, &raw);
            char label[64];
            snprintf(label, sizeof(label), "E1 axis=%u raw=%d", axis, values[v]);
            series(cpu, label, &raw, 1);
        }
    }
    fprintf(g_out, "\n# E1b acc step response: from 0 to 100 counts on raw axis 1, sample by sample\n");
    WpadRaw zero = g_rest;
    memset(zero.acc, 0, sizeof(zero.acc));
    memset(zero.ext_acc, 0, sizeof(zero.ext_acc));
    settle(cpu, &zero);
    WpadRaw step = zero;
    step.acc[1] = 100;
    step.ext_acc[1] = 100;
    series(cpu, "E1b", &step, 12);
    fprintf(g_out, "\n# E1c acc step response: small change (3 counts) on raw axis 1\n");
    WpadRaw small = step;
    small.acc[1] = 103;
    small.ext_acc[1] = 103;
    series(cpu, "E1c", &small, 8);
}

static void case_pointer(CPUState* cpu) {
    fprintf(g_out, "\n# E3 pointer: two objects, pos param (0, 1); centre, separation and angle sweeps\n");
    set_pos_param(cpu, 0.0, 1.0);
    static const double xs[] = {112, 312, 512, 712, 912};
    static const double ys[] = {84, 284, 384, 484, 684};
    static const double ds[] = {100, 200, 300, 400};
    static const double as[] = {-90, -45, -30, 0, 30, 45, 90, 180};
    WpadRaw raw = g_rest;
    char label[96];
    for (u32 i = 0; i < 5u; i++) {
        place_pair(&raw, xs[i], 384, 200, 0);
        settle(cpu, &raw);
        snprintf(label, sizeof(label), "E3 x cx=%g cy=384 d=200 a=0", xs[i]);
        series(cpu, label, &raw, 1);
    }
    for (u32 i = 0; i < 5u; i++) {
        place_pair(&raw, 512, ys[i], 200, 0);
        settle(cpu, &raw);
        snprintf(label, sizeof(label), "E3 y cx=512 cy=%g d=200 a=0", ys[i]);
        series(cpu, label, &raw, 1);
    }
    for (u32 i = 0; i < 4u; i++) {
        place_pair(&raw, 512, 384, ds[i], 0);
        settle(cpu, &raw);
        snprintf(label, sizeof(label), "E3 d cx=512 cy=384 d=%g a=0", ds[i]);
        series(cpu, label, &raw, 1);
    }
    for (u32 i = 0; i < 8u; i++) {
        place_pair(&raw, 512, 384, 200, as[i]);
        settle(cpu, &raw);
        snprintf(label, sizeof(label), "E3 a cx=512 cy=384 d=200 a=%g", as[i]);
        series(cpu, label, &raw, 1);
    }
    for (u32 i = 0; i < 5u; i++) {
        place_pair(&raw, xs[i], ys[i], 200, 0);
        settle(cpu, &raw);
        snprintf(label, sizeof(label), "E3 diag cx=%g cy=%g d=200 a=0", xs[i], ys[i]);
        series(cpu, label, &raw, 1);
    }
    fprintf(g_out, "\n# E4 pointer valid: two objects, one, none (size 0 at 0,0), none (size 0 at -1,-1), two again\n");
    place_pair(&raw, 512, 384, 200, 0);
    settle(cpu, &raw);
    series(cpu, "E4 two", &raw, 3);
    WpadRaw one = raw;
    one.objects[1] = (WpadObject){0, 0, 0, 0};
    series(cpu, "E4 one", &one, 6);
    WpadRaw none = raw;
    memset(none.objects, 0, sizeof(none.objects));
    series(cpu, "E4 none0", &none, 6);
    for (u32 i = 0; i < WPAD_OBJECTS; i++)
        none.objects[i] = (WpadObject){-1, -1, 0, 0};
    series(cpu, "E4 noneFF", &none, 6);
    series(cpu, "E4 two again", &raw, 8);
    fprintf(g_out, "\n# E4b one object moving, after two were seen\n");
    place_pair(&raw, 512, 384, 200, 0);
    settle(cpu, &raw);
    one = raw;
    one.objects[1] = (WpadObject){0, 0, 0, 0};
    series(cpu, "E4b one at left end", &one, 3);
    one.objects[0].x = (s16)(one.objects[0].x + 50);
    series(cpu, "E4b one moved +50", &one, 3);
}

/** Step responses of pos, horizon and dist for one pos parameter pair. */
static void steps_for(CPUState* cpu, const char* tag, double radius, double sensitivity) {
    char label[96];
    set_pos_param(cpu, radius, sensitivity);
    WpadRaw from = g_rest;
    WpadRaw to = g_rest;
    place_pair(&from, 512, 384, 200, 0);
    place_pair(&to, 612, 384, 200, 0);
    settle(cpu, &from);
    snprintf(label, sizeof(label), "E5 %s pos step x+100", tag);
    series(cpu, label, &to, 14);
    place_pair(&to, 616, 384, 200, 0);
    snprintf(label, sizeof(label), "E5 %s pos small step x+4", tag);
    series(cpu, label, &to, 8);
    place_pair(&to, 616, 384, 200, 30);
    snprintf(label, sizeof(label), "E5 %s horizon step 30deg", tag);
    series(cpu, label, &to, 10);
    place_pair(&to, 616, 384, 300, 30);
    snprintf(label, sizeof(label), "E5 %s dist step d300", tag);
    series(cpu, label, &to, 10);
}

/** Sets the revise mode and pos parameter pair the game set before the probe, those it did set. */
static void restore_game_settings(CPUState* cpu) {
    if (g_game_revise_seen)
        set_revise(cpu, g_game_revise);
    if (g_game_pos_seen)
        set_pos_param(cpu, g_game_radius, g_game_sensitivity);
}

static void case_smoothing(CPUState* cpu) {
    fprintf(g_out, "\n# E5 step responses for several pos parameter pairs, then the game's own pair under revise 0 "
                   "and 1\n");
    steps_for(cpu, "p(0,1)", 0.0, 1.0);
    steps_for(cpu, "p(0,0.5)", 0.0, 0.5);
    steps_for(cpu, "p(0.1,1)", 0.1, 1.0);
    steps_for(cpu, "p(0.05,0.5)", 0.05, 0.5);
    if (g_game_pos_seen) {
        fprintf(g_out, "E5 the game's pair, seen at run time: (%.9g, %.9g)\n", g_game_radius, g_game_sensitivity);
        set_revise(cpu, 0);
        steps_for(cpu, "rev0 p(game)", g_game_radius, g_game_sensitivity);
        set_revise(cpu, 1);
        steps_for(cpu, "rev1 p(game)", g_game_radius, g_game_sensitivity);
    } else {
        fprintf(g_out, "E5 the game set no pos parameter pair before the probe; its cases are skipped\n");
    }
    restore_game_settings(cpu);
}

static void case_buttons(CPUState* cpu) {
    fprintf(g_out, "\n# E6 buttons: several samples per read, then across reads; Nunchuk C and Z\n");
    WpadRaw raw = g_rest;
    settle(cpu, &raw);
    static const u16 seq[] = {0, BUTTON_A, BUTTON_A | BUTTON_B, BUTTON_B};
    for (u32 i = 0; i < 4u; i++) {
        raw.buttons = seq[i];
        feed(cpu, &raw, 1);
    }
    show_all(cpu, "E6 four samples in one read (0, A, A+B, B)", kread(cpu, REC_MAX));
    raw.buttons = BUTTON_B;
    feed(cpu, &raw, 1);
    show_all(cpu, "E6 next read (B)", kread(cpu, REC_MAX));
    raw.buttons = 0;
    feed(cpu, &raw, 2);
    show_all(cpu, "E6 next read (0, 0)", kread(cpu, REC_MAX));
    static const u16 seq2[] = {BUTTON_A, 0, BUTTON_A, 0, BUTTON_A};
    for (u32 i = 0; i < 5u; i++) {
        raw.buttons = seq2[i];
        feed(cpu, &raw, 1);
    }
    show_all(cpu, "E6 taps in one read (A, 0, A, 0, A)", kread(cpu, REC_MAX));
    for (u32 i = 0; i < 4u; i++) {
        raw.buttons = BUTTON_A;
        feed(cpu, &raw, 1);
    }
    show_all(cpu, "E6 read of 2 out of 4 held samples", kread(cpu, 2));
    show_all(cpu, "E6 the read after it", kread(cpu, REC_MAX));
    raw.buttons = BUTTON_NUNCHUK_C | BUTTON_NUNCHUK_Z;
    feed(cpu, &raw, 1);
    show_all(cpu, "E6 Nunchuk C+Z (device type 1)", kread(cpu, REC_MAX));
    raw.buttons = 0x00E0u;
    feed(cpu, &raw, 1);
    show_all(cpu, "E6 unused bits 0x00e0", kread(cpu, REC_MAX));
    raw.buttons = 0;
    settle(cpu, &raw);
    fprintf(g_out, "\n# E6b five samples, buffer of 3; then twenty samples\n");
    for (u32 i = 0; i < 5u; i++) {
        raw.buttons = (u16)(1u << i);
        feed(cpu, &raw, 1);
    }
    show_all(cpu, "E6b five samples, count 3", kread(cpu, 3));
    show_all(cpu, "E6b next read", kread(cpu, REC_MAX));
    for (u32 i = 0; i < 20u; i++) {
        raw.buttons = (u16)(i & 0x1Fu);
        feed(cpu, &raw, 1);
    }
    show_all(cpu, "E6b twenty samples, count 16", kread(cpu, REC_MAX));
    raw.buttons = 0;
    settle(cpu, &raw);
}

static void case_errors(CPUState* cpu) {
    fprintf(g_out, "\n# E7 error byte: which sample's error each record carries\n");
    WpadRaw raw = g_rest;
    settle(cpu, &raw);
    static const s8 errs[] = {0, -2, 0, -3, -7, 0};
    for (u32 i = 0; i < 6u; i++) {
        raw.error = errs[i];
        raw.buttons = (u16)(1u << i);
        feed(cpu, &raw, 1);
    }
    show_all(cpu, "E7 errors (0,-2,0,-3,-7,0), buttons bit i", kread(cpu, REC_MAX));
    raw.error = -2;
    raw.buttons = BUTTON_A;
    feed(cpu, &raw, 1);
    show_all(cpu, "E7 one error -2 with A held", kread(cpu, REC_MAX));
    raw.error = 0;
    raw.buttons = 0;
    settle(cpu, &raw);
}

static void case_copy_sizes(CPUState* cpu) {
    fprintf(g_out, "\n# E8 WPADRead copy size and error samples (sentinels in the Nunchuk part)\n");
    WpadRaw raw = g_rest;
    raw.stick[0] = 0x55;
    raw.stick[1] = -0x33;
    raw.ext_acc[0] = 123;
    raw.ext_acc[1] = -77;
    raw.ext_acc[2] = 45;
    static const u32 sizes[] = {WPAD_CORE_SIZE, WPAD_CORE_SIZE + 2u, WPAD_NUNCHUK_SIZE - 2u, WPAD_NUNCHUK_SIZE};
    for (u32 i = 0; i < 4u; i++) {
        wpad_set_copy_sizes(sizes[i], 0);
        WpadRaw plain = g_rest;
        settle(cpu, &plain);
        feed(cpu, &raw, 3);
        char label[64];
        snprintf(label, sizeof(label), "E8 copy size 0x%x", sizes[i]);
        show_all(cpu, label, kread(cpu, 1));
    }
    wpad_set_copy_sizes(0, 0);
    for (u32 full = 0; full < 2u; full++) {
        WpadRaw plain = g_rest;
        settle(cpu, &plain);
        feed(cpu, &raw, 2);
        WpadRaw bad = raw;
        bad.error = -2;
        bad.stick[0] = 0x11;
        bad.ext_acc[0] = 300;
        wpad_set_copy_sizes(0, full ? WPAD_NUNCHUK_SIZE : WPAD_CORE_SIZE);
        feed(cpu, &bad, 1);
        show_all(cpu, full ? "E8 error -2 copied with the full size" : "E8 error -2 copied with the core size",
                 kread(cpu, REC_MAX));
        wpad_set_copy_sizes(0, 0);
    }
    WpadRaw plain = g_rest;
    settle(cpu, &plain);
}

static void case_stick(CPUState* cpu) {
    fprintf(g_out, "\n# E10 Nunchuk stick: raw s8 sweeps and diagonals\n");
    static const s8 vals[] = {-128, -127, -100, -90, -80, -70, -60, -40, -20, -16, -12, -8, -4, -2,  -1,
                              0,    1,    2,    4,   8,   12,  16,  20,  40,  60,  70,  80, 90, 100, 127};
    WpadRaw raw = g_rest;
    char label[64];
    for (u32 axis = 0; axis < 2u; axis++) {
        for (u32 i = 0; i < sizeof(vals); i++) {
            raw.stick[0] = axis == 0 ? vals[i] : 0;
            raw.stick[1] = axis == 1 ? vals[i] : 0;
            feed(cpu, &raw, 2);
            snprintf(label, sizeof(label), "E10 stick axis=%u raw=%d", axis, vals[i]);
            const s32 n = kread(cpu, REC_MAX);
            if (n > 0)
                show(cpu, label, 0);
        }
    }
    static const s8 diag[][2] = {{127, 127}, {-128, -128}, {100, 100}, {80, 80}, {60, 60}, {-80, 80}, {90, -90}};
    for (u32 i = 0; i < sizeof(diag) / sizeof(diag[0]); i++) {
        raw.stick[0] = diag[i][0];
        raw.stick[1] = diag[i][1];
        feed(cpu, &raw, 2);
        snprintf(label, sizeof(label), "E10 diag (%d,%d)", diag[i][0], diag[i][1]);
        const s32 n = kread(cpu, REC_MAX);
        if (n > 0)
            show(cpu, label, 0);
    }
    raw.stick[0] = raw.stick[1] = 0;
    settle(cpu, &raw);
}

static void case_classic(CPUState* cpu) {
    fprintf(g_out, "\n# E11 Classic Controller: device type 2 on the connected channel\n");
    u32 format = 0, dpd = 0;
    wpad_force_connected(PROBE_CHANNEL, true, WPAD_DEV_CLASSIC);
    WpadRaw raw = g_rest;
    feed(cpu, &raw, 6);
    flush_replies(cpu);
    feed(cpu, &raw, 6);
    wpad_channel_state(PROBE_CHANNEL, &format, &dpd);
    fprintf(g_out, "E11 after the change: format %u, pointer command %u\n", format, dpd);
    show_all(cpu, "E11 records after the change", kread(cpu, 4));
    static const s16 vals[] = {-2048, -1024, -512, -300, -200, -100, -50,  -10, 0,
                               10,    50,    100,  200,  300,  512,  1024, 2047};
    char label[80];
    for (u32 stick = 0; stick < 4u; stick++) {
        for (u32 i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
            WpadRaw c = g_rest;
            s16* target = stick < 2u ? &c.classic_left[stick] : &c.classic_right[stick - 2u];
            *target = vals[i];
            feed(cpu, &c, 2);
            snprintf(label, sizeof(label), "E11 stick %s.%c raw=%d", stick < 2u ? "left" : "right",
                     (stick & 1u) ? 'y' : 'x', vals[i]);
            if (kread(cpu, REC_MAX) > 0)
                show(cpu, label, 0);
        }
    }
    static const u8 trig[] = {0, 1, 8, 16, 31, 32, 64, 128, 200, 255};
    for (u32 i = 0; i < sizeof(trig); i++) {
        WpadRaw c = g_rest;
        c.classic_trigger[0] = trig[i];
        c.classic_trigger[1] = (u8)(255u - trig[i]);
        feed(cpu, &c, 2);
        snprintf(label, sizeof(label), "E11 triggers L=%u R=%u", trig[i], 255u - trig[i]);
        if (kread(cpu, REC_MAX) > 0)
            show(cpu, label, 0);
    }
    WpadRaw c = g_rest;
    c.classic_buttons = 0x0008u | 0x0004u;
    c.buttons = BUTTON_A;
    feed(cpu, &c, 1);
    show_all(cpu, "E11 Classic X+ZR with Remote A", kread(cpu, REC_MAX));
    c.classic_buttons = 0;
    c.buttons = 0;
    feed(cpu, &c, 1);
    show_all(cpu, "E11 released", kread(cpu, REC_MAX));
    c.classic_left[0] = 2047;
    c.classic_left[1] = 2047;
    feed(cpu, &c, 2);
    show_all(cpu, "E11 left diagonal (2047, 2047)", kread(cpu, 1));
    wpad_force_connected(PROBE_CHANNEL, true, WPAD_DEV_NUNCHUK);
    feed(cpu, &raw, 6);
    flush_replies(cpu);
    feed(cpu, &raw, 6);
    wpad_channel_state(PROBE_CHANNEL, &format, &dpd);
    fprintf(g_out, "E11 back to device type 1: format %u, pointer command %u\n", format, dpd);
    settle(cpu, &raw);
}

/** Feeds a sample of rest with buttons, raw acc x and error, for the lag-aware experiments. */
static void feed_marked(CPUState* cpu, u16 buttons, s16 acc_x, s8 error) {
    WpadRaw raw = g_rest;
    raw.buttons = buttons;
    raw.acc[0] = acc_x;
    raw.error = error;
    feed(cpu, &raw, 1);
}

static void case_errors_lagged(CPUState* cpu) {
    fprintf(g_out,
            "\n# E7b error samples, each run closed by two plain samples so that every marked sample is visible\n");
    WpadRaw raw = g_rest;
    settle(cpu, &raw);
    feed_marked(cpu, 0x0001u, 10, 0);
    feed_marked(cpu, 0x0002u, 20, -2);
    feed_marked(cpu, 0x0004u, 30, 0);
    feed_marked(cpu, 0x0004u, 30, 0);
    feed_marked(cpu, 0x0004u, 30, 0);
    show_all(cpu, "E7b (btn 1 acc 10 err 0), (btn 2 acc 20 err -2), (btn 4 acc 30 err 0) x3", kread(cpu, REC_MAX));
    settle(cpu, &raw);
    feed_marked(cpu, 0x0800u, 10, 0);
    feed_marked(cpu, 0x0400u, 50, -2);
    feed_marked(cpu, 0x0400u, 50, -2);
    feed_marked(cpu, 0x0800u, 90, 0);
    feed_marked(cpu, 0x0800u, 90, 0);
    show_all(cpu, "E7b (A acc 10), (B acc 50 err -2) x2, (A acc 90) x2", kread(cpu, REC_MAX));
    settle(cpu, &raw);
    feed_marked(cpu, 0x0800u, 10, -3);
    feed_marked(cpu, 0x0800u, 10, -3);
    feed_marked(cpu, 0, 0, 0);
    show_all(cpu, "E7b A held only in two samples with error -3, then plain", kread(cpu, REC_MAX));
    settle(cpu, &raw);
    fprintf(g_out, "\n# E8b WPADRead error rule, lag-aware: sentinel samples, an error sample, a plain sample\n");
    for (u32 full = 0; full < 2u; full++) {
        WpadRaw good = g_rest;
        good.stick[0] = 0x55;
        good.stick[1] = -0x33;
        good.ext_acc[0] = 123;
        settle(cpu, &good);
        WpadRaw bad = good;
        bad.error = -2;
        bad.stick[0] = 0x11;
        bad.stick[1] = 0x22;
        bad.ext_acc[0] = 300;
        bad.acc[0] = 77;
        wpad_set_copy_sizes(0, full ? WPAD_NUNCHUK_SIZE : WPAD_CORE_SIZE);
        feed(cpu, &bad, 1);
        wpad_set_copy_sizes(0, 0);
        WpadRaw after = g_rest;
        after.stick[0] = 0x40;
        feed(cpu, &after, 2);
        show_all(cpu, full ? "E8b error sample copied with 0x32 bytes" : "E8b error sample copied with 0x2a bytes",
                 kread(cpu, REC_MAX));
    }
    settle(cpu, &raw);
}

/** Places the pair turned by angle degrees and the matching gravity (sign selects the roll direction). */
static void rolled(WpadRaw* raw, double cx, double cy, double d, double angle, int sign) {
    *raw = g_rest;
    place_pair(raw, cx, cy, d, angle);
    const double a = angle * 3.14159265358979323846 / 180.0;
    raw->acc[0] = (s16)lround(-100.0 * sign * sin(a));
    raw->acc[1] = 0;
    raw->acc[2] = (s16)lround(100.0 * cos(a));
}

static void case_roll(CPUState* cpu) {
    fprintf(g_out, "\n# E13 roll: pair turned with matching gravity, both signs, pos param (0, 1)\n");
    set_pos_param(cpu, 0.0, 1.0);
    static const double as[] = {-90, -60, -30, -10, 10, 30, 60, 90};
    WpadRaw raw;
    char label[96];
    for (int sign = -1; sign <= 1; sign += 2) {
        for (u32 i = 0; i < 8u; i++) {
            rolled(&raw, 512, 384, 200, as[i], sign);
            settle(cpu, &raw);
            snprintf(label, sizeof(label), "E13 sign=%d a=%g acc raw (%d %d %d)", sign, as[i], raw.acc[0], raw.acc[1],
                     raw.acc[2]);
            series(cpu, label, &raw, 2);
        }
    }
    fprintf(g_out, "\n# E14 horizon and dist step responses with matching gravity, the game's revise mode and pair\n");
    if (!g_game_pos_seen) {
        fprintf(g_out, "E14 the game set no pos parameter pair before the probe; skipped\n");
        rolled(&raw, 512, 384, 200, 0, 1);
        settle(cpu, &raw);
        return;
    }
    for (int sign = -1; sign <= 1; sign += 2) {
        restore_game_settings(cpu);
        rolled(&raw, 512, 384, 200, 0, sign);
        settle(cpu, &raw);
        rolled(&raw, 512, 384, 200, 30, sign);
        snprintf(label, sizeof(label), "E14 sign=%d horizon step 0->30", sign);
        series(cpu, label, &raw, 12);
        rolled(&raw, 512, 384, 300, 30, sign);
        snprintf(label, sizeof(label), "E14 sign=%d dist step 200->300 px", sign);
        series(cpu, label, &raw, 12);
    }
    rolled(&raw, 512, 384, 200, 0, 1);
    settle(cpu, &raw);
}

/** Connects or disconnects the probe channel and runs KPAD's connect handler and the replies synchronously. */
static void probe_connect(CPUState* cpu, bool connected) {
    wpad_force_connected(g_chan, connected, WPAD_DEV_NUNCHUK);
    const u32 cb = wpad_connect_callback(g_chan);
    const u32 args[2] = {g_chan, connected ? 0u : 0xFFFFFFFFu};
    if (cb)
        call(cpu, cb, args, 2);
    flush_replies(cpu);
}

static void case_disconnect(CPUState* cpu) {
    fprintf(g_out, "\n# E9 disconnect with queued samples, then reconnect\n");
    WpadRaw raw = g_rest;
    raw.buttons = BUTTON_A;
    place_pair(&raw, 512, 384, 200, 0);
    settle(cpu, &raw);
    feed(cpu, &raw, 5);
    probe_connect(cpu, false);
    show_all(cpu, "E9 read after the disconnect", kread(cpu, REC_MAX));
    show_all(cpu, "E9 second read after the disconnect", kread(cpu, REC_MAX));
    probe_connect(cpu, true);
    u32 format = 0, dpd = 0;
    wpad_channel_state(PROBE_CHANNEL, &format, &dpd);
    fprintf(g_out, "E9 after reconnect: format %u, pointer command %u\n", format, dpd);
    show_all(cpu, "E9 read right after the reconnect", kread(cpu, REC_MAX));
    feed(cpu, &raw, 3);
    show_all(cpu, "E9 three samples after the reconnect (A held, pointer)", kread(cpu, REC_MAX));
    for (u32 i = 0; i < 3u; i++) {
        feed(cpu, &raw, 1);
        wpad_channel_state(PROBE_CHANNEL, &format, &dpd);
        fprintf(g_out, "E9 format %u, pointer command %u\n", format, dpd);
        flush_replies(cpu);
    }
    show_all(cpu, "E9 later", kread(cpu, REC_MAX));
}

static void case_reinit(CPUState* cpu) {
    fprintf(g_out, "\n# E12 KPAD start-up again (KPADInit), defaults, then a connect without set-up calls\n");
    const u32 kpad_init = sym_map_address_of(g_map, "KPADInit");
    if (!kpad_init) {
        fprintf(g_out, "E12 KPADInit not in the map\n");
        return;
    }
    call(cpu, kpad_init, NULL, 0);
    u32 format = 0, dpd = 0;
    wpad_channel_state(PROBE_CHANNEL, &format, &dpd);
    fprintf(g_out, "E12 after KPADInit: format %u, pointer command %u\n", format, dpd);
    show_all(cpu, "E12 read after KPADInit", kread(cpu, REC_MAX));
    WpadRaw raw = g_rest;
    feed(cpu, &raw, 2);
    show_all(cpu, "E12 two samples after KPADInit", kread(cpu, REC_MAX));
    probe_connect(cpu, false);
    probe_connect(cpu, true);
    wpad_channel_state(PROBE_CHANNEL, &format, &dpd);
    fprintf(g_out, "E12 after a reconnect: format %u, pointer command %u\n", format, dpd);
    show_all(cpu, "E12 read right after the reconnect", kread(cpu, REC_MAX));
    place_pair(&raw, 612, 384, 200, 0);
    feed(cpu, &raw, 3);
    show_all(cpu, "E12 three pointer samples, defaults (no pos param, no revise, no aiming)", kread(cpu, REC_MAX));
    WpadRaw from = g_rest;
    place_pair(&from, 512, 384, 200, 0);
    settle(cpu, &from);
    series(cpu, "E12 default pos step x+100", &raw, 14);
    set_revise(cpu, 0);
    settle(cpu, &from);
    series(cpu, "E12 explicit revise 0 pos step x+100", &raw, 14);
    static const double xs[] = {112, 312, 512, 712, 912};
    char label[80];
    set_pos_param(cpu, 0.0, 1.0);
    for (u32 i = 0; i < 5u; i++) {
        place_pair(&raw, xs[i], 384, 200, 0);
        settle(cpu, &raw);
        snprintf(label, sizeof(label), "E12 no aiming x cx=%g", xs[i]);
        series(cpu, label, &raw, 1);
    }
    if (g_kpad_aiming) {
        const u32 args[1] = {PROBE_CHANNEL};
        call(cpu, g_kpad_aiming, args, 1);
        fprintf(g_out, "E12 aiming mode on\n");
        for (u32 i = 0; i < 5u; i++) {
            place_pair(&raw, xs[i], 384, 200, 0);
            settle(cpu, &raw);
            snprintf(label, sizeof(label), "E12 aiming x cx=%g", xs[i]);
            series(cpu, label, &raw, 1);
        }
    }
}

#define S2_GRAVITY_UNIT 100.0
#define S2_SETTLE 40u
#define S2_HOLD 2u
#define S2_FIND_POINTER_MAX 60u

static char g_s2_tag[160];
static char g_s2_prev[160];

/**
 * Feeds one sample of raw on the probe channel tagged with tag, reads, and writes the record of the previous sample
 * with that sample's tag. Returns the number of records the read returned.
 */
static s32 s2_step(CPUState* cpu, const WpadRaw* raw, const char* tag) {
    feed(cpu, raw, 1);
    snprintf(g_s2_prev, sizeof(g_s2_prev), "%s", g_s2_tag);
    snprintf(g_s2_tag, sizeof(g_s2_tag), "%s", tag);
    const s32 n = kread(cpu, REC_MAX);
    if (n != 1) {
        fprintf(g_out, "S2 N ch=%u n=%d after %s\n", g_chan, n, g_s2_prev);
        for (s32 i = 0; i < n && i < (s32)REC_MAX; i++) {
            fprintf(g_out, "S2 X ch=%u i=%d | ", g_chan, i);
            print_record(g_out, cpu, g_scratch + (u32)i * REC_SIZE);
        }
        return n;
    }
    fprintf(g_out, "S2 R ch=%u %s | ", g_chan, g_s2_prev);
    print_record(g_out, cpu, g_scratch);
    return n;
}

/** Feeds raw count times with s2_step. */
static void s2_hold(CPUState* cpu, const WpadRaw* raw, const char* tag, u32 count) {
    for (u32 i = 0; i < count; i++)
        s2_step(cpu, raw, tag);
}

/** Starts a stretch: empties the queue so that the next s2_step returns the sample before it, and names the stretch. */
static void s2_begin(CPUState* cpu, const char* title) {
    if (g_log)
        fprintf(stderr, "[kpadprobe] ch%u %s\n", g_chan, title);
    kread(cpu, REC_MAX);
    snprintf(g_s2_tag, sizeof(g_s2_tag), "case=gap");
    fprintf(g_out, "S2 B ch=%u %s\n", g_chan, title);
}

/** Writes the values read and where they came from (private output only). */
static void s2_values(void) {
    fprintf(g_out, "S2 V read at %s\n", g_tuning_at_init ? "the game's first KPADInit" : "the probe");
    for (u32 i = 0; i < KPAD_TUNE_COUNT; i++) {
        float f;
        memcpy(&f, &g_tuning.bits[i], sizeof(f));
        fprintf(g_out, "S2 V %s bits=%08x f32=%.9g s32=%d reason=%s\n", kpad_tuning_label_name(i), g_tuning.bits[i], f,
                (s32)g_tuning.bits[i], kpad_tuning_reason_text(g_tuning.reason[i]));
    }
    fprintf(g_out, "S2 V from the game's data: %u of %u\n", g_tuning.from_game, (unsigned)KPAD_TUNE_COUNT);
}

/** Returns true when every one of the nine labels came from the game's data. */
static bool s2_all_read(void) {
    return g_tuning.from_game == KPAD_TUNE_COUNT;
}

/** Holds a Nunchuk stick input (counts) for S2_HOLD samples, skipping one that does not fit the s8 field. */
static void s2_nunchuk(CPUState* cpu, const char* sub, long x, long y) {
    if (x < -128 || x > 127 || y < -128 || y > 127) {
        fprintf(g_out, "S2 S %s nunchuk (%ld %ld) does not fit the field, skipped\n", sub, x, y);
        return;
    }
    WpadRaw raw = g_rest;
    raw.stick[0] = (s8)x;
    raw.stick[1] = (s8)y;
    char tag[160];
    snprintf(tag, sizeof(tag), "case=%s kind=nun in=%ld,%ld", sub, x, y);
    s2_hold(cpu, &raw, tag, S2_HOLD);
}

/** Holds the same Classic stick input (counts) on both sticks for S2_HOLD samples. */
static void s2_classic(CPUState* cpu, const char* sub, long x, long y) {
    if (x < -32768 || x > 32767 || y < -32768 || y > 32767) {
        fprintf(g_out, "S2 S %s classic (%ld %ld) does not fit the field, skipped\n", sub, x, y);
        return;
    }
    WpadRaw raw = g_rest;
    raw.classic_left[0] = raw.classic_right[0] = (s16)x;
    raw.classic_left[1] = raw.classic_right[1] = (s16)y;
    char tag[160];
    snprintf(tag, sizeof(tag), "case=%s kind=cls in=%ld,%ld", sub, x, y);
    s2_hold(cpu, &raw, tag, S2_HOLD);
}

/** Runs sub-cases (a)1-(a)4 for one stick kind with dead zone m and upper bound big_m. */
static void s2_sticks(CPUState* cpu, bool classic, s32 m, s32 big_m) {
    void (*put)(CPUState*, const char*, long, long) = classic ? s2_classic : s2_nunchuk;
    const double root2 = sqrt(2.0);
    const long d = (long)floor((double)m / root2) + 1;
    if ((double)d * root2 > (double)m && d <= m) {
        put(cpu, "a1", d, d);
        put(cpu, "a1", -d, d);
    } else {
        fprintf(g_out, "S2 S a1 %s skipped: d %ld is above the dead zone\n", classic ? "classic" : "nunchuk", d);
    }
    static const double ks[] = {0.25, 0.5, 0.75};
    static const double angles2[] = {30, 45, 150, 240, 315};
    for (u32 k = 0; k < 3u; k++)
        for (u32 a = 0; a < 5u; a++) {
            const double len = (double)m + ks[k] * (double)(big_m - m);
            const double rad = angles2[a] * 3.14159265358979323846 / 180.0;
            put(cpu, "a2", lround(len * cos(rad)), lround(len * sin(rad)));
        }
    static const double angles3[] = {45, 210};
    for (s32 dl = -1; dl <= 1; dl++)
        for (u32 a = 0; a < 2u; a++) {
            const double len = (double)(big_m + dl);
            const double rad = angles3[a] * 3.14159265358979323846 / 180.0;
            put(cpu, "a3", lround(len * cos(rad)), lround(len * sin(rad)));
        }
    const long axis_values[] = {m, (long)m + 1, (long)big_m - 1, big_m, (long)big_m + 1};
    for (u32 i = 0; i < 5u; i++)
        for (int sign = -1; sign <= 1; sign += 2) {
            put(cpu, "a4", sign * axis_values[i], 0);
            put(cpu, "a4", 0, sign * axis_values[i]);
        }
}

/** Holds a Classic trigger input on both triggers for S2_HOLD samples. */
static void s2_trigger(CPUState* cpu, long v) {
    if (v < 0 || v > 255) {
        fprintf(g_out, "S2 S a5 trigger %ld does not fit the field, skipped\n", v);
        return;
    }
    WpadRaw raw = g_rest;
    raw.classic_trigger[0] = raw.classic_trigger[1] = (u8)v;
    char tag[160];
    snprintf(tag, sizeof(tag), "case=a5 kind=trg in=%ld,%ld", v, v);
    s2_hold(cpu, &raw, tag, S2_HOLD);
}

/** Changes the probe channel's device type and feeds rest samples until its records carry no error. */
static void s2_device(CPUState* cpu, u32 device_type) {
    wpad_force_connected(g_chan, true, device_type);
    char tag[64];
    snprintf(tag, sizeof(tag), "case=dev kind=rest dev=%u", device_type);
    for (u32 i = 0; i < 6u; i++) {
        s2_step(cpu, &g_rest, tag);
        flush_replies(cpu);
    }
    s2_hold(cpu, &g_rest, tag, 12u);
}

/** Case (a): sticks off the axes, around the upper bound and on the axes, and the Classic triggers. */
static void s2_case_a(CPUState* cpu) {
    s2_begin(cpu, "case a: Nunchuk stick");
    s2_sticks(cpu, false, g_tuning.n1, g_tuning.n2);
    s2_hold(cpu, &g_rest, "case=a9 kind=rest", S2_HOLD);
    s2_begin(cpu, "case a: Classic sticks (both sticks given the same input)");
    s2_device(cpu, WPAD_DEV_CLASSIC);
    s2_sticks(cpu, true, g_tuning.c1, g_tuning.c2);
    s2_begin(cpu, "case a5: Classic triggers (both given the same input)");
    const s32 t = g_tuning.t1;
    const s32 big_t = g_tuning.t2;
    const long values[] = {
        0, t, (long)t + 1, lround(((double)t + (double)big_t) / 2.0), (long)big_t - 1, big_t, (long)big_t + 1, 255};
    for (u32 i = 0; i < sizeof(values) / sizeof(values[0]); i++)
        s2_trigger(cpu, values[i]);
    s2_hold(cpu, &g_rest, "case=a9 kind=rest", S2_HOLD);
    s2_device(cpu, WPAD_DEV_NUNCHUK);
}

/** Holds raw acceleration counts on the Remote (r) and the Nunchuk (e) for S2_HOLD samples. */
static void s2_acc(CPUState* cpu, const char* sub, const long r[3], const long e[3], u32 count) {
    WpadRaw raw = g_rest;
    for (u32 i = 0; i < 3u; i++) {
        if (r[i] < -32768 || r[i] > 32767 || e[i] < -32768 || e[i] > 32767) {
            fprintf(g_out, "S2 S %s acceleration does not fit the field, skipped\n", sub);
            return;
        }
        raw.acc[i] = (s16)r[i];
        raw.ext_acc[i] = (s16)e[i];
    }
    char tag[160];
    snprintf(tag, sizeof(tag), "case=%s kind=acc in=%ld,%ld,%ld,%ld,%ld,%ld", sub, r[0], r[1], r[2], e[0], e[1], e[2]);
    s2_hold(cpu, &raw, tag, count);
}

/** Case (b): acceleration beyond the limits, given on the raw axes in multiples of each device's limit. */
static void s2_case_b(CPUState* cpu) {
    s2_begin(cpu, "case b: acceleration limits (raw axes; limits in gravity units of 100 counts)");
    const double lr = (double)g_tuning.l1 * S2_GRAVITY_UNIT;
    const double le = (double)g_tuning.l2 * S2_GRAVITY_UNIT;
    static const double ks[] = {0.5, 0.99, 1.01, 1.5, 2.0};
    s2_acc(cpu, "b0", (const long[3]){0, 0, 0}, (const long[3]){0, 0, 0}, 4u);
    for (u32 axis = 0; axis < 3u; axis++)
        for (int sign = -1; sign <= 1; sign += 2)
            for (u32 k = 0; k < 5u; k++) {
                long r[3] = {0, 0, 0};
                long e[3] = {0, 0, 0};
                r[axis] = sign * lround(ks[k] * lr);
                e[axis] = sign * lround(ks[k] * le);
                s2_acc(cpu, "b1", r, e, S2_HOLD);
            }
    static const double combos[][3] = {{1.5, 1.5, 0}, {1.5, -1.5, 1.5}, {1.5, 0.5, 0}};
    for (u32 c = 0; c < 3u; c++)
        for (u32 rot = 0; rot < 3u; rot++) {
            long r[3];
            long e[3];
            for (u32 i = 0; i < 3u; i++) {
                r[(i + rot) % 3u] = lround(combos[c][i] * lr);
                e[(i + rot) % 3u] = lround(combos[c][i] * le);
            }
            s2_acc(cpu, "b2", r, e, S2_HOLD);
        }
    const double between = (lr + le) / 2.0;
    for (u32 axis = 0; axis < 3u; axis++)
        for (int sign = -1; sign <= 1; sign += 2) {
            long r[3] = {0, 0, 0};
            r[axis] = sign * lround(between);
            s2_acc(cpu, "b3", r, r, S2_HOLD);
        }
    s2_hold(cpu, &g_rest, "case=b9 kind=rest", 4u);
}

/** Case (c): acc vertical with two non-zero components, each input held 16 samples after a settled rest. */
static void s2_case_c(CPUState* cpu) {
    s2_begin(cpu, "case c: acc vertical, inputs in raw counts");
    static const long inputs[][3] = {{-60, 80, 0}, {-36, 80, -48}, {60, 80, 0}, {-80, -60, 0}, {-60, 90, 0}};
    const long zero[3] = {0, 0, 0};
    for (u32 i = 0; i < 5u; i++) {
        long rest[3] = {g_rest.acc[0], g_rest.acc[1], g_rest.acc[2]};
        s2_acc(cpu, "c0", rest, zero, S2_SETTLE);
        s2_acc(cpu, "c1", inputs[i], zero, 16u);
    }
    s2_hold(cpu, &g_rest, "case=c9 kind=rest", 4u);
}

/** Places the pointer pair at camera x cx (other values fixed) with rest acceleration. */
static void s2_pointer(WpadRaw* raw, long cx) {
    *raw = g_rest;
    place_pair(raw, (double)cx, 384, 200, 0);
}

/** Holds the pointer at camera x cx for count samples. */
static void s2_point(CPUState* cpu, const char* sub, long cx, u32 count) {
    WpadRaw raw;
    s2_pointer(&raw, cx);
    char tag[160];
    snprintf(tag, sizeof(tag), "case=%s kind=ptr in=%ld", sub, cx);
    s2_hold(cpu, &raw, tag, count);
}

/** Connects the probe channel and feeds pointer samples until a record shows the pointer; returns false otherwise. */
static bool s2_find_pointer(CPUState* cpu, long cx) {
    if (g_log)
        fprintf(stderr, "[kpadprobe] connect ch%u\n", g_chan);
    probe_connect(cpu, true);
    if (g_log)
        fprintf(stderr, "[kpadprobe] connected ch%u\n", g_chan);
    WpadRaw raw;
    s2_pointer(&raw, cx);
    char tag[64];
    snprintf(tag, sizeof(tag), "case=d0 kind=ptr in=%ld", cx);
    for (u32 i = 0; i < S2_FIND_POINTER_MAX; i++) {
        const s32 n = s2_step(cpu, &raw, tag);
        flush_replies(cpu);
        const u32 r = g_scratch;
        if (n == 1 && strcmp(g_s2_prev, tag) == 0 && (s8)mem_read8(cpu, r + 0x5E) == 2 &&
            (s8)mem_read8(cpu, r + 0x5D) == 0)
            return true;
    }
    return false;
}

#define S2_X0 512
#define S2_BIG_STEP 90
#define S2_SMALL_STEP 11

/** Case (d) on the probe channel: default smoothing, then a synthetic pair with no revise mode call. */
static bool s2_case_d_on(CPUState* cpu) {
    fprintf(g_out, "S2 D ch=%u wpad connect callback %08x, set-up calls seen before %u\n", g_chan,
            wpad_connect_callback(g_chan), g_setup_calls[g_chan]);
    if (!wpad_connect_callback(g_chan) || g_setup_calls[g_chan]) {
        fprintf(g_out, "S2 D ch=%u not usable\n", g_chan);
        return false;
    }
    s2_begin(cpu, "case d: connect");
    if (!s2_find_pointer(cpu, S2_X0)) {
        u32 format = 0, dpd = 0;
        wpad_channel_state(g_chan, &format, &dpd);
        fprintf(g_out, "S2 D ch=%u no record with the pointer: format %u, pointer command %u, sampling callback %08x\n",
                g_chan, format, dpd, wpad_sampling_callback(g_chan));
        probe_connect(cpu, false);
        wpad_set_raw(g_chan, NULL);
        return false;
    }
    u32 format = 0, dpd = 0;
    wpad_channel_state(g_chan, &format, &dpd);
    fprintf(g_out, "S2 D ch=%u pointer seen: format %u, pointer command %u, sampling callback %08x\n", g_chan, format,
            dpd, wpad_sampling_callback(g_chan));
    s2_point(cpu, "d1", S2_X0, 6u);
    s2_point(cpu, "d1", S2_X0 + S2_BIG_STEP, 8u);
    s2_point(cpu, "d1", S2_X0 + S2_BIG_STEP + S2_SMALL_STEP, 8u);
    s2_point(cpu, "d1", S2_X0, 8u);
    set_pos_param(cpu, 0.1, 0.5);
    fprintf(g_out, "S2 D ch=%u pos param (0.1, 0.5), no revise mode call\n", g_chan);
    s2_point(cpu, "d2", S2_X0, 20u);
    s2_point(cpu, "d2", S2_X0 + S2_BIG_STEP, 16u);
    s2_point(cpu, "d2", S2_X0 + S2_BIG_STEP + S2_SMALL_STEP, 16u);
    probe_connect(cpu, false);
    s2_begin(cpu, "case d: disconnected");
    wpad_set_raw(g_chan, NULL);
    return true;
}

/** Case (d), run at the return of the game's first KPADInit: channel 3 first, then 1, 2 and 0, until one is usable. */
static void s2_case_d(CPUState* cpu) {
    static const u32 order[] = {3u, 1u, 2u, 0u};
    bool done = false;
    for (u32 i = 0; i < 4u && !done; i++) {
        g_chan = order[i];
        done = s2_case_d_on(cpu);
    }
    g_chan = PROBE_CHANNEL;
    if (!done)
        fprintf(g_out, "S2 D no channel usable\n");
}

/** At the return of the game's first KPADInit: writes the values read and runs case (d), saving the registers. */
static void init_returned(CPUState* cpu, void* context) {
    (void)context;
    g_init_case_done = true;
    const u32 saved[8] = {cpu->gpr[3], cpu->gpr[4], cpu->gpr[5], cpu->gpr[6],
                          cpu->gpr[7], cpu->gpr[8], cpu->lr,     cpu->pc};
    g_in_probe = true;
    wpad_script_raw(PROBE_CHANNEL, &g_rest);
    g_rest.buttons = 0;
    fprintf(g_out, "# KPAD probe, case (d) at the return of KPADInit, retrace %" PRIu64 "\n", timers_retraces());
    s2_values();
    if (s2_all_read())
        s2_case_d(cpu);
    else
        fprintf(g_out, "S2 not every value came from the game's data; case (d) does not run\n");
    fflush(g_out);
    g_in_probe = false;
    for (u32 i = 0; i < 6u; i++)
        cpu->gpr[3u + i] = saved[i];
    cpu->lr = saved[6];
    cpu->pc = saved[7];
}

/**
 * Runs the stage-2 cases at the probe: the values read, then (a), (b) and (c), only when all nine values were read
 * (case (d) runs at the return of KPADInit).
 */
static void run_stage2_cases(CPUState* cpu) {
    s2_values();
    if (g_cases == CASES_VALUES)
        return;
    if (!s2_all_read()) {
        fprintf(g_out, "S2 not every value came from the game's data; no case runs\n");
        return;
    }
    if (!g_init_case_done)
        fprintf(g_out, "S2 D case (d) did not run at the return of KPADInit\n");
    s2_case_a(cpu);
    s2_case_b(cpu);
    s2_case_c(cpu);
    s2_begin(cpu, "end");
    wpad_set_raw(PROBE_CHANNEL, NULL);
}

void kpadprobe_report(void) {
    if (!g_tuning.loaded)
        return;
    printf("kpad tuning   : %u of %u from the game's data (read at %s)\n", g_tuning.from_game,
           (unsigned)KPAD_TUNE_COUNT, g_tuning_at_init ? "KPADInit" : "the probe");
    const u32 changed = kpad_tuning_changed(&g_tuning, read_guest, g_cpu, stdout);
    printf("kpad tuning   : %u changed since then\n", (unsigned)__builtin_popcount(changed));
}

/**
 * With THAWMERE_KPADPROBE_CASES=values or stage2: reads the tuning numbers if the game's KPADInit has not, and runs
 * run_stage2_cases. Otherwise runs the experiments in order, then sets the game's own revise mode and pos parameter
 * pair again, each only when the game set it (otherwise the probe's last value stays), and leaves the channel
 * connected with a Nunchuk, fed from the script again.
 */
static void run_cases(CPUState* cpu) {
    wpad_script_raw(PROBE_CHANNEL, &g_rest);
    g_rest.buttons = 0;
    fprintf(g_out, "# KPAD probe at retrace %" PRIu64 "; rest raw acc (%d %d %d); gravity unit 100 counts\n",
            timers_retraces(), g_rest.acc[0], g_rest.acc[1], g_rest.acc[2]);
    if (g_cases != CASES_STAGE1) {
        load_tuning(cpu);
        run_stage2_cases(cpu);
        return;
    }
    case_layout(cpu);
    case_baseline(cpu);
    case_acc_axes(cpu);
    case_pointer(cpu);
    case_smoothing(cpu);
    case_buttons(cpu);
    case_errors(cpu);
    case_copy_sizes(cpu);
    case_stick(cpu);
    case_classic(cpu);
    case_errors_lagged(cpu);
    case_roll(cpu);
    case_disconnect(cpu);
    case_reinit(cpu);
    restore_game_settings(cpu);
    wpad_set_raw(PROBE_CHANNEL, NULL);
    wpad_set_copy_sizes(0, 0);
}
