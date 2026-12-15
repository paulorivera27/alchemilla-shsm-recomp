// SPDX-License-Identifier: GPL-3.0-or-later
#include "kpad_hooks.h"

#include "events.h"
#include "hooks.h"
#include "timers.h"
#include "wpad.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KPAD_RESULT_DISCONNECTED 0xFFFFFFFFu
#define KPAD_DPD_BASIC 1u
#define KPAD_DPD_EXTENDED 3u
#define KPAD_RETRACE_NUM 1001ull
#define KPAD_RETRACE_DEN 60000ull
#define KPAD_PATH_MAX 4400u

typedef struct KpadName {
    const char* name;
    HookFn fn;
    u64 calls;
} KpadName;

static KpadCore g_core;
static bool g_active;
static bool g_log;
static bool g_stretch_set;
static CPUState* g_cpu;
static u32 g_connect_cb[KPAD_CHANNELS];
static u64 g_refused_buffers;
static u64 g_dpd_refused;
static u64 g_dpd_retried;
static u64 g_dpd_superseded;
static u32 g_request[KPAD_CHANNELS];
static bool g_retry[KPAD_CHANNELS];
static char g_verified_path[KPAD_PATH_MAX];
static char g_layout_path[KPAD_PATH_MAX];

static void init(CPUState* cpu);
static void read_records(CPUState* cpu);
static void set_connect_callback(CPUState* cpu);
static void set_pos_param(CPUState* cpu);
static void enable_aiming(CPUState* cpu);
static void set_revise(CPUState* cpu);

static KpadName g_names[] = {
    {"KPADInit", init, 0},
    {"KPADRead", read_records, 0},
    {"KPADSetConnectCallback", set_connect_callback, 0},
    {"KPADSetPosParam", set_pos_param, 0},
    {"KPADEnableAimingMode", enable_aiming, 0},
    {"KPADSetReviseMode", set_revise, 0},
};

#define NAME_COUNT (sizeof(g_names) / sizeof(g_names[0]))

static bool valid_channel(u32 channel) {
    return channel < KPAD_CHANNELS;
}

/** Returns host memory for the 4 bytes of guest memory at address (context: the CPU), or NULL. */
static const u8* read_guest(void* context, u32 address) {
    return guest_range((CPUState*)context, address, 4u);
}

/** Queues the KPAD connect callback of channel, when set, with (channel, result). */
static void post_connect(u32 channel, u32 result) {
    if (!valid_channel(channel) || !g_connect_cb[channel])
        return;
    const u32 args[2] = {channel, result};
    events_post(g_connect_cb[channel], args, 2);
}

/**
 * Asks native WPAD for the pointer command of device_type; the completion of the newest request of the channel sets
 * the data format. A refused request is retried with the channel's next sample.
 */
static void request_pointer(u32 channel, u32 device_type) {
    const u32 command = device_type == KPAD_DEV_CORE ? KPAD_DPD_EXTENDED : KPAD_DPD_BASIC;
    g_request[channel]++;
    const s32 result = wpad_kpad_control_dpd(channel, command, g_request[channel]);
    g_retry[channel] = result == WPAD_BUSY;
    if (result != 0)
        g_dpd_refused++;
}

/** Native WPAD's connect, disconnect or device type change of a channel. */
static void on_connection(u32 channel, bool connected, u32 device_type) {
    if (!valid_channel(channel))
        return;
    if (!connected) {
        g_request[channel]++;
        g_retry[channel] = false;
        kpad_core_disconnect(&g_core, channel);
        post_connect(channel, KPAD_RESULT_DISCONNECTED);
        return;
    }
    if (g_core.ch[channel].connected) {
        kpad_core_device_change(&g_core, channel, device_type);
    } else {
        kpad_core_connect(&g_core, channel, device_type);
        post_connect(channel, 0);
    }
    request_pointer(channel, device_type);
}

