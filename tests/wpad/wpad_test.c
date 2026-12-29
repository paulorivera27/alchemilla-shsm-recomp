// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "hooks.h"
#include "pad_script.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"
#include "timers.h"
#include "wpad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FAKE_BASE 0x80100000u
#define FAKE_CALLER 0x80180000u
#define FAKE_STACK 0x80300000u
#define FAKE_CB 0x80190000u
#define FAKE_SAMPLING_CB 0x80190100u
#define FAKE_KPAD_CB 0x80190200u
#define FAKE_CB2 0x80190300u
#define FAKE_SYNC_CB 0x80190400u
#define FAKE_SAMPLING_CB1 0x80190500u
#define FAKE_CONNECT_CB0 0x80190600u
#define BAD_CHANNEL 4u
#define FILLER_OWNER 0x100u
#define REQUESTS_MAX 64u
#define FAKE_OUT 0x80200000u
#define FAKE_BUFFER 0x80210000u
#define FAKE_COUNT 0x80220000u
#define FAKE_QUEUE 0x80220010u
#define FAKE_PRE_SLOT 0x80220020u
#define FAKE_POST_SLOT 0x80220024u
#define PREV_INTERRUPT_MASK 0x800000C4u
#define CURRENT_INTERRUPT_MASK 0x800000C8u
#define START_TB 1000ull
#define CALLS_MAX 64u
#define MS_TICKS (TIMERS_TIMEBASE_HZ / 1000u)
#define FILL 0xA5u
#define FAKE_PCM 0x80230000u
#define TAP_SAMPLES 40u
#define TAP_LEVEL 1000
#define MIX_FRAMES 320u
#define MIX_RATE 32000u

typedef struct Call {
    u32 fn;
    u32 args[2];
    u32 argc;
} Call;

static Call g_calls[CALLS_MAX];
static u32 g_call_count;

static const char* const g_names[] = {
    "WPADRegisterAllocator",
    "WPADInit",
    "WPADGetStatus",
    "WPADProbe",
    "WPADSetSamplingCallback",
    "WPADSetConnectCallback",
    "WPADSetExtensionCallback",
    "WPADSetCallbackByKPAD",
    "WPADGetDataFormat",
    "WPADSetDataFormat",
    "WPADGetAccGravityUnit",
    "WPADRead",
    "WPADGetDpdSensitivity",
    "WPADGetSensorBarPosition",
    "WPADGetSpeakerVolume",
    "WPADSetSpeakerVolume",
    "WPADIsDpdEnabled",
    "wpad_get_dpd_command",
    "WPADControlDpd",
    "WPADControlBLC",
    "WPADSetAutoSleepTime",
    "WPADResetAutoSleepTimeCount",
    "WPADDisconnect",
    "WPADGetInfoAsync",
    "WPADControlMotor",
    "WPADEnableMotor",
    "WPADIsMotorEnabled",
    "WPADSaveConfig",
    "WPADStartFastSimpleSync",
    "WPADStopSimpleSync",
    "WPADSetSimpleSyncCallback",
    "WPADGetRadioSensitivity",
    "WPADIsSpeakerEnabled",
    "WPADControlSpeaker",
    "WPADCanSendStreamData",
    "WPADSendStreamData",
    "WBCSetupCalibration",
    "WBCGetCalibrationStatus",
    "WBCGetBatteryLevel",
    "WBCRead",
    "WBCSetZEROPoint",
    "WBCGetTGCWeight",
    "KPADSetConnectCallback",
    "OSWakeupThread",
    "VIInit",
    "__OSUnmaskInterrupts",
    "vi_retrace_count",
    "vi_retrace_queue",
    "vi_pre_retrace_callback",
    "vi_post_retrace_callback",
    "WENCGetEncodeData",
};

#define NAME_COUNT (sizeof(g_names) / sizeof(g_names[0]))

static SymMap g_map;

/** Returns the fake address of a name; the slot variables keep the addresses the timers test uses. */
static u32 addr(const char* name) {
    if (strcmp(name, "vi_retrace_count") == 0)
        return FAKE_COUNT;
    if (strcmp(name, "vi_retrace_queue") == 0)
        return FAKE_QUEUE;
    if (strcmp(name, "vi_pre_retrace_callback") == 0)
        return FAKE_PRE_SLOT;
    if (strcmp(name, "vi_post_retrace_callback") == 0)
        return FAKE_POST_SLOT;
    for (u32 i = 0; i < NAME_COUNT; i++)
        if (strcmp(g_names[i], name) == 0)
            return FAKE_BASE + i * 0x100u;
    return 0;
}

/** Fills the map with every name, leaving out skip (NULL leaves none out). */
static void fill_map(const char* skip) {
    g_map.count = 0;
    for (u32 i = 0; i < NAME_COUNT; i++) {
        if (skip && strcmp(g_names[i], skip) == 0)
            continue;
        test_sym_add(&g_map, addr(g_names[i]), 4, g_names[i]);
    }
}

/** Records each delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        Call* c = &g_calls[g_call_count];
        c->fn = fn;
        c->argc = argc;
        c->args[0] = argc > 0 ? args[0] : 0xFFFFFFFFu;
        c->args[1] = argc > 1 ? args[1] : 0xFFFFFFFFu;
    }
    g_call_count++;
    return true;
}

/** Delivers the queued callbacks and returns how many ran. */
static u32 deliver(CPUState* cpu) {
    g_call_count = 0;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = FAKE_STACK;
    events_deliver(cpu);
    return g_call_count;
}

/** Returns true when exactly one callback was delivered, to fn with (a0, a1). */
static bool one_call(CPUState* cpu, u32 fn, u32 a0, u32 a1) {
    return deliver(cpu) == 1 && g_calls[0].fn == fn && g_calls[0].argc == 2 && g_calls[0].args[0] == a0 &&
           g_calls[0].args[1] == a1;
}

/** Returns true when exactly one callback was delivered, to fn with argc arguments, the first a0. */
static bool one_call_args(CPUState* cpu, u32 fn, u32 argc, u32 a0) {
    return deliver(cpu) == 1 && g_calls[0].fn == fn && g_calls[0].argc == argc && g_calls[0].args[0] == a0;
}

/** Calls the replaced function name with three arguments and returns its result. */
static u32 call(CPUState* cpu, const char* name, u32 a0, u32 a1, u32 a2) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    check(hooks_dispatch(cpu, addr(name)), name);
    check(cpu->pc == FAKE_CALLER, "a replaced function returns to its caller");
    return cpu->gpr[3];
}

/** Fills size bytes at address with FILL. */
static void fill(CPUState* cpu, u32 address, u32 size) {
    for (u32 i = 0; i < size; i++)
        mem_write8(cpu, address + i, FILL);
}

/** Returns true when size bytes at address all hold FILL. */
static bool filled(CPUState* cpu, u32 address, u32 size) {
    for (u32 i = 0; i < size; i++)
        if (mem_read8(cpu, address + i) != FILL)
            return false;
    return true;
}

/** Starts a fresh native WPAD over the full map with script (NULL for none). */
static void start(const char* script) {
    fill_map(NULL);
    hooks_init(&g_map);
    timers_hooks_init(&g_map);
    events_set_runner(record_call);
    check(wpad_hooks_init(&g_map, script, WPAD_MODE_GAME_KPAD), "native WPAD starts with every name in the map");
}

static void test_refusal(void) {
    const char* missing[] = {"WPADRead", "WBCGetTGCWeight", "KPADSetConnectCallback"};
    for (u32 i = 0; i < 3u; i++) {
        fill_map(missing[i]);
        hooks_init(&g_map);
        check(!wpad_hooks_init(&g_map, NULL, WPAD_MODE_GAME_KPAD), "a name missing from the map refuses native WPAD");
        check(!wpad_active(), "a refused start is not active");
        bool none = true;
        for (u32 n = 0; n < NAME_COUNT; n++)
            none = none && !hooks_has_handler(addr(g_names[n]));
        check(none, "a refused start hooks nothing");
    }
    fill_map(NULL);
    hooks_init(&g_map);
    hooks_observe(&g_map, "WPADProbe", NULL);
    check(!wpad_hooks_init(&g_map, NULL, WPAD_MODE_GAME_KPAD), "a name that already has a handler refuses native WPAD");
    check(!hooks_has_handler(addr("WPADRead")), "nothing else is hooked then");
}

/** Probe and info, not connected and connected with a Nunchuk. */
static void test_probe_info(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    mem_write32(cpu, FAKE_OUT, 0xDEADBEEFu);
    check(call(cpu, "WPADProbe", 0, FAKE_OUT, 0) == 0xFFFFFFFFu, "probe of a free channel is -1");
    check(mem_read32(cpu, FAKE_OUT) == 0xDEADBEEFu, "a failed probe writes no type");
    fill(cpu, FAKE_BUFFER, 0x18);
    check(call(cpu, "WPADGetInfoAsync", 0, FAKE_BUFFER, FAKE_CB) == 0xFFFFFFFFu, "info of a free channel is -1");
    wpad_retrace(1);
    check(deliver(cpu) == 0, "a failed info calls nothing back");
    check(filled(cpu, FAKE_BUFFER, 0x18), "a failed info writes nothing");

    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    check(call(cpu, "WPADProbe", 0, FAKE_OUT, 0) == 0, "probe of a connected channel is 0");
    check(mem_read32(cpu, FAKE_OUT) == WPAD_DEV_NUNCHUK, "probe reports the Nunchuk type");
    check(call(cpu, "WPADProbe", 0, 0, 0) == 0, "probe without a type pointer is 0");
    check(call(cpu, "WPADProbe", 1, FAKE_OUT, 0) == 0xFFFFFFFFu, "another channel stays free");
    check(call(cpu, "WPADGetInfoAsync", 0, FAKE_BUFFER, FAKE_CB) == 0, "info of a connected channel is 0");
    check(deliver(cpu) == 0, "the info callback waits for the next retrace");
    check(mem_read32(cpu, FAKE_BUFFER + 0x08) == 1, "the extension is reported attached");
    wpad_retrace(2);
    check(one_call(cpu, FAKE_CB, 0, 0), "the info callback is told (channel, 0) one retrace later");
    wpad_retrace(3);
    check(deliver(cpu) == 0, "the info callback runs once");
}

