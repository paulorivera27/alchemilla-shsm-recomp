// SPDX-License-Identifier: GPL-3.0-or-later
#include "wpad.h"

#include "events.h"
#include "hooks.h"
#include "speaker.h"
#include "timers.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WPAD_SCRIPT_CHANNEL 0u
#define WPAD_RATE_DEFAULT 100u
#define WPAD_RATE_MIN 60u
#define WPAD_RATE_MAX 400u
#define WPAD_FORMAT_MAX 8u
#define WPAD_GRAVITY_UNIT 100
#define WPAD_STATUS_IDLE 0u
#define WPAD_STATUS_RUNNING_DEFAULT 3u
#define WPAD_REPLIES_MAX 64u
#define WPAD_LOG_PER_NAME 64u
#define WPAD_INFO_SIZE 0x18u
#define WPAD_BATTERY_FULL 4u
#define WPAD_RADIO_GOOD 100u
#define WPAD_DPD_SENSITIVITY 2u
#define WPAD_SENSOR_BAR_BELOW 0u
#define WPAD_SPEAKER_VOLUME 89u
#define WPAD_STREAM_MAX 20u
#define WPAD_SPEAKER_RATE 6000u
#define WPAD_STREAM_BURST 4u
#define WPAD_RESULT_DISCONNECTED 0xFFFFFFFFu
#define WPAD_NO_CHANNEL WPAD_CHANNELS
#define WPAD_SYNC_FINISHED 1u
#define WPAD_SYNC_FOUND_NONE 0u
#define WPAD_NUMBER_DIGITS_MAX 9u
#define WPAD_REST_LIMIT 512u
#define WPAD_GAIN_DEFAULT 100u
#define WPAD_GAIN_MAX 200u

/** What a request does when it completes at the next retrace. */
typedef enum ReplyKind { REPLY_PLAIN, REPLY_DPD, REPLY_SPEAKER } ReplyKind;

typedef struct Reply {
    ReplyKind kind;
    u32 channel;
    u32 value;
    u32 fn;
    u32 args[2];
    bool notify;
    u32 tag;
} Reply;

typedef struct Channel {
    bool connected;
    u32 device_type;
    u32 format;
    u32 dpd_command;
    bool speaker_on;
    bool speaker_pending;
    bool motor;
    u32 sampling_cb;
    u32 connect_cb;
    u32 extension_cb;
    WpadRaw script_raw;
    WpadRaw override;
    bool overridden;
    KpadHostSample host_override;
    bool host_overridden;
    u8 sample[WPAD_RAW_MAX];
    u32 sample_format;
    u32 sample_device;
    s8 sample_error;
    u64 stream_credit;
    u64 connected_samples;
    u64 samples;
    u64 reads;
    u64 presses;
    u64 motor_samples;
    u64 pointer_samples;
    u64 packets_accepted;
    u64 packets_refused;
    u64 speaker_commands;
    u64 callbacks_cancelled;
    u16 last_buttons;
    u16 last_classic;
    bool waiting_press;
} Channel;

/** What the live evidence lines last said about a channel. */
typedef struct Logged {
    bool seen;
    bool connected;
    u32 device_type;
    char profile[HOST_NAME_MAX];
} Logged;

typedef struct NameCount {
    const char* name;
    u64 calls;
} NameCount;

static Channel g_ch[WPAD_CHANNELS];
static WpadMode g_mode;
static const WpadKpadSink* g_sink;
static bool g_active;
static bool g_started;
static bool g_motor_enabled;
static u32 g_sync_cb;
static u32 g_alloc;
static u32 g_free;
static u32 g_volume;
static u32 g_rate;
static u32 g_status_running;
static u32 g_script_device;
static bool g_log;
static HostInput g_input;
static Logged g_logged[WPAD_CHANNELS];
static Speaker g_speaker;
static bool g_speaker_tap;
static u64 g_encoder_logged;
static bool g_script_valid;
static bool g_script_connected;
static bool g_script_wanted;
static bool g_script_attach;
static u64 g_script_connect_retrace;
static Reply g_replies[WPAD_REPLIES_MAX];
static u32 g_reply_count;
static u32 g_copy_size;
static u32 g_error_copy_size;
static u64 g_refused_pointers;
static u64 g_blc_calls;
static u64 g_wbc_calls[6];
static u64 g_reply_overflow;
static u64 g_sampling_lost;
static u64 g_reply_callbacks_lost;
static u64 g_sync_starts;
static NameCount g_counts[64];
static u32 g_count_n;

static const char* const g_wbc_names[6] = {"WBCSetupCalibration", "WBCGetCalibrationStatus",
                                           "WBCGetBatteryLevel",  "WBCRead",
                                           "WBCSetZEROPoint",     "WBCGetTGCWeight"};

/** Returns the call counter of name, adding it when new. */
static NameCount* counter(const char* name) {
    for (u32 i = 0; i < g_count_n; i++)
        if (g_counts[i].name == name)
            return &g_counts[i];
    if (g_count_n == sizeof(g_counts) / sizeof(g_counts[0]))
        return NULL;
    g_counts[g_count_n].name = name;
    g_counts[g_count_n].calls = 0;
    return &g_counts[g_count_n++];
}

/** Counts a call and, with THAWMERE_WPAD_LOG=1, prints its first calls with arguments and result. */
static void note(const char* name, u32 argc, u32 a0, u32 a1, u32 a2, s64 result) {
    NameCount* c = counter(name);
    const u64 n = c ? ++c->calls : 0;
    if (!g_log || n > WPAD_LOG_PER_NAME)
        return;
    fprintf(stderr, "[wpad] r%" PRIu64 " %s(", timers_retraces(), name);
    const u32 args[3] = {a0, a1, a2};
    for (u32 i = 0; i < argc && i < 3u; i++)
        fprintf(stderr, i ? ", %08x" : "%08x", args[i]);
    fprintf(stderr, ") = %" PRId64 "\n", result);
}

static bool valid_channel(u32 channel) {
    return channel < WPAD_CHANNELS;
}

/** Returns the event owner of channel's sampling and request callbacks. */
static u32 channel_owner(u32 channel) {
    return EVENTS_OWNER_WPAD(channel);
}

/** Returns the public record size of a data format. */
static u32 format_size(u32 format) {
    if (format >= 6u && format <= 8u)
        return WPAD_CLASSIC_SIZE;
    if (format >= 3u && format <= 5u)
        return WPAD_NUNCHUK_SIZE;
    return WPAD_CORE_SIZE;
}

static void put16(u8* p, u16 v) {
    p[0] = (u8)(v >> 8);
    p[1] = (u8)v;
}

u32 wpad_encode(const WpadRaw* raw, u32 device_type, u32 format, u8* out) {
    memset(out, 0, WPAD_RAW_MAX);
    put16(out + 0x00, raw->buttons);
    for (u32 i = 0; i < 3u; i++)
        put16(out + 0x02 + i * 2u, (u16)raw->acc[i]);
    for (u32 i = 0; i < WPAD_OBJECTS; i++) {
        u8* o = out + 0x08 + i * 8u;
        put16(o + 0, (u16)raw->objects[i].x);
        put16(o + 2, (u16)raw->objects[i].y);
        put16(o + 4, raw->objects[i].size);
        o[6] = raw->objects[i].id;
    }
    out[0x28] = (u8)device_type;
    out[0x29] = (u8)raw->error;
    const u32 size = format_size(format);
    if (size == WPAD_NUNCHUK_SIZE) {
        for (u32 i = 0; i < 3u; i++)
            put16(out + 0x2A + i * 2u, (u16)raw->ext_acc[i]);
        out[0x30] = (u8)raw->stick[0];
        out[0x31] = (u8)raw->stick[1];
    } else if (size == WPAD_CLASSIC_SIZE) {
        put16(out + 0x2A, raw->classic_buttons);
        put16(out + 0x2C, (u16)raw->classic_left[0]);
        put16(out + 0x2E, (u16)raw->classic_left[1]);
        put16(out + 0x30, (u16)raw->classic_right[0]);
        put16(out + 0x32, (u16)raw->classic_right[1]);
        out[0x34] = raw->classic_trigger[0];
        out[0x35] = raw->classic_trigger[1];
    }
    return size;
}