/** A sample of a connected channel goes into its queue. */
static void on_sample(u32 channel, const KpadHostSample* host, bool pointer_on) {
    if (valid_channel(channel) && g_retry[channel]) {
        g_dpd_retried++;
        request_pointer(channel, g_core.ch[channel].device_type);
    }
    kpad_core_push(&g_core, channel, host, pointer_on);
}

/** A pointer request completed: the newest one of the channel sets the data format; older ones are counted. */
static void on_pointer_done(u32 channel, u32 tag) {
    if (!valid_channel(channel))
        return;
    if (tag != g_request[channel]) {
        g_dpd_superseded++;
        return;
    }
    const u32 format = g_core.ch[channel].target_format;
    if (wpad_kpad_set_data_format(channel, format) == 0)
        kpad_core_format_set(&g_core, channel, format);
}

static const WpadKpadSink g_sink = {on_connection, on_sample, on_pointer_done};

/** Counts a call of the replaced function at index. */
static void count(u32 index) {
    g_names[index].calls++;
}

/** KPADInit(): the first call resets the channels and reads the tuning numbers; starts native WPAD. */
static void init(CPUState* cpu) {
    count(0);
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADInit()\n", timers_retraces());
    if (kpad_core_init(&g_core)) {
        KpadTuning tuning;
        kpad_tuning_load_files(&tuning, g_layout_path, g_verified_path, read_guest, cpu, stderr);
        kpad_core_set_tuning(&g_core, &tuning);
    }
    wpad_ensure_started(cpu);
    hook_return(cpu, 0);
}

/** KPADRead(channel, buffer, count): the records of the samples returned, newest first; returns how many. */
static void read_records(CPUState* cpu) {
    count(1);
    const u32 channel = hook_arg(cpu, 0);
    const u32 buffer = hook_arg(cpu, 1);
    const s32 wanted = (s32)hook_arg(cpu, 2);
    const u32 n = kpad_core_available(&g_core, channel, wanted);
    if (!n) {
        hook_return(cpu, 0);
        return;
    }
    u8* dst = buffer ? guest_range(cpu, buffer, n * KPAD_RECORD_SIZE) : NULL;
    if (!dst) {
        g_refused_buffers++;
        hook_return(cpu, 0);
        return;
    }
    KpadStatus records[KPAD_RING];
    const u32 got = kpad_core_read(&g_core, channel, records, wanted);
    for (u32 i = 0; i < got; i++) {
        kpad_encode_status(&records[i], dst + i * KPAD_RECORD_SIZE);
        if (g_log && (records[i].trigger || records[i].release))
            fprintf(stderr, "[kpad] r%" PRIu64 " KPADRead(%u) record %u of %u: trigger %04x release %04x\n",
                    timers_retraces(), channel, i, got, records[i].trigger, records[i].release);
    }
    hook_return(cpu, got);
}

/**
 * KPADSetConnectCallback(channel, function): stores it and returns the previous one. A connected channel's function is
 * queued with (channel, 0); for channel 0 the script controller connects then, which queues the same call.
 */
static void set_connect_callback(CPUState* cpu) {
    count(2);
    const u32 channel = hook_arg(cpu, 0);
    const u32 fn = hook_arg(cpu, 1);
    u32 previous = 0;
    if (valid_channel(channel)) {
        previous = g_connect_cb[channel];
        g_connect_cb[channel] = fn;
        if (fn && g_core.ch[channel].connected)
            post_connect(channel, 0);
        else if (fn && channel == 0)
            wpad_script_connect();
    }
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADSetConnectCallback(%u, %08x)\n", timers_retraces(), channel, fn);
    hook_return(cpu, previous);
}

/** KPADSetPosParam(channel, play radius, sensitivity): the pointer smoothing pair. */
static void set_pos_param(CPUState* cpu) {
    count(3);
    const u32 channel = hook_arg(cpu, 0);
    kpad_core_set_pos_param(&g_core, channel, (float)cpu->fpr[1], (float)cpu->fpr[2]);
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADSetPosParam(%u, %.9g, %.9g)\n", timers_retraces(), channel,
                cpu->fpr[1], cpu->fpr[2]);
    hook_return(cpu, 0);
}