/** The pointer command takes effect one retrace after the request. */
static void test_dpd(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    check(call(cpu, "WPADControlDpd", 0, 3, FAKE_CB) == 0xFFFFFFFFu, "a free channel refuses the command");
    wpad_retrace(1);
    check(deliver(cpu) == 0, "a refused command calls nothing back");
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0, "a free channel's command is 0");

    wpad_force_connected(0, true, WPAD_DEV_CORE);
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0 && call(cpu, "WPADIsDpdEnabled", 0, 0, 0) == 0,
          "the pointer starts off");
    check(call(cpu, "WPADControlDpd", 0, 3, FAKE_CB) == 0, "command 3 is accepted");
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0 && call(cpu, "WPADIsDpdEnabled", 0, 0, 0) == 0,
          "before the next retrace the pointer is still off");
    check(deliver(cpu) == 0, "no callback before the next retrace");
    wpad_retrace(2);
    check(one_call(cpu, FAKE_CB, 0, 0), "the callback sees (channel, 0)");
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 3 && call(cpu, "WPADIsDpdEnabled", 0, 0, 0) == 1,
          "after the retrace the command is 3 and the pointer on");
    check(call(cpu, "WPADControlDpd", 0, 5, FAKE_CB) == 0, "command 5 is accepted");
    wpad_retrace(3);
    deliver(cpu);
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 5, "command 5 after completion");
    check(call(cpu, "WPADControlDpd", 0, 0, FAKE_CB) == 0, "command 0 is accepted");
    wpad_retrace(4);
    deliver(cpu);
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0 && call(cpu, "WPADIsDpdEnabled", 0, 0, 0) == 0,
          "command 0 turns the pointer off");
    call(cpu, "WPADControlDpd", 0, 3, FAKE_CB);
    wpad_retrace(5);
    deliver(cpu);
    wpad_set_connected(0, false, WPAD_DEV_CORE);
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0, "a disconnect turns the pointer off");
    check(call(cpu, "wpad_get_dpd_command", 4, 0, 0) == 0, "channel 4's command is 0");
    wpad_force_connected(1, true, WPAD_DEV_CORE);
    call(cpu, "WPADControlDpd", 1, 3, FAKE_CB);
    wpad_force_connected(1, false, WPAD_DEV_CORE);
    wpad_retrace(6);
    check(deliver(cpu) == 0, "a disconnect drops a pending command");
    check(call(cpu, "wpad_get_dpd_command", 1, 0, 0) == 0, "the dropped command never takes effect");
}

/** Balance Board placeholders, BLC and the raw read sizes. */
static void test_placeholders_reads(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    const char* wbc[6] = {"WBCSetupCalibration", "WBCGetCalibrationStatus", "WBCGetBatteryLevel", "WBCRead",
                          "WBCSetZEROPoint",     "WBCGetTGCWeight"};
    for (u32 i = 0; i < 6u; i++) {
        fill(cpu, FAKE_BUFFER, 0x40);
        const u32 result = call(cpu, wbc[i], FAKE_BUFFER, FAKE_BUFFER + 0x10, FAKE_BUFFER + 0x20);
        check(result == (i < 3u ? 0u : 0xFFFFFFFFu), "the placeholders return 0, 0, 0, -1, -1, -1");
        check(filled(cpu, FAKE_BUFFER, 0x40), "a placeholder leaves guest memory unchanged");
    }
    check(call(cpu, "WPADControlBLC", 0, 1, FAKE_CB) == 0xFFFFFFFFu, "BLC on a free channel is -1");
    wpad_retrace(1);
    check(deliver(cpu) == 0, "a refused BLC calls nothing back");
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    check(call(cpu, "WPADControlBLC", 0, 1, FAKE_CB) == 0, "BLC on a connected channel is 0");
    check(deliver(cpu) == 0, "the BLC callback waits for the next retrace");
    wpad_retrace(2);
    check(one_call(cpu, FAKE_CB, 0, 0), "the BLC callback sees (channel, 0) one retrace later");

    WpadRaw raw;
    memset(&raw, 0x11, sizeof(raw));
    raw.error = 0;
    wpad_set_raw(0, &raw);
    const u32 formats[3] = {1, 4, 7};
    const u32 sizes[3] = {WPAD_CORE_SIZE, WPAD_NUNCHUK_SIZE, WPAD_CLASSIC_SIZE};
    const u32 devices[3] = {WPAD_DEV_CORE, WPAD_DEV_NUNCHUK, WPAD_DEV_CLASSIC};
    for (u32 i = 0; i < 3u; i++) {
        wpad_force_connected(0, true, devices[i]);
        check(call(cpu, "WPADSetDataFormat", 0, formats[i], 0) == 0, "the data format is accepted");
        check(call(cpu, "WPADGetDataFormat", 0, 0, 0) == formats[i], "the data format is kept");
        wpad_store_sample(0);
        u8 expect[WPAD_RAW_MAX];
        check(wpad_encode(&raw, devices[i], formats[i], expect) == sizes[i], "the public size of the format");
        fill(cpu, FAKE_BUFFER, 0x80);
        check(call(cpu, "WPADRead", 0, FAKE_BUFFER, 0) == 0, "the read returns");
        bool same = true;
        for (u32 b = 0; b < sizes[i]; b++)
            same = same && mem_read8(cpu, FAKE_BUFFER + b) == expect[b];
        check(same, "the read copies the record of the format");
        check(mem_read8(cpu, FAKE_BUFFER + 0x28) == devices[i], "the record carries the device type");
        check(filled(cpu, FAKE_BUFFER + sizes[i], 0x80 - sizes[i]), "nothing past the public size is written");
    }
    raw.error = -2;
    wpad_set_raw(0, &raw);
    const u32 error_formats[2] = {4, 7};
    for (u32 i = 0; i < 2u; i++) {
        call(cpu, "WPADSetDataFormat", 0, error_formats[i], 0);
        wpad_store_sample(0);
        fill(cpu, FAKE_BUFFER, 0x80);
        call(cpu, "WPADRead", 0, FAKE_BUFFER, 0);
        check(mem_read8(cpu, FAKE_BUFFER + 0x29) == 0xFEu, "an error sample carries its error byte");
        check(filled(cpu, FAKE_BUFFER + WPAD_CORE_SIZE, 0x80 - WPAD_CORE_SIZE),
              "an error sample is copied with the core size, the rest of the buffer unchanged");
    }
    wpad_set_raw(0, NULL);
}

/** Speaker packets are accepted at the speaker's rate while it is on. */
static void test_speaker(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    cpu->timebase = START_TB;
    fill(cpu, FAKE_BUFFER, 20);
    check(call(cpu, "WPADSendStreamData", 0, FAKE_BUFFER, 20) == 0xFFFFFFFFu, "the speaker starts off");
    check(call(cpu, "WPADControlSpeaker", 0, 1, FAKE_CB) == 0, "the speaker turns on");
    check(call(cpu, "WPADControlSpeaker", 0, 1, FAKE_CB) == (u32)WPAD_BUSY,
          "a second command while one is pending is busy");
    wpad_retrace(1);
    check(one_call(cpu, FAKE_CB, 0, 0), "the speaker callback sees (channel, 0)");
    check(call(cpu, "WPADIsSpeakerEnabled", 0, 0, 0) == 1, "the speaker is on");
    const u32 seconds = 10;
    u32 accepted = 0, refused = 0;
    for (u32 ms = 0; ms < seconds * 1000u; ms++) {
        cpu->timebase += MS_TICKS;
        const u32 r = call(cpu, "WPADSendStreamData", 0, FAKE_BUFFER, 20);
        if (r == 0)
            accepted++;
        else if (r == (u32)WPAD_BUSY)
            refused++;
    }
    check(accepted >= 150u * seconds - 2u && accepted <= 150u * seconds + 5u, "about 150 packets per second");
    check(accepted + refused == seconds * 1000u, "every other send is busy");
    check(call(cpu, "WPADControlSpeaker", 0, 0, FAKE_CB) == 0, "the speaker turns off");
    wpad_retrace(2);
    deliver(cpu);
    bool off = true;
    for (u32 ms = 0; ms < 100u; ms++) {
        cpu->timebase += MS_TICKS;
        off = off && call(cpu, "WPADSendStreamData", 0, FAKE_BUFFER, 20) == 0xFFFFFFFFu;
    }
    check(off, "with the speaker off every send is -1");
}

/** Returns how many of the last delivered calls went to fn with first argument a0. */
static u32 calls_to(u32 n, u32 fn, u32 a0) {
    u32 k = 0;
    for (u32 i = 0; i < n && i < CALLS_MAX; i++)
        if (g_calls[i].fn == fn && g_calls[i].args[0] == a0)
            k++;
    return k;
}

/** A save-config request is bound to no controller: a channel-0 disconnect does not drop its callback. */
static void test_save_config(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    check(call(cpu, "WPADSaveConfig", FAKE_CB, 0, 0) == 1, "save config returns true");
    check(deliver(cpu) == 0, "the save-config callback waits for the next retrace");
    wpad_set_connected(0, false, WPAD_DEV_NUNCHUK);
    deliver(cpu);
    wpad_retrace(1);
    check(one_call(cpu, FAKE_CB, 0, 0), "a channel-0 disconnect keeps the save-config callback (0, 0)");
    check(call(cpu, "WPADSaveConfig", FAKE_CB, 0, 0) == 1, "save config without a controller returns true");
    wpad_retrace(2);
    check(one_call(cpu, FAKE_CB, 0, 0), "save config without a controller calls back (0, 0)");
}

/** Simple sync finds nothing: the callback, when set, is told (finished 1, found 0) one retrace later. */
static void test_simple_sync(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    check(call(cpu, "WPADStartFastSimpleSync", 0, 0, 0) == 1, "simple sync starts with no callback");
    wpad_retrace(1);
    check(deliver(cpu) == 0, "no simple-sync callback set, nothing called");
    check(call(cpu, "WPADSetSimpleSyncCallback", FAKE_SYNC_CB, 0, 0) == 0, "no previous simple-sync callback");
    check(call(cpu, "WPADStartFastSimpleSync", 0, 0, 0) == 1, "simple sync start returns true");
    check(deliver(cpu) == 0, "the simple-sync callback waits for the next retrace");
    wpad_retrace(2);
    check(one_call(cpu, FAKE_SYNC_CB, 1, 0), "simple sync start: callback (finished, none found)");
    check(call(cpu, "WPADStopSimpleSync", 0, 0, 0) == 1, "simple sync stop returns true");
    wpad_retrace(3);
    check(one_call(cpu, FAKE_SYNC_CB, 1, 0), "simple sync stop: callback (finished, none found)");
    check(call(cpu, "WPADSetSimpleSyncCallback", 0, 0, 0) == FAKE_SYNC_CB, "the previous simple-sync callback");
}