/** Queues a guest callback with (channel, result), when fn is set. */
static void post2(u32 fn, u32 channel, u32 result) {
    if (!fn)
        return;
    const u32 args[2] = {channel, result};
    events_post(fn, args, 2);
}

/** Returns true when one more request fits in the queue; counts a lost request otherwise. */
static bool reply_room(void) {
    if (g_reply_count < WPAD_REPLIES_MAX)
        return true;
    g_reply_overflow++;
    return false;
}

/**
 * Queues a request of channel that completes at the next retrace and then calls fn, when set, with (channel, 0).
 * Returns false, queueing nothing, when the queue is full.
 */
static bool add_reply(ReplyKind kind, u32 channel, u32 value, u32 fn) {
    if (!reply_room())
        return false;
    g_replies[g_reply_count++] = (Reply){kind, channel, value, fn, {channel, 0}, false, 0};
    return true;
}

/**
 * Queues a request bound to no channel (a disconnect never drops it) that completes at the next retrace and then
 * calls fn, when set, with (a0, a1). Returns false, queueing nothing, when the queue is full.
 */
static bool add_global_reply(u32 fn, u32 a0, u32 a1) {
    if (!reply_room())
        return false;
    g_replies[g_reply_count++] = (Reply){REPLY_PLAIN, WPAD_NO_CHANNEL, 0, fn, {a0, a1}, false, 0};
    return true;
}

/** Applies what a completed request changes; returns false when the callback is not to be called. */
static bool complete(const Reply* r) {
    if (!valid_channel(r->channel))
        return true;
    Channel* c = &g_ch[r->channel];
    switch (r->kind) {
    case REPLY_DPD:
        if (!c->connected)
            return false;
        c->dpd_command = r->value;
        if (r->notify && g_sink && g_sink->pointer_done)
            g_sink->pointer_done(r->channel, r->tag);
        return true;
    case REPLY_SPEAKER:
        c->speaker_pending = false;
        return c->connected;
    case REPLY_PLAIN:
        return true;
    }
    return true;
}

/**
 * Queues the callback of a completed request: a channel's callback is marked with the channel's event owner, so that
 * a disconnect removes it before it runs; one the full event queue refuses is counted as lost.
 */
static void post_reply(const Reply* r) {
    if (!r->fn)
        return;
    if (valid_channel(r->channel)) {
        if (!events_post_owned(r->fn, r->args, 2, channel_owner(r->channel)))
            g_reply_callbacks_lost++;
    } else
        events_post(r->fn, r->args, 2);
}

void wpad_retrace(u64 retrace) {
    (void)retrace;
    const u32 n = g_reply_count;
    g_reply_count = 0;
    for (u32 i = 0; i < n; i++)
        if (complete(&g_replies[i]))
            post_reply(&g_replies[i]);
}

bool wpad_take_reply(u32* fn, u32* args, u32* argc) {
    while (g_reply_count) {
        const Reply r = g_replies[0];
        memmove(&g_replies[0], &g_replies[1], sizeof(g_replies[0]) * (g_reply_count - 1u));
        g_reply_count--;
        if (complete(&r) && r.fn) {
            *fn = r.fn;
            args[0] = r.args[0];
            args[1] = r.args[1];
            *argc = 2;
            return true;
        }
    }
    return false;
}

/** Drops the queued requests of channel without completing them; requests bound to no channel stay. */
static void drop_replies(u32 channel) {
    u32 kept = 0;
    for (u32 i = 0; i < g_reply_count; i++)
        if (g_replies[i].channel != channel)
            g_replies[kept++] = g_replies[i];
    g_reply_count = kept;
}

void wpad_force_connected(u32 channel, bool connected, u32 device_type) {
    if (!valid_channel(channel))
        return;
    Channel* c = &g_ch[channel];
    if (connected) {
        c->connected = true;
        c->device_type = device_type;
        c->waiting_press = false;
        return;
    }
    c->connected = false;
    c->dpd_command = 0;
    c->speaker_on = false;
    c->speaker_pending = false;
    c->motor = false;
    speaker_disconnect(&g_speaker, channel);
    drop_replies(channel);
    c->callbacks_cancelled += events_cancel_owned(channel_owner(channel));
}

/**
 * Writes the live evidence line of a channel to stderr when its connection, device type or profile changed: the
 * profile is "script", the active profile of the live devices or "none". Nothing before the first connection.
 */
static void log_channel(u32 channel) {
    const Channel* c = &g_ch[channel];
    Logged* logged = &g_logged[channel];
    const char* name =
        g_script_valid && channel == WPAD_SCRIPT_CHANNEL ? "script" : host_input_active_name(&g_input, channel);
    if (!name)
        name = "none";
    const u32 type = c->connected ? c->device_type : logged->device_type;
    if (!logged->seen && !c->connected)
        return;
    if (logged->seen && logged->connected == c->connected && logged->device_type == type &&
        strcmp(logged->profile, name) == 0)
        return;
    logged->seen = true;
    logged->connected = c->connected;
    logged->device_type = type;
    snprintf(logged->profile, sizeof(logged->profile), "%s", name);
    fprintf(stderr, "[input] r%" PRIu64 " ch%u %s, profile %s, device type %u\n", timers_retraces(), channel,
            c->connected ? "connected" : "disconnected", name, type);
}

void wpad_set_connected(u32 channel, bool connected, u32 device_type) {
    if (!valid_channel(channel))
        return;
    Channel* c = &g_ch[channel];
    if (connected && c->connected) {
        if (c->device_type != device_type) {
            c->device_type = device_type;
            post2(c->extension_cb, channel, device_type);
            if (g_sink && g_sink->connection)
                g_sink->connection(channel, true, device_type);
            log_channel(channel);
        }
        return;
    }
    if (connected == c->connected)
        return;
    wpad_force_connected(channel, connected, device_type);
    post2(c->connect_cb, channel, connected ? 0u : WPAD_RESULT_DISCONNECTED);
    if (g_sink && g_sink->connection)
        g_sink->connection(channel, connected, device_type);
    log_channel(channel);
}

void wpad_set_kpad_sink(const WpadKpadSink* sink) {
    g_sink = sink;
}

void wpad_set_host(u32 channel, const KpadHostSample* host) {
    if (!valid_channel(channel))
        return;
    g_ch[channel].host_overridden = host != NULL;
    if (host)
        g_ch[channel].host_override = *host;
}

s32 wpad_kpad_control_dpd(u32 channel, u32 command, u32 tag) {
    if (!valid_channel(channel) || !g_ch[channel].connected)
        return WPAD_NO_CONTROLLER;
    if (!add_reply(REPLY_DPD, channel, command, 0))
        return WPAD_BUSY;
    g_replies[g_reply_count - 1u].notify = true;
    g_replies[g_reply_count - 1u].tag = tag;
    return WPAD_OK;
}

s32 wpad_kpad_set_data_format(u32 channel, u32 format) {
    if (!valid_channel(channel) || !g_ch[channel].connected)
        return WPAD_NO_CONTROLLER;
    if (format > WPAD_FORMAT_MAX)
        return WPAD_INVALID;
    g_ch[channel].format = format;
    return WPAD_OK;
}

u32 wpad_sampling_callback(u32 channel) {
    return valid_channel(channel) ? g_ch[channel].sampling_cb : 0;
}

u32 wpad_connect_callback(u32 channel) {
    return valid_channel(channel) ? g_ch[channel].connect_cb : 0;
}

u32 wpad_extension_callback(u32 channel) {
    return valid_channel(channel) ? g_ch[channel].extension_cb : 0;
}

void wpad_set_raw(u32 channel, const WpadRaw* raw) {
    if (!valid_channel(channel))
        return;
    g_ch[channel].overridden = raw != NULL;
    if (raw)
        g_ch[channel].override = *raw;
}

void wpad_script_raw(u32 channel, WpadRaw* out) {
    memset(out, 0, sizeof(*out));
    if (valid_channel(channel))
        *out = g_ch[channel].script_raw;
}

void wpad_channel_state(u32 channel, u32* format, u32* dpd_command) {
    *format = valid_channel(channel) ? g_ch[channel].format : 0;
    *dpd_command = valid_channel(channel) ? g_ch[channel].dpd_command : 0;
}

void wpad_set_copy_sizes(u32 size, u32 error_size) {
    g_copy_size = size;
    g_error_copy_size = error_size;
}