/** KPADEnableAimingMode(channel): recorded only. */
static void enable_aiming(CPUState* cpu) {
    count(4);
    kpad_core_enable_aiming(&g_core, hook_arg(cpu, 0));
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADEnableAimingMode(%u)\n", timers_retraces(), hook_arg(cpu, 0));
    hook_return(cpu, 0);
}

/** KPADSetReviseMode(channel, mode): the response variant of the pointer smoothing. */
static void set_revise(CPUState* cpu) {
    count(5);
    kpad_core_set_revise(&g_core, hook_arg(cpu, 0), (s32)hook_arg(cpu, 1));
    if (g_log)
        fprintf(stderr, "[kpad] r%" PRIu64 " KPADSetReviseMode(%u, %d)\n", timers_retraces(), hook_arg(cpu, 0),
                (s32)hook_arg(cpu, 1));
    hook_return(cpu, 0);
}

bool kpad_native_requested(bool stage1) {
    const char* v = getenv("THAWMERE_KPAD_NATIVE");
    if (!v || !*v || strcmp(v, "0") == 0)
        return false;
    if (strcmp(v, "1") != 0) {
        fprintf(stderr, "THAWMERE_KPAD_NATIVE=%s is not 0 or 1; off\n", v);
        return false;
    }
    if (stage1) {
        fprintf(stderr,
                "THAWMERE_KPAD_NATIVE=1 and THAWMERE_WPAD_STAGE1=1 are both set; the measuring build is used\n");
        return false;
    }
    return true;
}

/** Returns the samples of one retrace at native WPAD's sampling rate, rounded up. */
static u32 retrace_samples(void) {
    const u64 period = wpad_sample_period();
    const u64 num = TIMERS_TIMEBASE_HZ * KPAD_RETRACE_NUM;
    const u64 den = KPAD_RETRACE_DEN * period;
    return den ? (u32)((num + den - 1u) / den) : 1u;
}

bool kpad_hooks_init(CPUState* cpu, const SymMap* map, const char* verified_path, const char* layout_path) {
    g_active = false;
    SymMap verified;
    memset(&verified, 0, sizeof(verified));
    if (!verified_path || !sym_map_load(&verified, verified_path))
        memset(&verified, 0, sizeof(verified));
    bool ok = true;
    for (size_t i = 0; i < NAME_COUNT && ok; i++) {
        const u32 address = sym_map_address_of(map, g_names[i].name);
        const u32 checked = sym_map_address_of(&verified, g_names[i].name);
        if (!checked || checked != address) {
            fprintf(stderr, "[kpad] %s is not in the verified map; native KPAD off\n", g_names[i].name);
            ok = false;
        } else if (hooks_has_handler(address)) {
            fprintf(stderr, "[kpad] %s is already hooked; native KPAD off\n", g_names[i].name);
            ok = false;
        }
    }
    sym_map_free(&verified);
    if (!ok)
        return false;
    for (size_t i = 0; i < NAME_COUNT; i++) {
        g_names[i].calls = 0;
        if (!hooks_register(map, g_names[i].name, g_names[i].fn)) {
            fprintf(stderr, "[kpad] %s could not be hooked after the checks passed\n", g_names[i].name);
            return false;
        }
    }
    g_cpu = cpu;
    snprintf(g_verified_path, sizeof(g_verified_path), "%s", verified_path ? verified_path : "");
    snprintf(g_layout_path, sizeof(g_layout_path), "%s", layout_path ? layout_path : "");
    memset(g_connect_cb, 0, sizeof(g_connect_cb));
    g_refused_buffers = 0;
    g_dpd_refused = 0;
    g_dpd_retried = 0;
    g_dpd_superseded = 0;
    memset(g_request, 0, sizeof(g_request));
    memset(g_retry, 0, sizeof(g_retry));
    kpad_core_reset(&g_core, retrace_samples());
    g_stretch_set = false;
    const char* log = getenv("THAWMERE_KPAD_LOG");
    g_log = log && strcmp(log, "1") == 0;
    if (log && *log && !g_log && strcmp(log, "0") != 0)
        fprintf(stderr, "THAWMERE_KPAD_LOG=%s is not 0 or 1; off\n", log);
    wpad_set_kpad_sink(&g_sink);
    g_active = true;
    return true;
}