/** A channel outside 0..3: -1 from every function with a result, except the boolean getters and two others (0). */
static void test_bad_channel(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    const char* setters[3] = {"WPADSetSamplingCallback", "WPADSetConnectCallback", "WPADSetExtensionCallback"};
    for (u32 i = 0; i < 3u; i++)
        check(call(cpu, setters[i], BAD_CHANNEL, FAKE_CB, 0) == 0xFFFFFFFFu, "a callback setter returns -1");
    check(call(cpu, "WPADSetSamplingCallback", BAD_CHANNEL, 0, 0) == 0xFFFFFFFFu, "nothing was stored");
    check(call(cpu, "WPADGetDataFormat", BAD_CHANNEL, 0, 0) == 0xFFFFFFFFu, "data format getter returns -1");
    check(call(cpu, "WPADSetDataFormat", BAD_CHANNEL, 1, 0) == 0xFFFFFFFFu, "data format setter returns -1");
    check(call(cpu, "WPADProbe", BAD_CHANNEL, 0, 0) == 0xFFFFFFFFu, "probe returns -1");
    check(call(cpu, "WPADIsDpdEnabled", BAD_CHANNEL, 0, 0) == 0, "pointer-enabled getter returns false");
    check(call(cpu, "WPADIsSpeakerEnabled", BAD_CHANNEL, 0, 0) == 0, "speaker-enabled getter returns false");
    check(call(cpu, "WPADCanSendStreamData", BAD_CHANNEL, 0, 0) == 0, "can-send getter returns false");
    check(call(cpu, "wpad_get_dpd_command", BAD_CHANNEL, 0, 0) == 0, "pointer command getter returns 0");
    check(call(cpu, "WPADGetRadioSensitivity", BAD_CHANNEL, 0, 0) == 0, "radio getter returns 0");
    fill(cpu, FAKE_OUT, 8);
    call(cpu, "WPADGetAccGravityUnit", BAD_CHANNEL, 0, FAKE_OUT);
    check(filled(cpu, FAKE_OUT, 8), "the gravity unit getter writes nothing for a channel outside 0..3");
    call(cpu, "WPADGetAccGravityUnit", 0, 0, FAKE_OUT);
    check(mem_read16(cpu, FAKE_OUT) == 100 && mem_read16(cpu, FAKE_OUT + 4) == 100,
          "the gravity unit getter writes 100 counts per axis for channel 0");
    check(call(cpu, "WPADGetDataFormat", 0, 0, 0) == 0, "a free channel's stored format is still returned");
}

/** A full request queue: busy, nothing changes, and the speaker is not left pending. */
static void test_queue_full(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    for (u32 i = 0; i < REQUESTS_MAX; i++)
        check(call(cpu, "WPADControlBLC", 0, 0, 0) == 0, "a request fits in the queue");
    check(call(cpu, "WPADControlSpeaker", 0, 1, FAKE_CB) == (u32)WPAD_BUSY,
          "speaker command with a full queue is busy");
    check(call(cpu, "WPADIsSpeakerEnabled", 0, 0, 0) == 0, "a busy speaker command changes nothing");
    check(call(cpu, "WPADControlDpd", 0, 3, FAKE_CB) == (u32)WPAD_BUSY, "pointer command with a full queue is busy");
    fill(cpu, FAKE_BUFFER, 0x18);
    check(call(cpu, "WPADGetInfoAsync", 0, FAKE_BUFFER, FAKE_CB) == (u32)WPAD_BUSY, "info with a full queue is busy");
    check(filled(cpu, FAKE_BUFFER, 0x18), "a busy info request writes nothing");
    check(call(cpu, "WPADControlBLC", 0, 0, FAKE_CB) == (u32)WPAD_BUSY, "BLC with a full queue is busy");
    wpad_retrace(1);
    check(deliver(cpu) == 0, "requests without a callback call nothing; busy requests were not queued");
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0, "the busy pointer command never takes effect");
    check(call(cpu, "WPADControlSpeaker", 0, 1, FAKE_CB) == 0, "after the retrace the speaker command is accepted");
    wpad_retrace(2);
    check(one_call(cpu, FAKE_CB, 0, 0), "the accepted speaker command calls back");
    check(call(cpu, "WPADControlSpeaker", 0, 4, FAKE_CB) == 0, "the speaker is not left pending");
}

/** A full event queue: a sampling and a request callback it refuses are each counted as lost. */
static void test_events_full(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    call(cpu, "WPADSetSamplingCallback", 0, FAKE_SAMPLING_CB, 0);
    u64 sampling = 9, requests = 9;
    wpad_callbacks_lost(&sampling, &requests);
    check(sampling == 0 && requests == 0, "nothing is lost after a start");
    u32 filled_events = 0;
    while (events_post_owned(FAKE_CB2, NULL, 0, FILLER_OWNER))
        filled_events++;
    check(filled_events > 0, "the event queue fills");
    wpad_sample_tick(cpu);
    check(call(cpu, "WPADControlDpd", 0, 3, FAKE_CB) == 0, "the request queue still has room");
    wpad_retrace(1);
    wpad_callbacks_lost(&sampling, &requests);
    check(sampling == 1, "a refused sampling callback is counted");
    check(requests == 1, "a refused request callback is counted");
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 3, "the request completes although its callback is lost");
    check(events_cancel_owned(FILLER_OWNER) == filled_events, "the filler events are removed");
    check(deliver(cpu) == 0, "nothing else was queued");
    wpad_sample_tick(cpu);
    check(one_call_args(cpu, FAKE_SAMPLING_CB, 1, 0), "with room again the sampling callback is queued");
    wpad_callbacks_lost(&sampling, &requests);
    check(sampling == 1 && requests == 1, "the counts stay");
    start(NULL);
    wpad_callbacks_lost(&sampling, &requests);
    check(sampling == 0 && requests == 0, "a new start clears the counts");
}

/** A disconnect removes the channel's queued sampling and request callbacks, and only that channel's. */
static void test_disconnect_cancels(CPUState* cpu) {
    start(NULL);
    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    wpad_force_connected(1, true, WPAD_DEV_NUNCHUK);
    call(cpu, "WPADSetSamplingCallback", 0, FAKE_SAMPLING_CB, 0);
    call(cpu, "WPADSetSamplingCallback", 1, FAKE_SAMPLING_CB1, 0);
    call(cpu, "WPADSetConnectCallback", 0, FAKE_CONNECT_CB0, 0);
    deliver(cpu);
    call(cpu, "WPADControlDpd", 0, 3, FAKE_CB);
    call(cpu, "WPADControlDpd", 1, 3, FAKE_CB2);
    wpad_retrace(1);
    wpad_sample_tick(cpu);
    wpad_sample_tick(cpu);
    wpad_set_connected(0, false, WPAD_DEV_NUNCHUK);
    const u32 n = deliver(cpu);
    check(calls_to(n, FAKE_SAMPLING_CB, 0) == 0, "channel 0's queued samples are removed at its disconnect");
    check(calls_to(n, FAKE_CB, 0) == 0, "channel 0's queued request callback is removed at its disconnect");
    check(calls_to(n, FAKE_SAMPLING_CB1, 1) == 2, "channel 1's queued samples stay");
    check(calls_to(n, FAKE_CB2, 1) == 1, "channel 1's queued request callback stays");
    check(calls_to(n, FAKE_CONNECT_CB0, 0) == 1 && n == 4, "only the disconnect callback is added");
    bool told = false;
    for (u32 i = 0; i < n && i < CALLS_MAX; i++)
        told = told || (g_calls[i].fn == FAKE_CONNECT_CB0 && g_calls[i].args[1] == 0xFFFFFFFFu);
    check(told, "the connect callback is told (0, -1)");
    wpad_sample_tick(cpu);
    const u32 m = deliver(cpu);
    check(m == 1 && calls_to(m, FAKE_SAMPLING_CB1, 1) == 1, "a disconnected channel is not sampled");
}