void wpad_store_sample(u32 channel) {
    if (!valid_channel(channel))
        return;
    Channel* c = &g_ch[channel];
    const WpadRaw* raw = c->overridden ? &c->override : &c->script_raw;
    wpad_encode(raw, c->device_type, c->format, c->sample);
    c->sample_format = c->format;
    c->sample_device = c->device_type;
    c->sample_error = raw->error;
    c->samples++;
    if (c->dpd_command)
        for (u32 i = 0; i < WPAD_OBJECTS; i++)
            if (raw->objects[i].size) {
                c->pointer_samples++;
                break;
            }
    if (c->motor)
        c->motor_samples++;
}

/** Returns the device type the script presents now: its extension items, else THAWMERE_WPAD_DEVICE. */
static u32 script_device(void) {
    return host_script_device(&g_input.script, timers_retraces(), g_script_device);
}

/**
 * Moves the script controller to the current retrace: its buttons, a reconnect on a press after a disconnect, an
 * extension change when an extension item of the script takes effect, and taking over channel 0 after a loaded state.
 */
static void script_step(void) {
    if (!g_script_valid || !g_script_connected)
        return;
    Channel* c = &g_ch[WPAD_SCRIPT_CHANNEL];
    const u16 buttons = (u16)pad_script_buttons(&g_input.script.pad, timers_retraces());
    const u16 pressed = (u16)(buttons & ~c->last_buttons);
    if (pressed)
        c->presses++;
    if (g_log && buttons != c->last_buttons)
        fprintf(stderr, "[wpad] r%" PRIu64 " script buttons %04x\n", timers_retraces(), buttons);
    c->last_buttons = buttons;
    c->script_raw.buttons = buttons;
    if (g_script_attach) {
        g_script_attach = false;
        wpad_set_connected(WPAD_SCRIPT_CHANNEL, true, script_device());
        return;
    }
    if (!c->connected && c->waiting_press && pressed)
        wpad_set_connected(WPAD_SCRIPT_CHANNEL, true, script_device());
    else if (c->connected && g_input.script.item_count && c->device_type != script_device())
        wpad_set_connected(WPAD_SCRIPT_CHANNEL, true, script_device());
}

/**
 * Makes each channel no script drives follow the live devices (window mode, native KPAD only): it connects when a
 * device presents a controller on it (after WPADDisconnect only at a press of a button bound to it, the Classic
 * Controller's included), disconnects when none does, and changes its device type with the active profile. With
 * THAWMERE_WPAD_LOG=1 each change of the live buttons is written to stderr.
 */
static void follow_live_devices(void) {
    if (!g_input.live || g_mode != WPAD_MODE_NATIVE_KPAD)
        return;
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        if (g_script_valid && ch == WPAD_SCRIPT_CHANNEL)
            continue;
        Channel* c = &g_ch[ch];
        u32 type = 0;
        const bool present = host_input_presence(&g_input, ch, &type);
        u16 buttons = 0, classic = 0;
        host_input_buttons_now(&g_input, ch, &buttons, &classic);
        const bool pressed = (buttons & ~c->last_buttons) || (classic & ~c->last_classic);
        if (g_log && (buttons != c->last_buttons || classic != c->last_classic))
            fprintf(stderr, "[input] r%" PRIu64 " ch%u buttons %04x, classic %04x\n", timers_retraces(), ch, buttons,
                    classic);
        c->last_buttons = buttons;
        c->last_classic = classic;
        if (pressed)
            c->presses++;
        if (!present) {
            if (c->connected)
                wpad_set_connected(ch, false, c->device_type);
        } else if (!c->connected) {
            if (!c->waiting_press || pressed)
                wpad_set_connected(ch, true, type);
        } else if (c->device_type != type) {
            wpad_set_connected(ch, true, type);
        }
        log_channel(ch);
    }
}

u64 wpad_sample_period(void) {
    return TIMERS_TIMEBASE_HZ / (g_rate ? g_rate : WPAD_RATE_DEFAULT);
}

/**
 * Fills host with the host state of channel's sample: the override; else for the script's channel the script
 * controller (at rest with its buttons, changed by the script's optional items); else the live devices.
 */
static void host_state(u32 channel, KpadHostSample* host) {
    const Channel* c = &g_ch[channel];
    if (c->host_overridden)
        *host = c->host_override;
    else if (g_script_valid && channel == WPAD_SCRIPT_CHANNEL)
        host_input_script_sample(&g_input, timers_retraces(), c->script_raw.buttons, host);
    else
        host_input_sample(&g_input, channel, host);
    host->device_type = c->device_type;
}

u64 wpad_sample_tick(CPUState* cpu) {
    (void)cpu;
    host_input_advance(&g_input, 1.0f / (float)(g_rate ? g_rate : WPAD_RATE_DEFAULT));
    host_input_log_fallback(&g_input, stderr);
    script_step();
    follow_live_devices();
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        Channel* c = &g_ch[ch];
        host_input_set_motor(&g_input, ch, c->connected && c->motor && !(g_script_valid && ch == WPAD_SCRIPT_CHANNEL));
        if (!c->connected)
            continue;
        c->connected_samples++;
        wpad_store_sample(ch);
        if (g_sink && g_sink->sample) {
            KpadHostSample host;
            host_state(ch, &host);
            g_sink->sample(ch, &host, c->dpd_command != 0);
        }
        if (c->sampling_cb) {
            const u32 args[1] = {ch};
            if (!events_post_owned(c->sampling_cb, args, 1, channel_owner(ch)))
                g_sampling_lost++;
        }
    }
    return wpad_sample_period();
}

/**
 * Returns the host pointer of size bytes of guest memory at address; NULL, counted as a refused guest pointer, when
 * address is 0 or the range is not mapped.
 */
static u8* guest_out(CPUState* cpu, u32 address, u32 size) {
    u8* p = address ? guest_range(cpu, address, size) : NULL;
    if (!p)
        g_refused_pointers++;
    return p;
}

/** WPADRegisterAllocator(alloc, free): records both; never calls them. */
static void register_allocator(CPUState* cpu) {
    g_alloc = hook_arg(cpu, 0);
    g_free = hook_arg(cpu, 1);
    note("WPADRegisterAllocator", 2, g_alloc, g_free, 0, 0);
    hook_return(cpu, 0);
}

void wpad_ensure_started(CPUState* cpu) {
    if (g_started)
        return;
    g_started = true;
    timers_set_input_observer(wpad_retrace);
    timers_clock_start(cpu, wpad_sample_period(), wpad_sample_tick);
}

/** WPADInit(): marks the library started and starts the sampling clock; starts no guest work. */
static void init(CPUState* cpu) {
    wpad_ensure_started(cpu);
    note("WPADInit", 0, 0, 0, 0, 0);
    hook_return(cpu, 0);
}

/** WPADGetStatus(): the running status after WPADInit, the idle one before. */
static void get_status(CPUState* cpu) {
    const u32 status = g_started ? g_status_running : WPAD_STATUS_IDLE;
    note("WPADGetStatus", 0, 0, 0, 0, status);
    hook_return(cpu, status);
}

/** WPADProbe(channel, type out): -1 when not connected, else 0 with the device type written when the pointer is set. */
static void probe(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 out = hook_arg(cpu, 1);
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected) {
        result = WPAD_OK;
        if (out && guest_out(cpu, out, 4))
            mem_write32(cpu, out, g_ch[channel].device_type);
    }
    note("WPADProbe", 2, channel, out, 0, result);
    hook_return(cpu, (u32)result);
}

/**
 * Stores a per-channel callback, returning the previous one; a connect callback is told of a live connection. A
 * channel outside 0..3 stores nothing and returns -1.
 */
static void set_callback(CPUState* cpu, const char* name, int which) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 fn = hook_arg(cpu, 1);
    u32 previous = (u32)WPAD_NO_CONTROLLER;
    if (valid_channel(channel)) {
        Channel* c = &g_ch[channel];
        u32* slot = which == 0 ? &c->sampling_cb : which == 1 ? &c->connect_cb : &c->extension_cb;
        previous = *slot;
        *slot = fn;
        if (which == 1 && fn && c->connected)
            post2(fn, channel, 0);
    }
    note(name, 2, channel, fn, 0, previous);
    hook_return(cpu, previous);
}

static void set_sampling_callback(CPUState* cpu) {
    set_callback(cpu, "WPADSetSamplingCallback", 0);
}

