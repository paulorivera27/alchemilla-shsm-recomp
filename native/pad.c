// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad.h"

#include "events.h"
#include "hooks.h"
#include "timers.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD_CHANNEL 0u
#define PAD_CONNECTED 0u
#define PAD_SAMPLE_SIZE 0xB0u
#define PAD_HOLD 0x00u
#define PAD_TRIGGER 0x04u
#define PAD_RELEASE 0x08u
#define PAD_DEV_TYPE 0x5Cu
#define PAD_DEV_FREESTYLE 1u
#define PAD_NO_RETRACE UINT64_MAX

static PadScript g_script;
static bool g_connect_posted;
static u64 g_connect_retrace;
static PadSample g_sample = {PAD_NO_RETRACE, 0, 0, 0};
static u64 g_reads;
static u64 g_samples;
static u64 g_presses;

bool pad_parse_script(const char* text, PadScript* script) {
    memset(script, 0, sizeof(*script));
    if (!text || !*text)
        return false;
    const char* p = text;
    while (*p) {
        if (script->count == PAD_STEPS_MAX || !isdigit((unsigned char)*p))
            goto invalid;
        char* end;
        errno = 0;
        const unsigned long long retrace = strtoull(p, &end, 10);
        if (errno || *end != ':')
            goto invalid;
        p = end + 1;
        if (!isxdigit((unsigned char)*p) || (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')))
            goto invalid;
        const unsigned long mask = strtoul(p, &end, 16);
        if (errno || mask > 0xFFFFFFFFul || (*end && *end != ','))
            goto invalid;
        if (script->count && retrace <= script->steps[script->count - 1u].retrace)
            goto invalid;
        script->steps[script->count].retrace = retrace;
        script->steps[script->count].buttons = (u32)mask;
        script->count++;
        p = *end ? end + 1 : end;
        if (*end && !*p)
            goto invalid;
    }
    return true;
invalid:
    memset(script, 0, sizeof(*script));
    return false;
}

u32 pad_script_buttons(const PadScript* script, u64 retrace) {
    u32 buttons = 0;
    for (u32 i = 0; i < script->count && script->steps[i].retrace <= retrace; i++)
        buttons = script->steps[i].buttons;
    return buttons;
}

void pad_sample_reset(PadSample* sample) {
    sample->retrace = PAD_NO_RETRACE;
    sample->hold = 0;
    sample->trigger = 0;
    sample->release = 0;
}

void pad_sample_at(PadSample* sample, const PadScript* script, u64 retrace) {
    if (retrace == sample->retrace)
        return;
    const u32 hold = pad_script_buttons(script, retrace);
    sample->trigger = hold & ~sample->hold;
    sample->release = sample->hold & ~hold;
    sample->hold = hold;
    sample->retrace = retrace;
}

/** KPADSetConnectCallback(channel, callback): runs as is; the first callback for channel 0 is told it connected. */
static bool set_connect_callback(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 callback = hook_arg(cpu, 1);
    if (channel == PAD_CHANNEL && callback && !g_connect_posted) {
        const u32 args[2] = {PAD_CHANNEL, PAD_CONNECTED};
        events_post(callback, args, 2);
        g_connect_posted = true;
        g_connect_retrace = timers_retraces();
    }
    return false;
}

/**
 * KPADRead(channel, samples, length): one sample with the scripted buttons on channel 0 once it is connected,
 * reporting a Wii Remote with a Nunchuk attached, other fields zero; no samples on any other channel, before the
 * connect, or into an empty, negative-length or unmapped buffer.
 */
static void read_pad(CPUState* cpu) {
    const u32 channel = hook_arg(cpu, 0);
    const u32 samples = hook_arg(cpu, 1);
    const u32 length = hook_arg(cpu, 2);
    g_reads++;
    if (channel != PAD_CHANNEL || !g_connect_posted || length == 0 || (s32)length < 0 ||
        !get_ram_ptr(cpu, samples, PAD_SAMPLE_SIZE, NULL)) {
        hook_return(cpu, 0);
        return;
    }
    const u64 retrace = timers_retraces();
    const bool fresh = retrace != g_sample.retrace;
    pad_sample_at(&g_sample, &g_script, retrace);
    if (fresh && g_sample.trigger)
        g_presses++;
    for (u32 i = 0; i < PAD_SAMPLE_SIZE; i += 4u)
        mem_write32(cpu, samples + i, 0);
    mem_write32(cpu, samples + PAD_HOLD, g_sample.hold);
    mem_write32(cpu, samples + PAD_TRIGGER, g_sample.trigger);
    mem_write32(cpu, samples + PAD_RELEASE, g_sample.release);
    mem_write8(cpu, samples + PAD_DEV_TYPE, PAD_DEV_FREESTYLE);
    g_samples++;
    hook_return(cpu, 1);
}

void pad_hooks_init(const SymMap* map, const char* text) {
    if (!text)
        return;
    if (!pad_parse_script(text, &g_script)) {
        fprintf(stderr, "THAWMERE_PAD=%s is not a script (retrace:hexmask,...); no controller\n", text);
        return;
    }
    if (!sym_map_address_of(map, "KPADSetConnectCallback") || !sym_map_address_of(map, "KPADRead")) {
        fprintf(stderr, "[pad] KPADSetConnectCallback or KPADRead is not in the map; no controller\n");
        memset(&g_script, 0, sizeof(g_script));
        return;
    }
    if (!hooks_filter(map, "KPADSetConnectCallback", set_connect_callback) ||
        !hooks_register(map, "KPADRead", read_pad))
        fprintf(stderr, "[pad] a KPAD hook could not be installed; the controller may not work\n");
}

void pad_report(void) {
    if (!g_script.count)
        return;
    printf("pad           : %u steps, ", g_script.count);
    if (g_connect_posted)
        printf("connect posted at retrace %" PRIu64 ", ", g_connect_retrace);
    else
        printf("never connected, ");
    printf("%" PRIu64 " reads, %" PRIu64 " samples, %" PRIu64 " retraces with a new press, holding %08x\n", g_reads,
           g_samples, g_presses, g_sample.hold);
}