/** Controller settings: strict numbers, and a report of each one set that has no effect in the mode. */
static void test_settings(CPUState* cpu) {
    u32 v = 7;
    const char* bad[] = {"", " 100", "+100", "-0", "100 ", "1e2", "0x64", "1000000000", "59", "401"};
    for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        check(!wpad_parse_unsigned(bad[i], 60, 400, &v) && v == 7, "a malformed or out-of-range number is refused");
    check(wpad_parse_unsigned("060", 60, 400, &v) && v == 60, "leading zeros are digits");
    check(wpad_parse_unsigned("400", 60, 400, &v) && v == 400, "the upper bound is accepted");
    s16 r[3] = {9, 9, 9};
    const char* bad_rest[] = {"",        "1,2",      "1,2,3,4", "1, 2,3", " 1,2,3",  "1,2,3 ", "+1,2,3",
                              "512,0,0", "0,-512,0", "1,,3",    "-,2,3",  "--1,2,3", "1;2;3",  "1,2,"};
    for (u32 i = 0; i < sizeof(bad_rest) / sizeof(bad_rest[0]); i++)
        check(!wpad_parse_rest(bad_rest[i], r) && r[0] == 9 && r[1] == 9 && r[2] == 9, "a malformed rest is refused");
    check(wpad_parse_rest("-511,0,511", r) && r[0] == -511 && r[1] == 0 && r[2] == 511, "a rest within range parses");

    setenv("ALCHEMILLA_WPAD_RATE", " 200", 1);
    setenv("ALCHEMILLA_WPAD_STATUS", "-0", 1);
    setenv("ALCHEMILLA_WPAD_REST", "1, 2,3", 1);
    start(NULL);
    check(wpad_sample_period() == TIMERS_TIMEBASE_HZ / 100u, "a rate with a blank falls back to 100");
    call(cpu, "WPADInit", 0, 0, 0);
    check(call(cpu, "WPADGetStatus", 0, 0, 0) == 3, "a status of -0 falls back to 3");
    WpadRaw raw;
    wpad_script_raw(0, &raw);
    check(raw.acc[0] == 0 && raw.acc[1] == 0 && raw.acc[2] == 100, "a rest with a blank falls back to 0,0,100");
    setenv("ALCHEMILLA_WPAD_RATE", "200", 1);
    setenv("ALCHEMILLA_WPAD_STATUS", "5", 1);
    setenv("ALCHEMILLA_WPAD_REST", "-5,6,-7", 1);
    start(NULL);
    check(wpad_sample_period() == TIMERS_TIMEBASE_HZ / 200u, "a rate of 200 is used");
    call(cpu, "WPADInit", 0, 0, 0);
    check(call(cpu, "WPADGetStatus", 0, 0, 0) == 5, "a status of 5 is used");
    wpad_script_raw(0, &raw);
    check(raw.acc[0] == -5 && raw.acc[1] == 6 && raw.acc[2] == -7 && raw.ext_acc[2] == -7, "a rest of -5,6,-7 is used");
    check(wpad_report_ignored_settings(WPAD_MODE_NATIVE_KPAD) == 1,
          "of three settings set, native KPAD ignores the rest");
    unsetenv("ALCHEMILLA_WPAD_RATE");
    unsetenv("ALCHEMILLA_WPAD_STATUS");
    setenv("ALCHEMILLA_WPAD_REST", "", 1);
    check(wpad_report_ignored_settings(WPAD_MODE_NATIVE_KPAD) == 0, "unset or empty settings are not reported");
    unsetenv("ALCHEMILLA_WPAD_REST");
    const char* all[] = {"ALCHEMILLA_WPAD_LOG",    "ALCHEMILLA_WPAD_RATE", "ALCHEMILLA_WPAD_STATUS",
                         "ALCHEMILLA_WPAD_DEVICE", "ALCHEMILLA_WPAD_REST", "ALCHEMILLA_KPAD_LOG"};
    for (u32 i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        setenv(all[i], "1", 1);
    check(wpad_report_ignored_settings(WPAD_MODE_GAME_KPAD) == 1, "game-KPAD mode ignores the KPAD log");
    check(wpad_report_ignored_settings(WPAD_MODE_NATIVE_KPAD) == 1, "native KPAD ignores the rest");
    for (u32 i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        unsetenv(all[i]);
}

/** Polls the timers at tb with interrupts enabled. */
static void poll_at(CPUState* cpu, u64 tb) {
    cpu->timebase = tb;
    cpu->msr |= PPC_MSR_EE;
    if (cpu->timebase >= g_timers_due)
        timers_poll(cpu);
}

/** Runs a hooked function whose original runs, returning through the return trap when it is watched. */
static void run_original(CPUState* cpu, u32 address, u32 a0, u32 a1) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    check(!hooks_dispatch(cpu, address), "the original still runs");
    cpu->pc = cpu->lr;
    if (cpu->lr == HOOKS_RETURN_TRAP)
        check(hooks_return(cpu), "the watched return completes");
    check(cpu->pc == FAKE_CALLER, "the original returns to its caller");
}

static const PadScript* g_expected_script;
static u64 g_host_samples;
static bool g_host_same;
static KpadHostSample g_host_last;
static u64 g_host_retrace;

/**
 * The sink's sample function: the script's host sample must be what native WPAD gave before the host input layer: the
 * controller at rest (pointer off, acceleration (0, -1, 0) on the Remote and the Nunchuk, distance 1) with the script's
 * buttons of the retrace and the channel's device type.
 */
static void capture_sample(u32 channel, const KpadHostSample* host, bool pointer_on) {
    (void)pointer_on;
    g_host_samples++;
    g_host_last = *host;
    g_host_retrace = timers_retraces();
    if (!g_expected_script)
        return;
    const KpadHostSample* h = host;
    const u16 held = (u16)pad_script_buttons(g_expected_script, timers_retraces());
    g_host_same = g_host_same && channel == 0 && h->device_type == WPAD_DEV_NUNCHUK && h->buttons == held &&
                  h->error == 0 && !h->pointer && !h->direct && h->pos[0] == 0.0f && h->pos[1] == 0.0f &&
                  h->roll == 0.0f && h->dist == 1.0f && h->acc[0] == 0.0f && h->acc[1] == -1.0f && h->acc[2] == 0.0f &&
                  h->ext_acc[0] == 0.0f && h->ext_acc[1] == -1.0f && h->ext_acc[2] == 0.0f && h->stick[0] == 0.0f &&
                  h->stick[1] == 0.0f && h->classic_buttons == 0 && h->classic_left[0] == 0.0f &&
                  h->classic_left[1] == 0.0f && h->classic_right[0] == 0.0f && h->classic_right[1] == 0.0f &&
                  h->classic_trigger[0] == 0.0f && h->classic_trigger[1] == 0.0f;
}

static const WpadKpadSink g_capture_sink = {NULL, capture_sample, NULL};

/**
 * The script controller in game-KPAD mode holds what each existing script holds per retrace, and the host sample of
 * each sample is the one of the script path before the host input layer.
 */
static void test_script(CPUState* cpu, const char* text) {
    PadScript script;
    check(pad_parse_script(text, &script), "the script parses");
    start(text);
    g_expected_script = &script;
    g_host_samples = 0;
    g_host_same = true;
    wpad_set_kpad_sink(&g_capture_sink);
    mem_write32(cpu, FAKE_COUNT, 0);
    mem_write32(cpu, FAKE_PRE_SLOT, 0);
    mem_write32(cpu, FAKE_POST_SLOT, 0);
    mem_write32(cpu, PREV_INTERRUPT_MASK, 0);
    mem_write32(cpu, CURRENT_INTERRUPT_MASK, 0);
    check(timers_watch_vi_init(&g_map), "VIInit is watched");
    cpu->timebase = START_TB;
    run_original(cpu, addr("VIInit"), 0, 0);
    call(cpu, "WPADInit", 0, 0, 0);
    call(cpu, "WPADSetSamplingCallback", 0, FAKE_SAMPLING_CB, 0);
    deliver(cpu);
    run_original(cpu, addr("KPADSetConnectCallback"), 1, FAKE_KPAD_CB);
    check(wpad_connect_callback(0) == 0 && deliver(cpu) == 0, "another channel's registration connects nothing");
    call(cpu, "WPADSetConnectCallback", 0, FAKE_KPAD_CB, 0);
    run_original(cpu, addr("KPADSetConnectCallback"), 0, FAKE_KPAD_CB);
    check(one_call(cpu, FAKE_KPAD_CB, 0, 0), "the script controller connects at the registration's return");
    check(call(cpu, "WPADProbe", 0, FAKE_OUT, 0) == 0 && mem_read32(cpu, FAKE_OUT) == WPAD_DEV_NUNCHUK,
          "the script controller has a Nunchuk");
    run_original(cpu, addr("KPADSetConnectCallback"), 0, FAKE_KPAD_CB);
    check(deliver(cpu) == 0, "a second registration connects nothing more");

    const u64 last = script.steps[script.count - 1u].retrace + 30u;
    const u64 period = wpad_sample_period();
    check(period == TIMERS_TIMEBASE_HZ / 100u, "the default sampling rate is 100 per second");
    u64 samples = 0;
    u64 pressed = 0;
    bool any_press = false;
    for (u32 i = 0; i < script.count; i++)
        any_press = any_press || script.steps[i].buttons != 0;
    bool same = true;
    u64 tb = cpu->timebase;
    const u64 first = timers_retraces();
    while (timers_retraces() <= last || timers_retraces() < first + 100u) {
        tb += period / 4u;
        poll_at(cpu, tb);
        const u32 n = deliver(cpu);
        for (u32 i = 0; i < n && i < CALLS_MAX; i++) {
            if (g_calls[i].fn != FAKE_SAMPLING_CB)
                continue;
            samples++;
            call(cpu, "WPADRead", 0, FAKE_BUFFER, 0);
            const u16 held = (u16)pad_script_buttons(&script, timers_retraces());
            same = same && mem_read16(cpu, FAKE_BUFFER) == held && g_calls[i].args[0] == 0;
            if (held)
                pressed++;
        }
    }
    check(samples > 0, "samples are taken");
    check(any_press == (pressed > 0), "the script's presses are sampled");
    check(same, "each sample holds the script's buttons of its retrace");
    check(g_host_samples == samples && g_host_same,
          "each host sample is the script controller at rest with its buttons");
    wpad_set_kpad_sink(NULL);
    g_expected_script = NULL;
    const double per_retrace = (double)samples / (double)(timers_retraces() - first);
    if (getenv("WPAD_TEST_VERBOSE"))
        printf("%s: %llu samples (%llu pressed) over %llu retraces\n", text, (unsigned long long)samples,
               (unsigned long long)pressed, (unsigned long long)(timers_retraces() - first));
    check(per_retrace > 1.6 && per_retrace < 1.75, "about 100 samples per second against 59.94 retraces");
    u64 handled = 0, skipped = 0;
    timers_clock_counts(&handled, &skipped);
    check(handled >= samples && skipped == 0, "the sampling clock counts each period it handled, none skipped");
    poll_at(cpu, tb + period * 20u);
    u64 handled2 = 0, skipped2 = 0;
    timers_clock_counts(&handled2, &skipped2);
    check(handled2 == handled + 1u && skipped2 > 0u, "a poll far behind handles one period and counts the skipped");
}

/** Starts the clock and the script controller as test_script does, without the KPAD registration. */
static void start_clock(CPUState* cpu) {
    mem_write32(cpu, FAKE_COUNT, 0);
    mem_write32(cpu, FAKE_PRE_SLOT, 0);
    mem_write32(cpu, FAKE_POST_SLOT, 0);
    mem_write32(cpu, PREV_INTERRUPT_MASK, 0);
    mem_write32(cpu, CURRENT_INTERRUPT_MASK, 0);
    check(timers_watch_vi_init(&g_map), "VIInit is watched");
    cpu->timebase = START_TB;
    run_original(cpu, addr("VIInit"), 0, 0);
    call(cpu, "WPADInit", 0, 0, 0);
    deliver(cpu);
}

/** The script's optional items reach the host sample; an extension item changes the device type with a callback. */
static void test_script_items(CPUState* cpu) {
    const u64 b = timers_retraces() + 10u;
    char text[160];
    snprintf(text, sizeof(text), "%llu:800,%llu:ptr=0.25/-0.5,%llu:ext=classic,%llu:ptr=off,%llu:0",
             (unsigned long long)b + 2u, (unsigned long long)b + 5u, (unsigned long long)b + 8u,
             (unsigned long long)b + 12u, (unsigned long long)b + 14u);
    start(text);
    start_clock(cpu);
    call(cpu, "WPADSetExtensionCallback", 0, FAKE_CB2, 0);
    deliver(cpu);
    wpad_set_kpad_sink(&g_capture_sink);
    check(wpad_script_connect(), "the script controller connects");
    deliver(cpu);
    const u64 period = wpad_sample_period();
    u64 tb = cpu->timebase;
    bool pointer_ok = true;
    u32 pointer_samples = 0;
    u32 extension_calls = 0;
    u32 classic_from = 0;
    while (timers_retraces() < b + 20u) {
        tb += period / 4u;
        const u64 before = g_host_samples;
        poll_at(cpu, tb);
        const u32 n = deliver(cpu);
        for (u32 i = 0; i < n && i < CALLS_MAX; i++)
            if (g_calls[i].fn == FAKE_CB2 && g_calls[i].args[0] == 0 && g_calls[i].args[1] == WPAD_DEV_CLASSIC)
                extension_calls++;
        if (g_host_samples == before)
            continue;
        const u64 r = g_host_retrace - b;
        const bool want = r >= 5u && r < 12u;
        pointer_samples += want ? 1u : 0u;
        pointer_ok = pointer_ok && g_host_last.pointer == want &&
                     (!want || (g_host_last.pos[0] == 0.25f && g_host_last.pos[1] == -0.5f));
        if (!classic_from && g_host_last.device_type == WPAD_DEV_CLASSIC)
            classic_from = (u32)r;
    }
    check(pointer_ok && pointer_samples > 7u, "the pointer item is on from its retrace to the pointer-off item");
    check(extension_calls == 1 && classic_from == 8u, "the extension item changes the device type at its retrace");
    check(call(cpu, "WPADProbe", 0, FAKE_OUT, 0) == 0 && mem_read32(cpu, FAKE_OUT) == WPAD_DEV_CLASSIC,
          "probe reports the Classic Controller");
    wpad_set_kpad_sink(NULL);
}

/** Writes a verified map naming the encoder at its fake address (or a wrong one) into path. */
static bool write_verified(const char* path, u32 address) {
    FILE* f = fopen(path, "w");
    if (!f)
        return false;
    fprintf(f, "%08x 4 WENCGetEncodeData\n", address);
    return fclose(f) == 0;
}

/** Returns how often needle stands in text. */
static u32 count_of(const char* text, const char* needle) {
    u32 n = 0;
    for (const char* p = strstr(text, needle); p; p = strstr(p + 1, needle))
        n++;
    return n;
}

/** Starts native WPAD under native KPAD with script (NULL for none) and returns its host input layer. */
static HostInput* start_native(CPUState* cpu, const char* script) {
    fill_map(NULL);
    hooks_init(&g_map);
    timers_hooks_init(&g_map);
    events_set_runner(record_call);
    deliver(cpu);
    check(wpad_hooks_init(&g_map, script, WPAD_MODE_NATIVE_KPAD), "native WPAD starts under native KPAD");
    return wpad_host_input();
}

/** Sends stderr to a temporary file until capture_end; returns what capture_end needs. */
static int capture_begin(void) {
    fflush(stderr);
    const int saved = dup(2);
    FILE* file = tmpfile();
    if (saved < 0 || !file || dup2(fileno(file), 2) < 0)
        exit(2);
    fclose(file);
    return saved;
}

/** Restores stderr and gives the captured text. */
static void capture_end(int saved, char* text, size_t size) {
    fflush(stderr);
    const off_t end = lseek(2, 0, SEEK_END);
    lseek(2, 0, SEEK_SET);
    const ssize_t n = end > 0 ? read(2, text, (size_t)end < size ? (size_t)end : size - 1u) : 0;
    text[n > 0 ? n : 0] = 0;
    dup2(saved, 2);
    close(saved);
}

/** Gives the text of the native WPAD report. */
static void report_text(char* text, size_t size) {
    fflush(stdout);
    const int saved = dup(1);
    FILE* file = tmpfile();
    if (saved < 0 || !file || dup2(fileno(file), 1) < 0)
        exit(2);
    wpad_report();
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    rewind(file);
    const size_t n = fread(text, 1, size - 1u, file);
    text[n] = 0;
    fclose(file);
}

/** Calls the observed encoder with count samples of the PCM in guest memory into FAKE_BUFFER. */
static void encode(CPUState* cpu, u32 count) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = 0;
    cpu->gpr[4] = 1u;
    cpu->gpr[5] = FAKE_PCM;
    cpu->gpr[6] = count;
    cpu->gpr[7] = FAKE_BUFFER;
    check(!hooks_dispatch(cpu, addr("WENCGetEncodeData")), "the encoder itself still runs");
}