static void set_connect_callback(CPUState* cpu) {
    set_callback(cpu, "WPADSetConnectCallback", 1);
}

static void set_extension_callback(CPUState* cpu) {
    set_callback(cpu, "WPADSetExtensionCallback", 2);
}

/** WPADSetCallbackByKPAD(flag): accepted; the flag has no effect. */
static void set_callback_by_kpad(CPUState* cpu) {
    note("WPADSetCallbackByKPAD", 1, hook_arg(cpu, 0), 0, 0, 0);
    hook_return(cpu, 0);
}

/** WPADGetDataFormat(channel): the stored format, also while not connected; -1 for a channel outside 0..3. */
static void get_data_format(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 format = valid_channel(channel) ? g_ch[channel].format : (u32)WPAD_NO_CONTROLLER;
    note("WPADGetDataFormat", 1, channel, 0, 0, format);
    hook_return(cpu, format);
}

/** WPADSetDataFormat(channel, format): 0..8 accepted; -4 otherwise; -1 when not connected. */
static void set_data_format(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 format = hook_arg(cpu, 1);
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected) {
        result = format <= WPAD_FORMAT_MAX ? WPAD_OK : WPAD_INVALID;
        if (result == WPAD_OK)
            g_ch[channel].format = format;
    }
    note("WPADSetDataFormat", 2, channel, format, 0, result);
    hook_return(cpu, (u32)result);
}

/**
 * WPADGetAccGravityUnit(channel, kind, out): counts per g on each axis, the same for the Remote and extensions;
 * nothing for a channel outside 0..3.
 */
static void get_acc_gravity_unit(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 kind = hook_arg(cpu, 1);
    const u32 out = hook_arg(cpu, 2);
    if (valid_channel(channel) && guest_out(cpu, out, 6))
        for (u32 i = 0; i < 3u; i++)
            mem_write16(cpu, out + i * 2u, (u16)WPAD_GRAVITY_UNIT);
    note("WPADGetAccGravityUnit", 3, channel, kind, out, 0);
    hook_return(cpu, 0);
}

/** WPADRead(channel, out): copies the latest raw sample, as many bytes as the data format's record holds. */
static void read_sample(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 out = hook_arg(cpu, 1);
    if (valid_channel(channel)) {
        Channel* c = &g_ch[channel];
        const u32 cap = format_size(c->sample_format);
        u32 size = g_copy_size ? g_copy_size : cap;
        if (c->sample_error)
            size = g_error_copy_size ? g_error_copy_size : WPAD_CORE_SIZE;
        if (size > cap)
            size = cap;
        u8* dst = guest_out(cpu, out, size);
        if (dst)
            memcpy(dst, c->sample, size);
        c->reads++;
    }
    note("WPADRead", 2, channel, out, 0, 0);
    hook_return(cpu, 0);
}

/** A getter of a console setting that takes no arguments and returns a byte. */
static void return_setting(CPUState* cpu, const char* name, u32 value) {
    note(name, 0, 0, 0, 0, value);
    hook_return(cpu, value);
}

static void get_dpd_sensitivity(CPUState* cpu) {
    return_setting(cpu, "WPADGetDpdSensitivity", WPAD_DPD_SENSITIVITY);
}

static void get_sensor_bar_position(CPUState* cpu) {
    return_setting(cpu, "WPADGetSensorBarPosition", WPAD_SENSOR_BAR_BELOW);
}

static void get_speaker_volume(CPUState* cpu) {
    return_setting(cpu, "WPADGetSpeakerVolume", g_volume);
}

/** WPADSetSpeakerVolume(volume): kept for this run. */
static void set_speaker_volume(CPUState* cpu) {
    g_volume = hook_arg(cpu, 0) & 0xFFu;
    speaker_set_volume(&g_speaker, g_volume);
    note("WPADSetSpeakerVolume", 1, hook_arg(cpu, 0), 0, 0, 0);
    hook_return(cpu, 0);
}

/** WPADIsDpdEnabled(channel): true while a non-zero pointer command is in effect; false for a channel outside 0..3. */
static void is_dpd_enabled(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 on = valid_channel(channel) && g_ch[channel].dpd_command ? 1u : 0u;
    note("WPADIsDpdEnabled", 1, channel, 0, 0, on);
    hook_return(cpu, on);
}

/** The project's pointer-command getter: the command in effect, 0 when off or not connected. */
static void get_dpd_command(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 command = valid_channel(channel) ? g_ch[channel].dpd_command & 0xFFu : 0u;
    note("wpad_get_dpd_command", 1, channel, 0, 0, command);
    hook_return(cpu, command);
}

/**
 * WPADControlDpd(channel, command, callback): the command takes effect and the callback runs one retrace later; busy,
 * changing nothing, when the request queue is full.
 */
static void control_dpd(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 command = hook_arg(cpu, 1);
    const u32 fn = hook_arg(cpu, 2);
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected)
        result = add_reply(REPLY_DPD, channel, command, fn) ? WPAD_OK : WPAD_BUSY;
    note("WPADControlDpd", 3, channel, command, fn, result);
    hook_return(cpu, (u32)result);
}

/**
 * WPADControlBLC(channel, command, callback): counted; changes nothing; the callback runs one retrace later; busy
 * when the request queue is full.
 */
static void control_blc(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 fn = hook_arg(cpu, 2);
    g_blc_calls++;
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected)
        result = add_reply(REPLY_PLAIN, channel, 0, fn) ? WPAD_OK : WPAD_BUSY;
    note("WPADControlBLC", 3, channel, hook_arg(cpu, 1), fn, result);
    hook_return(cpu, (u32)result);
}

/** WPADSetAutoSleepTime(minutes): accepted; no controller ever sleeps. */
static void set_auto_sleep_time(CPUState* cpu) {
    note("WPADSetAutoSleepTime", 1, hook_arg(cpu, 0), 0, 0, 0);
    hook_return(cpu, 0);
}

/** WPADResetAutoSleepTimeCount(channel): nothing to reset; no controller ever sleeps. */
static void reset_auto_sleep_time_count(CPUState* cpu) {
    note("WPADResetAutoSleepTimeCount", 1, hook_arg(cpu, 0), 0, 0, 0);
    hook_return(cpu, 0);
}

/** WPADDisconnect(channel): the channel disconnects and reconnects at the next press of one of its buttons. */
static void disconnect(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    if (valid_channel(channel) && g_ch[channel].connected) {
        wpad_set_connected(channel, false, g_ch[channel].device_type);
        g_ch[channel].waiting_press = true;
    }
    note("WPADDisconnect", 1, channel, 0, 0, 0);
    hook_return(cpu, 0);
}

/**
 * WPADGetInfoAsync(channel, info, callback): fills the info record now; the callback runs one retrace later; busy,
 * writing nothing, when the request queue is full.
 */
static void get_info_async(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 info = hook_arg(cpu, 1);
    const u32 fn = hook_arg(cpu, 2);
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected) {
        const Channel* c = &g_ch[channel];
        if (!guest_out(cpu, info, WPAD_INFO_SIZE)) {
            result = WPAD_INVALID;
        } else if (!reply_room()) {
            result = WPAD_BUSY;
        } else {
            result = WPAD_OK;
            mem_write32(cpu, info + 0x00, c->dpd_command ? 1u : 0u);
            mem_write32(cpu, info + 0x04, c->speaker_on ? 1u : 0u);
            mem_write32(cpu, info + 0x08, c->device_type != WPAD_DEV_CORE ? 1u : 0u);
            mem_write32(cpu, info + 0x0C, 0);
            mem_write32(cpu, info + 0x10, 0);
            mem_write8(cpu, info + 0x14, WPAD_BATTERY_FULL);
            mem_write8(cpu, info + 0x15, (u8)(1u << channel));
            mem_write8(cpu, info + 0x16, 0);
            mem_write8(cpu, info + 0x17, 0);
            add_reply(REPLY_PLAIN, channel, 0, fn);
        }
    }
    note("WPADGetInfoAsync", 3, channel, info, fn, result);
    hook_return(cpu, (u32)result);
}