bool kpad_hooks_active(void) {
    return g_active;
}

const KpadCore* kpad_hooks_core(void) {
    return &g_core;
}

void kpad_hooks_requests(u64* refused, u64* retried, u64* superseded) {
    *refused = g_dpd_refused;
    *retried = g_dpd_retried;
    *superseded = g_dpd_superseded;
}

void kpad_hooks_set_stretch(u32 samples) {
    g_core.stretch_samples = samples;
    g_stretch_set = true;
}

void kpad_hooks_report(void) {
    if (!g_active)
        return;
    const KpadTuning* t = &g_core.tuning;
    printf("kpad          : native, %s, format stretch %u samples (%s), %" PRIu64 " refused buffers, %" PRIu64
           " pointer requests refused (%" PRIu64 " retried), %" PRIu64 " superseded completions\n",
           g_core.initialised ? "initialised" : "never initialised", g_core.stretch_samples,
           g_stretch_set ? "set" : "one retrace", g_refused_buffers, g_dpd_refused, g_dpd_retried, g_dpd_superseded);
    if (t->loaded) {
        for (u32 i = 0; i < KPAD_TUNE_COUNT; i++)
            if (t->reason[i] != KPAD_TUNE_OK)
                printf("kpad tuning   : %s uses the generic value: %s\n", kpad_tuning_label_name(i),
                       kpad_tuning_reason_text(t->reason[i]));
        printf("kpad tuning   : %u of %u from the game's data (read at KPADInit)\n", t->from_game,
               (unsigned)KPAD_TUNE_COUNT);
        const u32 changed = kpad_tuning_changed(t, read_guest, g_cpu, stdout);
        printf("kpad tuning   : %u changed since then\n", (unsigned)__builtin_popcount(changed));
    } else {
        printf("kpad tuning   : not read (KPADInit never called); generic values\n");
    }
    for (u32 ch = 0; ch < KPAD_CHANNELS; ch++) {
        const KpadChannel* c = &g_core.ch[ch];
        if (!c->samples && !c->connected && !c->reads)
            continue;
        printf("kpad ch%u      : %s, device type %u, format %u, revise mode %d, aiming %s, %" PRIu64
               " samples queued, %" PRIu64 " reads, %" PRIu64 " records, %" PRIu64 " format records, %" PRIu64
               " discarded, %" PRIu64 " reads with a press, %" PRIu64 " pointer-valid records\n",
               ch, c->connected ? "connected" : "disconnected", c->device_type, c->format, c->revise,
               c->aiming ? "on" : "off", c->samples, c->reads, c->records, c->format_records, c->discarded, c->presses,
               c->pointer_records);
    }
    printf("kpad revise   : other mode values (treated as 0):");
    for (u32 i = 0; i < g_core.revise_value_count; i++)
        printf(" %d (%" PRIu64 " calls)", g_core.revise_values[i], g_core.revise_counts[i]);
    if (g_core.revise_other)
        printf(" more values (%" PRIu64 " calls)", g_core.revise_other);
    if (!g_core.revise_value_count && !g_core.revise_other)
        printf(" none");
    printf("\n");
    printf("kpad calls    :");
    for (size_t i = 0; i < NAME_COUNT; i++)
        printf(" %s %" PRIu64, g_names[i].name, g_names[i].calls);
    printf("\n");
}