/** Encodes a packet and sends it, 7 ms after the previous one. */
static void encode_and_send(CPUState* cpu) {
    cpu->timebase += MS_TICKS * 7u;
    encode(cpu, TAP_SAMPLES);
    check(call(cpu, "WPADSendStreamData", 0, FAKE_BUFFER, TAP_SAMPLES / 2u) == 0, "the packet is accepted");
}

/** Returns whether frames of stereo samples are all 0. */
static bool silent(const s16* block, u32 frames) {
    for (u32 i = 0; i < frames * 2u; i++)
        if (block[i])
            return false;
    return true;
}

/** The observed encoder's PCM is queued at an accepted send of its buffer and mixed into the output. */
static void test_speaker_tap(CPUState* cpu) {
    char dir[] = "/tmp/alchemilla-wpad-test-XXXXXX";
    if (!mkdtemp(dir)) {
        test_fail("a scratch folder");
        return;
    }
    char path[128];
    snprintf(path, sizeof(path), "%s/verified.map", dir);
    start_native(cpu, NULL);
    check(write_verified(path, addr("WENCGetEncodeData") + 4u), "a verified map with another address");
    check(!wpad_speaker_tap_init(&g_map, path), "an encoder not in the verified map at the same address is refused");
    check(!hooks_has_handler(addr("WENCGetEncodeData")), "nothing is observed then");
    check(write_verified(path, addr("WENCGetEncodeData")), "a verified map");
    check(wpad_speaker_tap_init(&g_map, path), "the encoder is observed");
    check(!hooks_replaced(addr("WENCGetEncodeData")), "observed, not replaced");
    remove(path);
    check(!wpad_speaker_tap_init(&g_map, path), "a verified map that cannot be read is refused");
    rmdir(dir);

    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    cpu->timebase = START_TB;
    check(call(cpu, "WPADControlSpeaker", 0, 1, 0) == 0, "the speaker turns on");
    wpad_retrace(1);
    deliver(cpu);
    wpad_speaker_set_live(true);
    for (u32 i = 0; i < TAP_SAMPLES; i++)
        mem_write16(cpu, FAKE_PCM + i * 2u, (u16)TAP_LEVEL);
    for (u32 packet = 0; packet < 4u; packet++)
        encode_and_send(cpu);
    s16 block[MIX_FRAMES * 2u];
    memset(block, 0, sizeof(block));
    wpad_speaker_mix(block, MIX_FRAMES, MIX_RATE);
    const s16 expected = (s16)(TAP_LEVEL * 89 / 127);
    check(block[0] >= expected - 1 && block[0] <= expected + 1 && block[1] == block[0],
          "the encoder's PCM plays at the console volume's gain");

    check(call(cpu, "WPADControlSpeaker", 0, 2, 0) == 0, "mute is accepted");
    wpad_retrace(2);
    memset(block, 0, sizeof(block));
    wpad_speaker_mix(block, MIX_FRAMES, MIX_RATE);
    check(silent(block, MIX_FRAMES), "mute empties the queue");
    cpu->timebase += MS_TICKS * 100u;
    check(call(cpu, "WPADCanSendStreamData", 0, 0, 0) == 1 && call(cpu, "WPADIsSpeakerEnabled", 0, 0, 0) == 1,
          "muted, the game gets the same answers");
    encode_and_send(cpu);
    encode(cpu, 0);
    memset(block, 0, sizeof(block));
    wpad_speaker_mix(block, MIX_FRAMES, MIX_RATE);
    check(silent(block, MIX_FRAMES), "a muted packet is not played");
    check(call(cpu, "WPADControlSpeaker", 0, 3, 0) == 0, "unmute is accepted");
    wpad_retrace(3);
    cpu->timebase += MS_TICKS * 100u;
    for (u32 packet = 0; packet < 4u; packet++)
        encode_and_send(cpu);
    wpad_force_connected(0, false, WPAD_DEV_NUNCHUK);
    memset(block, 0, sizeof(block));
    wpad_speaker_mix(block, MIX_FRAMES, MIX_RATE);
    check(silent(block, MIX_FRAMES), "a disconnect empties the queue");
    static char report[8192];
    report_text(report, sizeof(report));
    if (getenv("WPAD_TEST_VERBOSE"))
        fputs(report, stdout);
    char muted[64];
    snprintf(muted, sizeof(muted), "40 muted (40 non-zero, peak %d), 0 underruns", TAP_LEVEL);
    check(strstr(report, muted) != NULL, "the muted packet is counted with its level, no underrun");
    check(strstr(report, "mute honoured") != NULL, "mute is honoured by default");
    check(strstr(report, "discarded (mute, off, disconnect)") != NULL && strstr(report, "320 samples queued") != NULL,
          "only unmuted packets are queued");
    check(strstr(report, "10 encoder calls seen (1 without samples), 9 sends paired, 0 unpaired") != NULL,
          "a call without samples is counted apart");
    check(strstr(report, " 0 refused guest pointers") != NULL, "and is not a refused guest pointer");
    wpad_speaker_set_live(false);
}