/** WPADControlMotor(channel, command): 1 rumbles while the motor gate is on, 0 stops. */
static void control_motor(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 command = hook_arg(cpu, 1);
    if (valid_channel(channel) && g_ch[channel].connected) {
        if (!command)
            g_ch[channel].motor = false;
        else if (g_motor_enabled)
            g_ch[channel].motor = true;
    }
    note("WPADControlMotor", 2, channel, command, 0, 0);
    hook_return(cpu, 0);
}

/** WPADEnableMotor(flag): the motor gate; a disable stops running motors. */
static void enable_motor(CPUState* cpu) {
    g_motor_enabled = hook_arg(cpu, 0) != 0;
    if (!g_motor_enabled)
        for (u32 ch = 0; ch < WPAD_CHANNELS; ch++)
            g_ch[ch].motor = false;
    note("WPADEnableMotor", 1, hook_arg(cpu, 0), 0, 0, 0);
    hook_return(cpu, 0);
}

static void is_motor_enabled(CPUState* cpu) {
    note("WPADIsMotorEnabled", 0, 0, 0, 0, g_motor_enabled);
    hook_return(cpu, g_motor_enabled ? 1u : 0u);
}

/**
 * WPADSaveConfig(callback): writes nothing; returns true and calls back with (0, 0), success, one retrace later,
 * whatever the controllers do meanwhile.
 */
static void save_config(CPUState* cpu) {
    const u32 fn = hook_arg(cpu, 0);
    add_global_reply(fn, 0, 0);
    note("WPADSaveConfig", 1, fn, 0, 0, 1);
    hook_return(cpu, 1);
}

/**
 * Queues the simple-sync callback set now, if any, for the next retrace with (finished 1, controllers found 0): no
 * pairing exists, so every sync finishes at once and finds nothing. The two values are a placeholder, not yet
 * measured against the game.
 */
static void sync_finished(void) {
    if (g_sync_cb)
        add_global_reply(g_sync_cb, WPAD_SYNC_FINISHED, WPAD_SYNC_FOUND_NONE);
}

/** WPADStartFastSimpleSync(): true; the simple-sync callback reports a finished sync that found nothing. */
static void start_simple_sync(CPUState* cpu) {
    g_sync_starts++;
    sync_finished();
    note("WPADStartFastSimpleSync", 0, 0, 0, 0, 1);
    hook_return(cpu, 1);
}

/** WPADStopSimpleSync(): true; the simple-sync callback reports a finished sync that found nothing. */
static void stop_simple_sync(CPUState* cpu) {
    sync_finished();
    note("WPADStopSimpleSync", 0, 0, 0, 0, 1);
    hook_return(cpu, 1);
}

static void set_simple_sync_callback(CPUState* cpu) {
    const u32 previous = g_sync_cb;
    g_sync_cb = hook_arg(cpu, 0);
    note("WPADSetSimpleSyncCallback", 1, g_sync_cb, 0, 0, previous);
    hook_return(cpu, previous);
}

/** WPADGetRadioSensitivity(channel): a good reception for a connected channel, 0 otherwise. */
static void get_radio_sensitivity(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 value = valid_channel(channel) && g_ch[channel].connected ? WPAD_RADIO_GOOD : 0u;
    note("WPADGetRadioSensitivity", 1, channel, 0, 0, value);
    hook_return(cpu, value);
}

/**
 * WPADIsSpeakerEnabled(channel): true after an accepted "on" command (1, or 5 treated as 1); "play", "mute" and
 * "unmute" do not change it; false after "off" or a disconnect; 0 for a channel outside 0..3.
 */
static void is_speaker_enabled(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 on = valid_channel(channel) && g_ch[channel].speaker_on ? 1u : 0u;
    note("WPADIsSpeakerEnabled", 1, channel, 0, 0, on);
    hook_return(cpu, on);
}

/**
 * WPADControlSpeaker(channel, command, callback): changes the speaker state now; the callback runs one retrace later.
 * Command 0 disables the speaker, 1 and 5 enable it, any other command leaves the enable state as it is.
 * Busy, changing nothing, while another command of the channel is pending or when the request queue is full.
 */
static void control_speaker(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 command = hook_arg(cpu, 1);
    const u32 fn = hook_arg(cpu, 2);
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected) {
        Channel* c = &g_ch[channel];
        c->speaker_commands++;
        if (c->speaker_pending || !add_reply(REPLY_SPEAKER, channel, command, fn)) {
            result = WPAD_BUSY;
        } else {
            result = WPAD_OK;
            if (command == 0)
                c->speaker_on = false;
            else if (command == 1 || command == 5)
                c->speaker_on = true;
            c->speaker_pending = true;
            speaker_command(&g_speaker, channel, command);
        }
    }
    note("WPADControlSpeaker", 3, channel, command, fn, result);
    hook_return(cpu, (u32)result);
}

/** Returns the timebase ticks a packet of bytes ADPCM bytes takes to play at the speaker's rate. */
static u64 packet_ticks(u32 bytes) {
    return (u64)bytes * 2u * TIMERS_TIMEBASE_HZ / WPAD_SPEAKER_RATE;
}

/** Returns the credit time of channel moved up to the burst allowance before now. */
static u64 credit_now(const Channel* c, u64 now) {
    const u64 burst = packet_ticks(WPAD_STREAM_MAX) * WPAD_STREAM_BURST;
    const u64 floor = now > burst ? now - burst : 0;
    return c->stream_credit > floor ? c->stream_credit : floor;
}

/** WPADCanSendStreamData(channel): true when the speaker is on and the credit allows a full packet. */
static void can_send_stream_data(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    u32 ok = 0;
    if (valid_channel(channel) && g_ch[channel].connected && g_ch[channel].speaker_on)
        ok = credit_now(&g_ch[channel], cpu->timebase) + packet_ticks(WPAD_STREAM_MAX) <= cpu->timebase ? 1u : 0u;
    note("WPADCanSendStreamData", 1, channel, 0, 0, ok);
    hook_return(cpu, ok);
}

/**
 * WPADSendStreamData(channel, buffer, length): accepted at the speaker's rate with a small burst; an accepted packet
 * queues the PCM the observed encoder call made it from (7.4 path (a)).
 */
static void send_stream_data(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 buffer = hook_arg(cpu, 1);
    const u32 length = hook_arg(cpu, 2);
    s32 result = WPAD_NO_CONTROLLER;
    if (valid_channel(channel) && g_ch[channel].connected && g_ch[channel].speaker_on) {
        Channel* c = &g_ch[channel];
        if (!length || length > WPAD_STREAM_MAX || !guest_out(cpu, buffer, length)) {
            result = WPAD_INVALID;
        } else {
            const u64 credit = credit_now(c, cpu->timebase);
            if (credit + packet_ticks(length) <= cpu->timebase) {
                c->stream_credit = credit + packet_ticks(length);
                c->packets_accepted++;
                result = WPAD_OK;
                if (g_speaker_tap)
                    speaker_note_send(&g_speaker, channel, buffer, length);
            } else {
                c->packets_refused++;
                result = WPAD_BUSY;
            }
        }
    }
    note("WPADSendStreamData", 3, channel, buffer, length, result);
    hook_return(cpu, (u32)result);
}

/** Counts a call of one of the Balance Board placeholders and returns its fixed result. */
static void wbc_call(CPUState* cpu, u32 index, u32 result) {
    g_wbc_calls[index]++;
    note(g_wbc_names[index], 0, 0, 0, 0, (s32)result);
    hook_return(cpu, result);
}

static void wbc_setup_calibration(CPUState* cpu) {
    wbc_call(cpu, 0, 0);
}

static void wbc_get_calibration_status(CPUState* cpu) {
    wbc_call(cpu, 1, 0);
}

static void wbc_get_battery_level(CPUState* cpu) {
    wbc_call(cpu, 2, 0);
}

static void wbc_read(CPUState* cpu) {
    wbc_call(cpu, 3, WPAD_RESULT_DISCONNECTED);
}

static void wbc_set_zero_point(CPUState* cpu) {
    wbc_call(cpu, 4, WPAD_RESULT_DISCONNECTED);
}

static void wbc_get_tgc_weight(CPUState* cpu) {
    wbc_call(cpu, 5, WPAD_RESULT_DISCONNECTED);
}

/** Connects the script controller once the game's first channel-0 KPAD connect-callback registration has returned. */
static void kpad_connect_registered(CPUState* cpu, void* context) {
    (void)cpu;
    (void)context;
    g_script_connect_retrace = timers_retraces();
    wpad_set_connected(WPAD_SCRIPT_CHANNEL, true, script_device());
}