/** ALCHEMILLA_SPEAKER_MUTE=ignore: what the game sends to a muted speaker is played. */
static void test_speaker_mute_ignored(CPUState* cpu) {
    char dir[] = "/tmp/alchemilla-wpad-test-XXXXXX";
    if (!mkdtemp(dir)) {
        test_fail("a scratch folder");
        return;
    }
    char path[128];
    snprintf(path, sizeof(path), "%s/verified.map", dir);
    setenv("ALCHEMILLA_SPEAKER_MUTE", "ignore", 1);
    start_native(cpu, NULL);
    unsetenv("ALCHEMILLA_SPEAKER_MUTE");
    check(write_verified(path, addr("WENCGetEncodeData")) && wpad_speaker_tap_init(&g_map, path),
          "the encoder is observed");
    remove(path);
    rmdir(dir);

    deliver(cpu);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    cpu->timebase = START_TB;
    check(call(cpu, "WPADControlSpeaker", 0, 1, 0) == 0, "the speaker turns on");
    wpad_retrace(1);
    deliver(cpu);
    check(call(cpu, "WPADControlSpeaker", 0, 2, 0) == 0, "mute is accepted");
    wpad_retrace(2);
    wpad_speaker_set_live(true);
    for (u32 i = 0; i < TAP_SAMPLES; i++)
        mem_write16(cpu, FAKE_PCM + i * 2u, (u16)TAP_LEVEL);
    for (u32 packet = 0; packet < 4u; packet++)
        encode_and_send(cpu);
    s16 block[MIX_FRAMES * 2u];
    memset(block, 0, sizeof(block));
    wpad_speaker_mix(block, MIX_FRAMES, MIX_RATE);
    check(!silent(block, MIX_FRAMES), "ignored, a muted packet is played");
    static char report[8192];
    report_text(report, sizeof(report));
    check(strstr(report, "mute ignored") != NULL && strstr(report, "160 samples queued") != NULL &&
              strstr(report, "160 muted (160 non-zero") != NULL,
          "ignored, the report says so and counts both");
    wpad_speaker_set_live(false);
}

/** Makes one sampling period and returns how many callbacks it queued, which are delivered. */
static u32 tick(CPUState* cpu) {
    wpad_sample_tick(cpu);
    return deliver(cpu);
}

/** Returns the device type WPADProbe reports for channel 0, or -1 when it is not connected. */
static s32 probed(CPUState* cpu) {
    if (call(cpu, "WPADProbe", 0, FAKE_OUT, 0) != 0)
        return -1;
    return (s32)mem_read32(cpu, FAKE_OUT);
}

/** A channel follows the live devices: connect, extension change, disconnect, reconnect after WPADDisconnect. */
static void test_live(CPUState* cpu) {
    HostInput* in = start_native(cpu, NULL);
    call(cpu, "WPADSetConnectCallback", 0, FAKE_CONNECT_CB0, 0);
    call(cpu, "WPADSetExtensionCallback", 0, FAKE_CB2, 0);
    check(tick(cpu) == 0 && probed(cpu) == -1, "without a device nothing connects");
    host_input_set_live(in, true);
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_CONNECT_CB0 && g_calls[0].args[1] == 0,
          "a presented controller connects at the first sample");
    check(probed(cpu) == WPAD_DEV_NUNCHUK, "with a Nunchuk");
    host_input_pad_added(in, 7);
    check(tick(cpu) == 0 && probed(cpu) == WPAD_DEV_NUNCHUK, "adding a gamepad calls no extension callback");
    host_input_pad_removed(in, 7);
    check(tick(cpu) == 0 && probed(cpu) == WPAD_DEV_NUNCHUK, "nor does removing it");

    check(host_config_parse(&in->config, "[profile gamepad]\nextension = classic\n", NULL) == 0, "a Classic profile");
    host_input_pad_added(in, 7);
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_CB2 && g_calls[0].args[1] == WPAD_DEV_CLASSIC,
          "a device type change calls the extension callback");
    check(probed(cpu) == WPAD_DEV_CLASSIC, "and probe reports the new type");
    host_input_pad_removed(in, 7);
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_CB2 && g_calls[0].args[1] == WPAD_DEV_NUNCHUK, "and back");
    host_config_parse(&in->config, "[profile keyboard]\nchannel = 2\n", NULL);
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_CONNECT_CB0 && g_calls[0].args[1] == 0xFFFFFFFFu,
          "with no device left the channel disconnects");
    host_config_parse(&in->config, "[profile gamepad]\nextension = classic\n", NULL);
    check(tick(cpu) == 1 && g_calls[0].args[1] == 0, "and connects again when one returns");

    host_input_key(in, "Space", true);
    tick(cpu);
    call(cpu, "WPADDisconnect", 0, 0, 0);
    check(one_call(cpu, FAKE_CONNECT_CB0, 0, 0xFFFFFFFFu), "WPADDisconnect tells the connect callback");
    check(tick(cpu) == 0 && probed(cpu) == -1, "a button held through it does not reconnect");
    host_input_key(in, "Space", false);
    check(tick(cpu) == 0, "nor does a release");
    host_input_key(in, "Space", true);
    check(tick(cpu) == 1 && g_calls[0].args[1] == 0 && probed(cpu) == WPAD_DEV_NUNCHUK, "a press reconnects");
    host_input_key(in, "Space", false);
    tick(cpu);

    host_input_pad_added(in, 7);
    tick(cpu);
    call(cpu, "WPADDisconnect", 0, 0, 0);
    deliver(cpu);
    check(tick(cpu) == 0 && probed(cpu) == -1, "disconnected with a Classic gamepad");
    host_input_pad_button(in, 7, HOST_PAD_EAST, true);
    check(tick(cpu) == 1 && probed(cpu) == WPAD_DEV_CLASSIC, "a Classic button reconnects");
    host_input_pad_button(in, 7, HOST_PAD_EAST, false);
    tick(cpu);
    call(cpu, "WPADDisconnect", 0, 0, 0);
    deliver(cpu);
    host_input_pad_axis(in, 7, HOST_PAD_LTRIGGER, 1.0f);
    check(tick(cpu) == 1 && probed(cpu) == WPAD_DEV_CLASSIC, "so does the L button of a fully pulled trigger");
    static char report[8192];
    report_text(report, sizeof(report));
    check(strstr(report, " 4 presses,") != NULL, "every press is counted, the Classic Controller's included");
}

/** The motor reaches a gamepad unless rumble is off or a script drives the channel. */
static void test_rumble(CPUState* cpu) {
    static char report[8192];
    const char* configs[] = {"", "[profile gamepad]\nrumble = off\n"};
    for (u32 i = 0; i < 2u; i++) {
        HostInput* in = start_native(cpu, NULL);
        host_config_parse(&in->config, configs[i], NULL);
        host_input_set_live(in, true);
        host_input_pad_added(in, 7);
        tick(cpu);
        call(cpu, "WPADControlMotor", 0, 1, 0);
        for (u32 n = 0; n < 5u; n++)
            tick(cpu);
        check(host_input_pad_rumble(in, 0) == (i == 0), "the gamepad rumbles by default, not with rumble off");
        report_text(report, sizeof(report));
        check(strstr(report, " 5 motor-on samples") != NULL, "the motor-on samples are the same with it off");
        call(cpu, "WPADDisconnect", 0, 0, 0);
        deliver(cpu);
        tick(cpu);
        check(!host_input_pad_rumble(in, 0), "a disconnected channel's gamepad does not rumble");
    }
    HostInput* in = start_native(cpu, "0:0");
    host_input_set_live(in, true);
    host_input_pad_added(in, 7);
    check(wpad_script_connect(), "the script controller connects");
    deliver(cpu);
    call(cpu, "WPADControlMotor", 0, 1, 0);
    tick(cpu);
    report_text(report, sizeof(report));
    check(strstr(report, " 1 motor-on samples") != NULL && !host_input_pad_rumble(in, 0),
          "the script's motor never rumbles a gamepad");
}

/** The mouse's pointer counts as given to the game only while every condition holds. */
static void test_cursor(CPUState* cpu) {
    HostInput* in = start_native(cpu, NULL);
    host_input_set_live(in, true);
    check(!wpad_mouse_pointer_shown(), "not before the channel connects");
    tick(cpu);
    check(!wpad_mouse_pointer_shown(), "not while the pointer is off");
    call(cpu, "WPADControlDpd", 0, 3, 0);
    wpad_retrace(1);
    check(wpad_mouse_pointer_shown(), "with the pointer on, connected, the mouse its source");
    host_config_parse(&in->config, "[profile keyboard]\npointer = none\n", NULL);
    check(!wpad_mouse_pointer_shown(), "not when no present profile takes the mouse");
    host_config_parse(&in->config, "", NULL);
    call(cpu, "WPADDisconnect", 0, 0, 0);
    check(!wpad_mouse_pointer_shown(), "not when the channel disconnects");
    in = start_native(cpu, "0:0");
    host_input_set_live(in, true);
    wpad_script_connect();
    deliver(cpu);
    call(cpu, "WPADControlDpd", 0, 3, 0);
    wpad_retrace(1);
    check(!wpad_mouse_pointer_shown(), "not on the script's channel");
}

/** With an invalid script live devices drive channel 0 in the window mode; headless none connects. */
static void test_invalid_script(CPUState* cpu) {
    static char text[1024];
    int saved = capture_begin();
    HostInput* in = start_native(cpu, "zz");
    capture_end(saved, text, sizeof(text));
    check(strstr(text, "is not a script") && strstr(text, "live devices drive controller 1"),
          "the invalid script is reported");
    check(!wpad_script_connect(), "no script controller");
    tick(cpu);
    check(probed(cpu) == -1, "headless no controller connects");
    host_input_set_live(in, true);
    tick(cpu);
    check(probed(cpu) == WPAD_DEV_NUNCHUK, "in the window mode a live device drives channel 0");
}

/** Every invalid speaker setting is reported, empty values included. */
static void test_speaker_settings(CPUState* cpu) {
    static const struct {
        const char* name;
        const char* value;
        bool reported;
    } cases[] = {
        {"ALCHEMILLA_SPEAKER", "", true},
        {"ALCHEMILLA_SPEAKER", "2", true},
        {"ALCHEMILLA_SPEAKER", "0", false},
        {"ALCHEMILLA_SPEAKER", "1", false},
        {"ALCHEMILLA_SPEAKER_GAIN", "", true},
        {"ALCHEMILLA_SPEAKER_GAIN", "900", true},
        {"ALCHEMILLA_SPEAKER_GAIN", "50", false},
        {"ALCHEMILLA_SPEAKER_MUTE", "", true},
        {"ALCHEMILLA_SPEAKER_MUTE", "off", true},
        {"ALCHEMILLA_SPEAKER_MUTE", "honour", false},
        {"ALCHEMILLA_SPEAKER_MUTE", "ignore", false},
    };
    static char text[1024];
    for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setenv(cases[i].name, cases[i].value, 1);
        const int saved = capture_begin();
        start_native(cpu, NULL);
        capture_end(saved, text, sizeof(text));
        check((strstr(text, cases[i].name) != NULL) == cases[i].reported, "an invalid speaker setting is reported");
        report_text(text, sizeof(text));
        const bool ignored =
            strcmp(cases[i].name, "ALCHEMILLA_SPEAKER_MUTE") == 0 && strcmp(cases[i].value, "ignore") == 0;
        check(strstr(text, ignored ? "mute ignored" : "mute honoured") != NULL, "only ignore ignores mute");
        unsetenv(cases[i].name);
    }
}

/** Every invalid setting and the pad script are reported once at the start, in a fixed order. */
static void test_start_reports(void) {
    static const char* const names[] = {"ALCHEMILLA_WPAD_LOG",     "ALCHEMILLA_WPAD_RATE", "ALCHEMILLA_WPAD_DEVICE",
                                        "ALCHEMILLA_WPAD_STATUS",  "ALCHEMILLA_SPEAKER",   "ALCHEMILLA_SPEAKER_MUTE",
                                        "ALCHEMILLA_SPEAKER_GAIN", "ALCHEMILLA_WPAD_REST"};
    static const char* const order[] = {
        "ALCHEMILLA_WPAD_LOG=bad ",     "ALCHEMILLA_WPAD_RATE=bad ",    "ALCHEMILLA_WPAD_DEVICE=bad ",
        "ALCHEMILLA_WPAD_STATUS=bad ",  "ALCHEMILLA_PAD=bad ",          "ALCHEMILLA_SPEAKER=bad ",
        "ALCHEMILLA_SPEAKER_MUTE=bad ", "ALCHEMILLA_SPEAKER_GAIN=bad ", "ALCHEMILLA_WPAD_REST=bad "};
    static char text[4096];
    for (u32 i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        setenv(names[i], "bad", 1);
    const int saved = capture_begin();
    start("bad");
    capture_end(saved, text, sizeof(text));
    const char* p = text;
    bool ordered = true;
    for (u32 i = 0; i < sizeof(order) / sizeof(order[0]) && ordered; i++) {
        ordered = strncmp(p, order[i], strlen(order[i])) == 0;
        const char* end = strchr(p, '\n');
        p = end ? end + 1 : p + strlen(p);
    }
    check(ordered && !*p, "each invalid setting gives one line, in order");
    for (u32 i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        unsetenv(names[i]);
}

/** 8: the live evidence lines on stderr. */
static void test_evidence(CPUState* cpu) {
    static char text[4096];
    setenv("ALCHEMILLA_WPAD_LOG", "1", 1);
    HostInput* in = start_native(cpu, NULL);
    check(host_config_parse(&in->config, "", NULL) == 0, "the default bindings");
    const int saved = capture_begin();
    host_input_set_live(in, true);
    for (u32 i = 0; i < 20u; i++)
        tick(cpu);
    host_input_key(in, "Space", true);
    host_input_key(in, "Q", true);
    tick(cpu);
    tick(cpu);
    host_input_pad_added(in, 7);
    for (u32 i = 0; i < 20u; i++)
        tick(cpu);
    host_input_pad_removed(in, 7);
    in->config.active[0] = 1;
    for (u32 i = 0; i < 20u; i++)
        tick(cpu);
    host_config_parse(&in->config, "[profile keyboard]\nchannel = 2\n", NULL);
    tick(cpu);
    capture_end(saved, text, sizeof(text));
    check(count_of(text, "ch0 connected, profile keyboard, device type 1\n") == 2,
          "a connect and each change back to the keyboard profile");
    check(count_of(text, "ch0 connected, profile gamepad, device type 1\n") == 1, "one change to the gamepad profile");
    check(count_of(text, "ch0 disconnected, profile none, device type 1\n") == 1, "the disconnect");
    check(count_of(text, "ch0 buttons 2800, classic 0000\n") == 1, "each change of the live buttons, C and Z with it");
    check(count_of(text, "the named profile gamepad has no device") == 1, "the fallback of a named profile, once");

    in = start_native(cpu, "0:0");
    const int again = capture_begin();
    wpad_script_connect();
    for (u32 i = 0; i < 5u; i++)
        tick(cpu);
    capture_end(again, text, sizeof(text));
    check(count_of(text, "ch0 connected, profile script, device type 1\n") == 1, "the script's channel");
    unsetenv("ALCHEMILLA_WPAD_LOG");
}

#define STATE_AT_VERSION 16u
#define STATE_AT_VALUES 24u

/** Loads size bytes of a saved state and returns whether they were accepted. */
static bool state_loads(const uint8_t* data, size_t size) {
    StateIo io;
    state_io_load(&io, data, size);
    wpad_state(&io);
    return state_ok(&io);
}

/** Saves the state into io and returns whether that worked. */
static bool state_saves(StateIo* io) {
    state_io_save(io);
    wpad_state(io);
    return state_ok(io);
}

/** Returns whether the saved state is refused with value added to the byte at offset. */
static bool state_refused_with(StateIo* saved, size_t offset, uint8_t value) {
    saved->data[offset] = (uint8_t)(saved->data[offset] + value);
    const bool refused = !state_loads(saved->data, saved->size);
    saved->data[offset] = (uint8_t)(saved->data[offset] - value);
    return refused;
}

/** Checks that a truncated state and one of another version are refused. */
static void check_state_refusals(StateIo* saved) {
    check(!state_loads(saved->data, saved->size - 1u) && !state_loads(saved->data, STATE_AT_VALUES + 2u) &&
              !state_loads(saved->data, 0),
          "a truncated state is refused");
    check(state_refused_with(saved, STATE_AT_VERSION, 1), "a state of another version is refused");
}

#define STATE_SPEAKER_ON_COMMAND 1u
#define STATE_SPEAKER_MUTE_COMMAND 2u

/** Polls the timers until the retrace number is retrace. */
static void poll_until(CPUState* cpu, u64 retrace) {
    while (timers_retraces() < retrace)
        poll_at(cpu, cpu->timebase + wpad_sample_period() / 4u);
}

/** Writes script with base added to every retrace number into out. */
static void shift_script(const char* script, u64 base, char* out, size_t size) {
    size_t n = 0;
    out[0] = 0;
    while (*script && n < size) {
        char* rest = NULL;
        const u64 retrace = base + strtoull(script, &rest, 10);
        const int length = (int)strcspn(rest, ",");
        const char* comma = rest[length] ? "," : "";
        n += (size_t)snprintf(out + n, size - n, "%llu%.*s%s", (unsigned long long)retrace, length, rest, comma);
        script = rest + length + strlen(comma);
    }
}

/**
 * Starts native WPAD under native KPAD with a running clock and polls for passed retraces. The retraces of script (NULL
 * for none) count from the start, whose retrace number is returned through base when it is not NULL.
 */
static HostInput* start_at(CPUState* cpu, const char* script, u64 passed, u64* base) {
    const u64 first = timers_retraces();
    char text[256];
    if (script)
        shift_script(script, first, text, sizeof(text));
    HostInput* in = start_native(cpu, script ? text : NULL);
    start_clock(cpu);
    poll_until(cpu, first + passed);
    deliver(cpu);
    if (base)
        *base = first;
    return in;
}

/** Registers the callbacks of channel 0 and connects its script. */
static void connect_script(CPUState* cpu) {
    call(cpu, "WPADSetConnectCallback", 0, FAKE_CONNECT_CB0, 0);
    call(cpu, "WPADSetExtensionCallback", 0, FAKE_CB2, 0);
    check(wpad_script_connect(), "the script connects");
    deliver(cpu);
}

/** Samples once at the current retrace and returns the buttons the sink got. */
static u16 sampled_buttons(CPUState* cpu) {
    wpad_set_kpad_sink(&g_capture_sink);
    g_expected_script = NULL;
    memset(&g_host_last, 0, sizeof(g_host_last));
    tick(cpu);
    wpad_set_kpad_sink(NULL);
    return g_host_last.buttons;
}

/** The game's side: callbacks, pending requests, format, motor, speaker and refusals. */
static void test_state(CPUState* cpu) {
    start_at(cpu, "0:0", 0, NULL);
    connect_script(cpu);
    call(cpu, "WPADSetSamplingCallback", 0, FAKE_SAMPLING_CB, 0);
    call(cpu, "WPADSetDataFormat", 0, 5, 0);
    call(cpu, "WPADControlSpeaker", 0, STATE_SPEAKER_ON_COMMAND, 0);
    wpad_retrace(1);
    call(cpu, "WPADControlSpeaker", 0, STATE_SPEAKER_MUTE_COMMAND, 0);
    wpad_retrace(2);
    call(cpu, "WPADSetSpeakerVolume", 50, 0, 0);
    call(cpu, "WPADControlMotor", 0, 1, 0);
    call(cpu, "WPADControlDpd", 0, 3, FAKE_CB);
    call(cpu, "WPADSetSimpleSyncCallback", FAKE_SYNC_CB, 0, 0);
    tick(cpu);
    StateIo saved;
    check(state_saves(&saved), "a state is saved");

    HostInput* in = start_at(cpu, "0:0", 0, NULL);
    connect_script(cpu);
    call(cpu, "WPADEnableMotor", 0, 0, 0);
    host_input_set_motor(in, 0, true);
    check(state_loads(saved.data, saved.size), "another run loads it");
    check(!events_pending(), "a load queues nothing");
    check(wpad_sampling_callback(0) == FAKE_SAMPLING_CB && wpad_connect_callback(0) == FAKE_CONNECT_CB0 &&
              wpad_extension_callback(0) == FAKE_CB2,
          "the callbacks are back");
    check(call(cpu, "WPADGetDataFormat", 0, 0, 0) == 5 && call(cpu, "WPADIsSpeakerEnabled", 0, 0, 0) == 1 &&
              call(cpu, "WPADGetSpeakerVolume", 0, 0, 0) == 50 && call(cpu, "WPADIsMotorEnabled", 0, 0, 0) == 1 &&
              call(cpu, "WPADSetSimpleSyncCallback", 0, 0, 0) == FAKE_SYNC_CB,
          "the getters answer as at the saved moment");
    check(!in->ch[0].motor, "the motor is off after a load");
    check(call(cpu, "WPADIsDpdEnabled", 0, 0, 0) == 0, "the pointer command is still pending");
    wpad_retrace(3);
    check(one_call(cpu, FAKE_CB, 0, 0) && call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 3,
          "it completes at the next retrace");
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_SAMPLING_CB, "the next sample calls only the sampling callback");

    check_state_refusals(&saved);
    const size_t device_type = STATE_AT_VALUES + 3u + 3u * sizeof(u32) + 1u;
    check(state_refused_with(&saved, device_type, 9), "a state with a bad device type is refused");
    check(state_refused_with(&saved, device_type + sizeof(u32), 9), "a state with a bad data format is refused");
    check(state_loads(saved.data, saved.size), "the unchanged state is still accepted");
    start_native(cpu, "0:0");
    check(!state_loads(saved.data, saved.size), "a state is refused before WPADInit");
    state_io_free(&saved);

    start_native(cpu, "0:0");
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    for (u32 i = 0; i < REQUESTS_MAX; i++)
        call(cpu, "WPADControlDpd", 0, 1, 0);
    check(state_saves(&saved) && state_loads(saved.data, saved.size) &&
              call(cpu, "WPADControlDpd", 0, 1, 0) == (u32)WPAD_BUSY,
          "a full request queue is saved and loaded");
    const u32 value = REQUESTS_MAX;
    size_t at = 0;
    for (size_t i = STATE_AT_VALUES; i + sizeof(value) < saved.size && !at; i++)
        if (memcmp(saved.data + i, &value, sizeof(value)) == 0)
            at = i;
    check(at && state_refused_with(&saved, at, 1), "a state with too many requests is refused");
    check(at && state_refused_with(&saved, at + sizeof(value), 7), "a state with an unknown request is refused");
    state_io_free(&saved);
}

/** Mixes the speaker and returns whether anything sounds. */
static bool speaker_sounds(void) {
    s16 block[MIX_FRAMES * 2u];
    memset(block, 0, sizeof(block));
    wpad_speaker_mix(block, MIX_FRAMES, MIX_RATE);
    return !silent(block, MIX_FRAMES);
}

/** The speaker: the mute and an encoder call not yet sent are loaded, the queues are emptied. */
static void test_state_speaker(CPUState* cpu) {
    char dir[] = "/tmp/alchemilla-wpad-test-XXXXXX";
    if (!mkdtemp(dir)) {
        test_fail("a scratch folder");
        return;
    }
    char path[128];
    snprintf(path, sizeof(path), "%s/verified.map", dir);
    start_native(cpu, NULL);
    check(write_verified(path, addr("WENCGetEncodeData")) && wpad_speaker_tap_init(&g_map, path),
          "the encoder is observed");
    remove(path);
    rmdir(dir);
    wpad_force_connected(0, true, WPAD_DEV_NUNCHUK);
    cpu->timebase = START_TB;
    call(cpu, "WPADControlSpeaker", 0, STATE_SPEAKER_ON_COMMAND, 0);
    wpad_retrace(1);
    wpad_speaker_set_live(true);
    for (u32 i = 0; i < TAP_SAMPLES; i++)
        mem_write16(cpu, FAKE_PCM + i * 2u, (u16)TAP_LEVEL);
    for (u32 i = 0; i < 2u; i++)
        encode_and_send(cpu);
    cpu->timebase += MS_TICKS * 7u;
    encode(cpu, TAP_SAMPLES);
    StateIo open;
    check(state_saves(&open), "a state with a packet encoded and not sent");
    call(cpu, "WPADControlSpeaker", 0, STATE_SPEAKER_MUTE_COMMAND, 0);
    wpad_retrace(2);
    StateIo muted;
    check(state_saves(&muted), "a state with the speaker muted");

    check(state_loads(open.data, open.size), "the first state is loaded");
    check(call(cpu, "WPADSendStreamData", 0, FAKE_BUFFER, TAP_SAMPLES / 2u) == 0, "its packet is sent");
    encode_and_send(cpu);
    check(!speaker_sounds(), "the packets queued before the state are gone: two are too few to start");
    encode_and_send(cpu);
    check(speaker_sounds(), "with a third, the unsent one among them, the speaker plays unmuted");
    check(state_loads(muted.data, muted.size), "the second state is loaded");
    for (u32 i = 0; i < 4u; i++)
        encode_and_send(cpu);
    check(!speaker_sounds(), "the speaker is muted again");
    wpad_speaker_set_live(false);
    state_io_free(&open);
    state_io_free(&muted);
}

/** A script before, at and after the loaded retrace, whatever source the state was saved with. */
static void test_state_script(CPUState* cpu) {
    HostInput* in = start_at(cpu, NULL, 0, NULL);
    host_input_set_live(in, true);
    call(cpu, "WPADSetConnectCallback", 0, FAKE_CONNECT_CB0, 0);
    call(cpu, "WPADSetExtensionCallback", 0, FAKE_CB2, 0);
    tick(cpu);
    check(probed(cpu) == WPAD_DEV_NUNCHUK, "a live device is connected at the saved moment");
    StateIo live;
    check(state_saves(&live), "its state is saved");

    u64 base = 0;
    in = start_at(cpu, "5:800,9:400,10:gesture=push,30:c00,30:gesture=down", 20, &base);
    check(state_loads(live.data, live.size) && probed(cpu) == WPAD_DEV_NUNCHUK,
          "a script not yet connected takes the connected channel over at once");
    check(sampled_buttons(cpu) == 0x400 && g_call_count == 0, "it holds the last buttons of the earlier retraces");
    check(in->ch[0].gestures_fired == 0, "a gesture of an earlier retrace does not run");
    check(!wpad_script_connect(), "it counts as connected");
    poll_until(cpu, base + 31u);
    check(sampled_buttons(cpu) == 0xC00 && in->ch[0].gestures_fired == 1, "a later step and gesture happen in time");
    check(state_loads(live.data, live.size) && sampled_buttons(cpu) == 0xC00 && in->ch[0].gestures_fired == 1,
          "a second load repeats no earlier gesture");

    start_at(cpu, "0:0,20:800,40:0", 20, NULL);
    check(state_loads(live.data, live.size) && sampled_buttons(cpu) == 0x800, "a step at the loaded retrace counts");

    start_at(cpu, "0:0,5:ext=classic", 20, NULL);
    check(state_loads(live.data, live.size) && probed(cpu) == WPAD_DEV_NUNCHUK, "the state's device type first");
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_CB2 && g_calls[0].args[1] == WPAD_DEV_CLASSIC &&
              probed(cpu) == WPAD_DEV_CLASSIC,
          "another device type of the script comes as an extension change with the next sample");

    in = start_at(cpu, NULL, 3, NULL);
    check(state_loads(live.data, live.size) && probed(cpu) == WPAD_DEV_NUNCHUK, "a live run loads it");
    host_input_set_live(in, true);
    check(tick(cpu) == 0 && probed(cpu) == WPAD_DEV_NUNCHUK, "its device goes on without a new connect");
    host_input_set_live(in, false);
    in->live = true;
    in->config.profile_count = 0;
    check(tick(cpu) == 1 && g_calls[0].fn == FAKE_CONNECT_CB0 && probed(cpu) == -1,
          "without a device the channel disconnects at the next sample");
    state_io_free(&live);
}