bool wpad_script_connect(void) {
    g_script_wanted = true;
    if (!g_script_valid || g_script_connected)
        return false;
    g_script_connected = true;
    g_script_connect_retrace = timers_retraces();
    wpad_set_connected(WPAD_SCRIPT_CHANNEL, true, script_device());
    return true;
}

/**
 * Filter on the game's KPAD connect-callback registration: lets it run and, for the first channel-0 registration of
 * a function while a script is set, connects the script controller when it returns, so that KPAD's handler never
 * runs inside the registration.
 */
static bool kpad_set_connect_callback(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 fn = hook_arg(cpu, 1);
    note("KPADSetConnectCallback (watched)", 2, channel, fn, 0, 0);
    g_script_wanted = g_script_wanted || (channel == WPAD_SCRIPT_CHANNEL && fn);
    if (!g_script_valid || g_script_connected || channel != WPAD_SCRIPT_CHANNEL || !fn)
        return false;
    g_script_connected = hooks_after(cpu, kpad_connect_registered, &g_script_connected);
    if (!g_script_connected)
        fprintf(stderr, "[wpad] the KPAD connect-callback registration cannot be watched; no controller\n");
    return false;
}

typedef struct Binding {
    const char* name;
    HookFn fn;
} Binding;

static const Binding g_bindings[] = {
    {"WPADRegisterAllocator", register_allocator},
    {"WPADInit", init},
    {"WPADGetStatus", get_status},
    {"WPADProbe", probe},
    {"WPADSetSamplingCallback", set_sampling_callback},
    {"WPADSetConnectCallback", set_connect_callback},
    {"WPADSetExtensionCallback", set_extension_callback},
    {"WPADSetCallbackByKPAD", set_callback_by_kpad},
    {"WPADGetDataFormat", get_data_format},
    {"WPADSetDataFormat", set_data_format},
    {"WPADGetAccGravityUnit", get_acc_gravity_unit},
    {"WPADRead", read_sample},
    {"WPADGetDpdSensitivity", get_dpd_sensitivity},
    {"WPADGetSensorBarPosition", get_sensor_bar_position},
    {"WPADGetSpeakerVolume", get_speaker_volume},
    {"WPADSetSpeakerVolume", set_speaker_volume},
    {"WPADIsDpdEnabled", is_dpd_enabled},
    {"wpad_get_dpd_command", get_dpd_command},
    {"WPADControlDpd", control_dpd},
    {"WPADControlBLC", control_blc},
    {"WPADSetAutoSleepTime", set_auto_sleep_time},
    {"WPADResetAutoSleepTimeCount", reset_auto_sleep_time_count},
    {"WPADDisconnect", disconnect},
    {"WPADGetInfoAsync", get_info_async},
    {"WPADControlMotor", control_motor},
    {"WPADEnableMotor", enable_motor},
    {"WPADIsMotorEnabled", is_motor_enabled},
    {"WPADSaveConfig", save_config},
    {"WPADStartFastSimpleSync", start_simple_sync},
    {"WPADStopSimpleSync", stop_simple_sync},
    {"WPADSetSimpleSyncCallback", set_simple_sync_callback},
    {"WPADGetRadioSensitivity", get_radio_sensitivity},
    {"WPADIsSpeakerEnabled", is_speaker_enabled},
    {"WPADControlSpeaker", control_speaker},
    {"WPADCanSendStreamData", can_send_stream_data},
    {"WPADSendStreamData", send_stream_data},
    {"WBCSetupCalibration", wbc_setup_calibration},
    {"WBCGetCalibrationStatus", wbc_get_calibration_status},
    {"WBCGetBatteryLevel", wbc_get_battery_level},
    {"WBCRead", wbc_read},
    {"WBCSetZEROPoint", wbc_set_zero_point},
    {"WBCGetTGCWeight", wbc_get_tgc_weight},
};

#define BINDING_COUNT (sizeof(g_bindings) / sizeof(g_bindings[0]))

bool wpad_stage1_requested(void) {
    const char* v = getenv("THAWMERE_WPAD_STAGE1");
    if (!v || !*v || strcmp(v, "0") == 0)
        return false;
    if (strcmp(v, "1") == 0)
        return true;
    fprintf(stderr, "THAWMERE_WPAD_STAGE1=%s is not 0 or 1; off\n", v);
    return false;
}

/** A measuring setting and whether it has an effect with native KPAD. */
typedef struct MeasuringSetting {
    const char* name;
    bool native_kpad;
} MeasuringSetting;

static const MeasuringSetting g_measuring_settings[] = {
    {"THAWMERE_WPAD_LOG", true},    {"THAWMERE_WPAD_RATE", true},  {"THAWMERE_WPAD_STATUS", true},
    {"THAWMERE_WPAD_DEVICE", true}, {"THAWMERE_WPAD_REST", false}, {"THAWMERE_KPAD_LOG", true},
    {"THAWMERE_KPAD_DUMP", false},  {"THAWMERE_KPADPROBE", false}, {"THAWMERE_KPADPROBE_CASES", false},
};

u32 wpad_report_ignored_settings(WpadMode mode) {
    if (mode == WPAD_MODE_STAGE1)
        return 0;
    u32 n = 0;
    for (size_t i = 0; i < sizeof(g_measuring_settings) / sizeof(g_measuring_settings[0]); i++) {
        if (mode == WPAD_MODE_NATIVE_KPAD && g_measuring_settings[i].native_kpad)
            continue;
        const char* v = getenv(g_measuring_settings[i].name);
        if (!v || !*v)
            continue;
        fprintf(stderr, "%s=%s has no effect with native KPAD; ignored\n", g_measuring_settings[i].name, v);
        n++;
    }
    return n;
}

/** Parses the digits of text up to stop (or the end) into out; false when there are none, too many or others. */
static bool parse_digits(const char* text, char stop, const char** next, u32* out) {
    u32 value = 0;
    u32 digits = 0;
    const char* p = text;
    for (; *p && *p != stop; p++) {
        if (*p < '0' || *p > '9' || digits == WPAD_NUMBER_DIGITS_MAX)
            return false;
        value = value * 10u + (u32)(*p - '0');
        digits++;
    }
    if (!digits)
        return false;
    *next = p;
    *out = value;
    return true;
}

bool wpad_parse_unsigned(const char* text, u32 lo, u32 hi, u32* out) {
    const char* end = NULL;
    u32 value = 0;
    if (!text || !parse_digits(text, '\0', &end, &value) || value < lo || value > hi)
        return false;
    *out = value;
    return true;
}

bool wpad_parse_rest(const char* text, s16 out[3]) {
    if (!text)
        return false;
    s16 values[3];
    const char* p = text;
    for (u32 i = 0; i < 3u; i++) {
        const bool negative = *p == '-';
        if (negative)
            p++;
        u32 magnitude = 0;
        const char* end = NULL;
        if (!parse_digits(p, i < 2u ? ',' : '\0', &end, &magnitude) || magnitude >= WPAD_REST_LIMIT)
            return false;
        if (i < 2u && *end != ',')
            return false;
        values[i] = (s16)(negative ? -(s32)magnitude : (s32)magnitude);
        p = i < 2u ? end + 1 : end;
    }
    if (*p)
        return false;
    memcpy(out, values, sizeof(values));
    return true;
}

/** Reads an unsigned setting in [lo, hi] (wpad_parse_unsigned); an invalid value is reported and fallback is used. */
static u32 read_setting(const char* name, u32 lo, u32 hi, u32 fallback) {
    const char* v = getenv(name);
    if (!v || !*v)
        return fallback;
    u32 n = 0;
    if (!wpad_parse_unsigned(v, lo, hi, &n)) {
        fprintf(stderr, "%s=%s is not a number from %u to %u (digits only); %u is used\n", name, v, lo, hi, fallback);
        return fallback;
    }
    return n;
}