/** Channel 0 not connected in the state: before the game asks for it, and after WPADDisconnect. */
static void test_state_disconnected(CPUState* cpu) {
    start_at(cpu, "0:0", 0, NULL);
    StateIo early;
    check(state_saves(&early), "a state from before the registration");
    connect_script(cpu);
    check(state_loads(early.data, early.size) && tick(cpu) == 0 && probed(cpu) == -1,
          "nothing connects before the registration of the loaded run");
    check(wpad_script_connect() && probed(cpu) == WPAD_DEV_NUNCHUK, "the registration connects the script again");
    deliver(cpu);
    call(cpu, "WPADDisconnect", 0, 0, 0);
    deliver(cpu);
    StateIo waiting;
    check(state_saves(&waiting), "a state after WPADDisconnect");

    u64 base = 0;
    start_at(cpu, "5:800,30:0,40:400", 20, &base);
    check(state_loads(waiting.data, waiting.size) && tick(cpu) == 0 && probed(cpu) == -1,
          "a button held since an earlier retrace does not reconnect");
    poll_until(cpu, base + 41u);
    check(probed(cpu) == WPAD_DEV_NUNCHUK, "the next press does");
    deliver(cpu);
    state_io_free(&early);
    state_io_free(&waiting);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    g_map.capacity = NAME_COUNT;
    g_map.entries = (SymMapEntry*)calloc(g_map.capacity, sizeof(SymMapEntry));
    if (!g_map.entries)
        return 2;
    test_refusal();
    test_probe_info(&cpu);
    test_dpd(&cpu);
    test_placeholders_reads(&cpu);
    test_speaker(&cpu);
    test_save_config(&cpu);
    test_simple_sync(&cpu);
    test_bad_channel(&cpu);
    test_queue_full(&cpu);
    test_disconnect_cancels(&cpu);
    test_events_full(&cpu);
    test_settings(&cpu);
    const char* scripts[] = {"10:800,20:c00,30:400,40:0", "600:800,606:0", "4500:c00,4510:0", "100000:0"};
    for (u32 i = 0; i < 4u; i++)
        test_script(&cpu, scripts[i]);
    test_script_items(&cpu);
    test_speaker_tap(&cpu);
    test_speaker_mute_ignored(&cpu);
    test_live(&cpu);
    test_rumble(&cpu);
    test_cursor(&cpu);
    test_invalid_script(&cpu);
    test_speaker_settings(&cpu);
    test_start_reports();
    test_evidence(&cpu);
    test_state(&cpu);
    test_state_speaker(&cpu);
    test_state_script(&cpu);
    test_state_disconnected(&cpu);
    free(g_map.entries);
    cpu_free(&cpu);
    return test_finish("wpad test passed");
}