bool wpad_hooks_init(const SymMap* map, const char* script_text, WpadMode mode) {
    memset(g_ch, 0, sizeof(g_ch));
    g_mode = mode;
    g_sink = NULL;
    g_active = false;
    g_started = false;
    g_motor_enabled = true;
    g_volume = WPAD_SPEAKER_VOLUME;
    g_reply_count = 0;
    g_count_n = 0;
    g_copy_size = 0;
    g_error_copy_size = 0;
    g_script_connected = false;
    g_script_wanted = false;
    g_script_attach = false;
    g_script_connect_retrace = 0;
    g_sync_cb = 0;
    g_sync_starts = 0;
    g_alloc = 0;
    g_free = 0;
    g_blc_calls = 0;
    g_refused_pointers = 0;
    g_reply_overflow = 0;
    g_sampling_lost = 0;
    g_reply_callbacks_lost = 0;
    memset(g_wbc_calls, 0, sizeof(g_wbc_calls));
    for (size_t i = 0; i < BINDING_COUNT; i++) {
        const u32 address = sym_map_address_of(map, g_bindings[i].name);
        if (!address || hooks_has_handler(address)) {
            fprintf(stderr, "[wpad] %s is %s; native WPAD off\n", g_bindings[i].name,
                    address ? "already hooked" : "not in the map");
            return false;
        }
    }
    const u32 kpad_connect = sym_map_address_of(map, "KPADSetConnectCallback");
    if (mode == WPAD_MODE_STAGE1 && (!kpad_connect || hooks_has_handler(kpad_connect))) {
        fprintf(stderr, "[wpad] KPADSetConnectCallback cannot be watched; native WPAD off\n");
        return false;
    }
    for (size_t i = 0; i < BINDING_COUNT; i++) {
        if (!hooks_register(map, g_bindings[i].name, g_bindings[i].fn)) {
            fprintf(stderr, "[wpad] %s could not be hooked after the checks passed\n", g_bindings[i].name);
            return false;
        }
    }
    if (mode == WPAD_MODE_STAGE1)
        hooks_filter(map, "KPADSetConnectCallback", kpad_set_connect_callback);
    const char* log = getenv("THAWMERE_WPAD_LOG");
    g_log = log && strcmp(log, "1") == 0;
    if (log && *log && !g_log && strcmp(log, "0") != 0)
        fprintf(stderr, "THAWMERE_WPAD_LOG=%s is not 0 or 1; off\n", log);
    g_rate = read_setting("THAWMERE_WPAD_RATE", WPAD_RATE_MIN, WPAD_RATE_MAX, WPAD_RATE_DEFAULT);
    g_script_device = read_setting("THAWMERE_WPAD_DEVICE", WPAD_DEV_CORE, WPAD_DEV_CLASSIC, WPAD_DEV_NUNCHUK);
    g_status_running = read_setting("THAWMERE_WPAD_STATUS", 0, 255, WPAD_STATUS_RUNNING_DEFAULT);
    host_input_init(&g_input, NULL);
    g_script_valid = false;
    if (script_text) {
        g_script_valid = host_input_set_script(&g_input, script_text);
        if (!g_script_valid)
            fprintf(stderr,
                    "THAWMERE_PAD=%s is not a script (retrace:hexmask,...); ignored: headless no controller connects, "
                    "in the window mode the live devices drive controller 1\n",
                    script_text);
    }
    const char* speaker = getenv("THAWMERE_SPEAKER");
    const bool speaker_on = !speaker || strcmp(speaker, "0") != 0;
    if (speaker && speaker_on && strcmp(speaker, "1") != 0)
        fprintf(stderr, "THAWMERE_SPEAKER=%s is not 0 or 1; 1 is used\n", speaker);
    const char* mute = getenv("THAWMERE_SPEAKER_MUTE");
    const bool mute_ignored = mute && strcmp(mute, "ignore") == 0;
    if (mute && !mute_ignored && strcmp(mute, "honour") != 0)
        fprintf(stderr, "THAWMERE_SPEAKER_MUTE=%s is not honour or ignore; honour is used\n", mute);
    const char* gain = getenv("THAWMERE_SPEAKER_GAIN");
    if (gain && !*gain)
        fprintf(stderr, "THAWMERE_SPEAKER_GAIN= is not a number from 0 to %u (digits only); %u is used\n",
                WPAD_GAIN_MAX, WPAD_GAIN_DEFAULT);
    speaker_init(&g_speaker, speaker_on, read_setting("THAWMERE_SPEAKER_GAIN", 0, WPAD_GAIN_MAX, WPAD_GAIN_DEFAULT),
                 g_volume);
    speaker_set_mute_ignored(&g_speaker, mute_ignored);
    memset(g_logged, 0, sizeof(g_logged));
    g_speaker_tap = false;
    g_encoder_logged = 0;
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        g_ch[ch].script_raw.acc[2] = (s16)WPAD_GRAVITY_UNIT;
        g_ch[ch].script_raw.ext_acc[2] = (s16)WPAD_GRAVITY_UNIT;
    }
    const char* rest = mode == WPAD_MODE_STAGE1 ? getenv("THAWMERE_WPAD_REST") : NULL;
    if (rest && *rest) {
        s16 v[3];
        if (wpad_parse_rest(rest, v)) {
            for (u32 ch = 0; ch < WPAD_CHANNELS; ch++)
                for (u32 i = 0; i < 3u; i++)
                    g_ch[ch].script_raw.acc[i] = g_ch[ch].script_raw.ext_acc[i] = v[i];
        } else {
            fprintf(stderr,
                    "THAWMERE_WPAD_REST=%s is not x,y,z raw counts below 512 (digits, optional '-', no blanks); "
                    "0,0,%d is used\n",
                    rest, WPAD_GRAVITY_UNIT);
        }
    }
    g_active = true;
    return true;
}

bool wpad_active(void) {
    return g_active;
}

void wpad_callbacks_lost(u64* sampling, u64* requests) {
    *sampling = g_sampling_lost;
    *requests = g_reply_callbacks_lost;
}

/** Saves or loads what the game knows of a channel, its latest sample and its counts. */
static void channel_state(StateIo* io, Channel* c) {
    STATE_VALUE(io, c->connected);
    STATE_VALUE(io, c->device_type);
    STATE_VALUE(io, c->format);
    STATE_VALUE(io, c->dpd_command);
    STATE_VALUE(io, c->speaker_on);
    STATE_VALUE(io, c->speaker_pending);
    STATE_VALUE(io, c->sampling_cb);
    STATE_VALUE(io, c->connect_cb);
    STATE_VALUE(io, c->extension_cb);
    STATE_VALUE(io, c->sample);
    STATE_VALUE(io, c->sample_format);
    STATE_VALUE(io, c->sample_device);
    STATE_VALUE(io, c->sample_error);
    STATE_VALUE(io, c->stream_credit);
    STATE_VALUE(io, c->waiting_press);
    STATE_VALUE(io, c->connected_samples);
    STATE_VALUE(io, c->samples);
    STATE_VALUE(io, c->reads);
    STATE_VALUE(io, c->presses);
    STATE_VALUE(io, c->motor_samples);
    STATE_VALUE(io, c->pointer_samples);
    STATE_VALUE(io, c->packets_accepted);
    STATE_VALUE(io, c->packets_refused);
    STATE_VALUE(io, c->speaker_commands);
    STATE_VALUE(io, c->callbacks_cancelled);
    if (c->device_type > WPAD_DEV_CLASSIC || c->format > WPAD_FORMAT_MAX || c->sample_format > WPAD_FORMAT_MAX)
        state_fail(io);
}

/** Saves or loads the pending requests. */
static void replies_state(StateIo* io) {
    u32 count = g_reply_count;
    STATE_VALUE(io, count);
    if (count > WPAD_REPLIES_MAX)
        state_fail(io);
    if (!state_ok(io))
        return;
    g_reply_count = count;
    state_bytes(io, g_replies, count * sizeof(g_replies[0]));
    for (u32 i = 0; i < count; i++)
        if ((u32)g_replies[i].kind > REPLY_SPEAKER || g_replies[i].channel > WPAD_NO_CHANNEL)
            state_fail(io);
}

/** Saves or loads the speaker volume, the encoder calls not yet sent and the mutes; a load empties the queues. */
static void speaker_state(StateIo* io) {
    bool muted[WPAD_CHANNELS];
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++)
        muted[ch] = g_speaker.q[ch].muted;
    STATE_VALUE(io, g_volume);
    STATE_VALUE(io, g_speaker.taps);
    STATE_VALUE(io, g_speaker.tap_next);
    STATE_VALUE(io, muted);
    bool valid = g_speaker.tap_next < SPEAKER_TAPS;
    for (u32 i = 0; i < SPEAKER_TAPS; i++)
        valid = valid && g_speaker.taps[i].count <= SPEAKER_TAP_SAMPLES;
    if (!valid)
        state_fail(io);
    if (!state_loading(io) || !state_ok(io))
        return;
    speaker_set_volume(&g_speaker, g_volume);
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        speaker_disconnect(&g_speaker, ch);
        if (muted[ch])
            speaker_command(&g_speaker, ch, SPEAKER_COMMAND_MUTE);
    }
}

/** Puts the script at the current retrace after a load and lets it take channel 0 at the next sample. */
static void resume_script(void) {
    if (!g_script_valid)
        return;
    const u64 now = timers_retraces();
    Channel* c = &g_ch[WPAD_SCRIPT_CHANNEL];
    host_input_script_seek(&g_input, now);
    c->last_buttons = now ? (u16)pad_script_buttons(&g_input.script.pad, now - 1u) : 0;
    c->script_raw.buttons = c->last_buttons;
    const bool before = g_script_connected;
    g_script_connected = g_script_wanted || c->connected || c->connected_samples;
    g_script_attach = g_script_connected && !c->waiting_press;
    if (g_script_connected && !before)
        g_script_connect_retrace = now;
}

void wpad_state(StateIo* io) {
    bool started = g_started;
    state_begin(io, "wpad", 1);
    STATE_VALUE(io, started);
    STATE_VALUE(io, g_script_wanted);
    STATE_VALUE(io, g_motor_enabled);
    STATE_VALUE(io, g_sync_cb);
    STATE_VALUE(io, g_alloc);
    STATE_VALUE(io, g_free);
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++)
        channel_state(io, &g_ch[ch]);
    replies_state(io);
    speaker_state(io);
    STATE_VALUE(io, g_refused_pointers);
    STATE_VALUE(io, g_blc_calls);
    STATE_VALUE(io, g_wbc_calls);
    STATE_VALUE(io, g_reply_overflow);
    STATE_VALUE(io, g_sampling_lost);
    STATE_VALUE(io, g_reply_callbacks_lost);
    STATE_VALUE(io, g_sync_starts);
    state_end(io);
    if (started != g_started)
        state_fail(io);
    if (!state_loading(io) || !state_ok(io))
        return;
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        g_ch[ch].motor = false;
        host_input_set_motor(&g_input, ch, false);
    }
    resume_script();
}

void wpad_report(void) {
    if (!g_active)
        return;
    u64 handled = 0, skipped = 0;
    timers_clock_counts(&handled, &skipped);
    printf("wpad          : native (%s), %s, %u samples per second, status %u, motor gate %s, "
           "%" PRIu64 " refused guest pointers, %" PRIu64 " requests lost (queue full)\n",
           g_mode == WPAD_MODE_NATIVE_KPAD ? "under native KPAD" : "stage 1", g_started ? "started" : "not started",
           g_rate, g_status_running, g_motor_enabled ? "on" : "off", g_refused_pointers, g_reply_overflow);
    printf("wpad lost     : %" PRIu64 " sampling callbacks, %" PRIu64 " channel request callbacks (event queue full)\n",
           g_sampling_lost, g_reply_callbacks_lost);
    printf("wpad clock    : %" PRIu64 " sampling periods handled, %" PRIu64 " skipped (more than %u behind)\n", handled,
           skipped, (unsigned)TIMERS_TICK_BEHIND_MAX);
    if (g_script_valid) {
        if (g_script_connected)
            printf("wpad script   : %u steps, connected at retrace %" PRIu64 "\n", g_input.script.pad.count,
                   g_script_connect_retrace);
        else
            printf("wpad script   : %u steps, never connected\n", g_input.script.pad.count);
    }
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        const Channel* c = &g_ch[ch];
        if (!c->connected_samples && !c->connected)
            continue;
        printf("wpad ch%u      : %s, device type %u, format %u, pointer command %u, %" PRIu64
               " connected samples, %" PRIu64 " samples made, %" PRIu64 " reads, %" PRIu64 " presses, %" PRIu64
               " pointer-on samples, %" PRIu64 " motor-on samples\n",
               ch, c->connected ? "connected" : "disconnected", c->device_type, c->format, c->dpd_command,
               c->connected_samples, c->samples, c->reads, c->presses, c->pointer_samples, c->motor_samples);
        printf("wpad ch%u spk  : %s, %" PRIu64 " commands, %" PRIu64 " packets accepted, %" PRIu64 " refused\n", ch,
               c->speaker_on ? "on" : "off", c->speaker_commands, c->packets_accepted, c->packets_refused);
        printf("wpad ch%u drop : %" PRIu64 " queued callbacks removed at disconnects\n", ch, c->callbacks_cancelled);
    }
    printf("wpad checks   : balance board control %" PRIu64 " calls, placeholders", g_blc_calls);
    for (u32 i = 0; i < 6u; i++)
        printf(" %s %" PRIu64, g_wbc_names[i], g_wbc_calls[i]);
    printf(", simple sync started %" PRIu64 " times\n", g_sync_starts);
    printf("wpad calls    :");
    for (u32 i = 0; i < g_count_n; i++)
        printf(" %s %" PRIu64, g_counts[i].name, g_counts[i].calls);
    printf("\n");
    printf("input         : %s, live devices %s\n",
           g_script_valid
               ? (g_input.script.item_count ? "script with optional items on channel 0" : "script on channel 0")
               : "no script",
           g_input.live ? "on" : "off");
    host_input_report(&g_input, stdout);
    if (g_mode == WPAD_MODE_NATIVE_KPAD)
        speaker_report(&g_speaker, stdout);
}

/** The observer of the speaker encoder (7.4 path (a)): keeps the PCM of the call by its output buffer. */
static void encoder_called(CPUState* cpu) {
    const u32 pcm = hook_arg(cpu, 2);
    const u32 count = hook_arg(cpu, 3);
    const u32 out = hook_arg(cpu, 4);
    if (g_log && g_encoder_logged++ < WPAD_LOG_PER_NAME)
        fprintf(stderr, "[wpad] r%" PRIu64 " encoder(pcm %08x, %u samples, out %08x)\n", timers_retraces(), pcm, count,
                out);
    if (!count) {
        speaker_note_encode(&g_speaker, out, NULL, 0);
        return;
    }
    const u32 n = count < SPEAKER_TAP_SAMPLES ? count : SPEAKER_TAP_SAMPLES;
    const u8* src = guest_out(cpu, pcm, n * 2u);
    if (!src)
        return;
    s16 samples[SPEAKER_TAP_SAMPLES];
    for (u32 i = 0; i < n; i++)
        samples[i] = (s16)((u16)(src[i * 2u] << 8) | src[i * 2u + 1u]);
    speaker_note_encode(&g_speaker, out, samples, count);
}

bool wpad_speaker_tap_init(const SymMap* map, const char* verified_path) {
    static const char name[] = "WENCGetEncodeData";
    const u32 address = sym_map_address_of(map, name);
    u32 checked = 0;
    SymMap verified;
    if (verified_path && sym_map_load(&verified, verified_path)) {
        checked = sym_map_address_of(&verified, name);
        sym_map_free(&verified);
    }
    if (!address || checked != address) {
        fprintf(stderr, "[wpad] %s is not in the verified map; no speaker sound\n", name);
        return false;
    }
    if (hooks_has_handler(address) || !hooks_observe(map, name, encoder_called)) {
        fprintf(stderr, "[wpad] %s cannot be observed; no speaker sound\n", name);
        return false;
    }
    g_speaker_tap = true;
    return true;
}

void wpad_speaker_set_live(bool live) {
    speaker_set_live(&g_speaker, live);
}

void wpad_speaker_mix(s16* stereo, u32 frames, u32 rate) {
    speaker_mix(&g_speaker, stereo, frames, rate);
}

HostInput* wpad_host_input(void) {
    return &g_input;
}

bool wpad_mouse_pointer_shown(void) {
    for (u32 ch = 0; ch < WPAD_CHANNELS; ch++) {
        if (g_script_valid && ch == WPAD_SCRIPT_CHANNEL)
            continue;
        if (g_ch[ch].connected && g_ch[ch].dpd_command && host_input_mouse_pointer(&g_input, ch))
            return true;
    }
    return false;
}
