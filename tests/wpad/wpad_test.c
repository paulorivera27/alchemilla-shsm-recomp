// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "hooks.h"
#include "pad.h"
#include "sym_map.h"
#include "timers.h"
#include "wpad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

typedef struct Call {
    u32 fn;
    u32 args[2];
    u32 argc;
} Call;

static int g_failures;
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
};

#define NAME_COUNT (sizeof(g_names) / sizeof(g_names[0]))

static SymMap g_map;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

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
        SymMapEntry* e = &g_map.entries[g_map.count++];
        e->address = addr(g_names[i]);
        e->size = 4;
        snprintf(e->name, sizeof(e->name), "%s", g_names[i]);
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
    check(wpad_hooks_init(&g_map, script, WPAD_MODE_STAGE1), "native WPAD starts with every name in the map");
}

static void test_refusal(void) {
    const char* missing[] = {"WPADRead", "WBCGetTGCWeight", "KPADSetConnectCallback"};
    for (u32 i = 0; i < 3u; i++) {
        fill_map(missing[i]);
        hooks_init(&g_map);
        check(!wpad_hooks_init(&g_map, NULL, WPAD_MODE_STAGE1), "a name missing from the map refuses native WPAD");
        check(!wpad_active(), "a refused start is not active");
        bool none = true;
        for (u32 n = 0; n < NAME_COUNT; n++)
            none = none && !hooks_has_handler(addr(g_names[n]));
        check(none, "a refused start hooks nothing");
    }
    fill_map(NULL);
    hooks_init(&g_map);
    hooks_observe(&g_map, "WPADProbe", NULL);
    check(!wpad_hooks_init(&g_map, NULL, WPAD_MODE_STAGE1), "a name that already has a handler refuses native WPAD");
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
    wpad_set_copy_sizes(0x40, 0x40);
    call(cpu, "WPADSetDataFormat", 0, 1, 0);
    wpad_store_sample(0);
    fill(cpu, FAKE_BUFFER, 0x80);
    call(cpu, "WPADRead", 0, FAKE_BUFFER, 0);
    check(filled(cpu, FAKE_BUFFER + WPAD_CORE_SIZE, 0x80 - WPAD_CORE_SIZE),
          "a measuring copy size never passes the public size");
    wpad_set_copy_sizes(0, 0);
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

/** Measuring-build settings: strict numbers, and a report of each one set while the build is off. */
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

    setenv("THAWMERE_WPAD_RATE", " 200", 1);
    setenv("THAWMERE_WPAD_STATUS", "-0", 1);
    setenv("THAWMERE_WPAD_REST", "1, 2,3", 1);
    start(NULL);
    check(wpad_sample_period() == TIMERS_TIMEBASE_HZ / 100u, "a rate with a blank falls back to 100");
    call(cpu, "WPADInit", 0, 0, 0);
    check(call(cpu, "WPADGetStatus", 0, 0, 0) == 3, "a status of -0 falls back to 3");
    WpadRaw raw;
    wpad_script_raw(0, &raw);
    check(raw.acc[0] == 0 && raw.acc[1] == 0 && raw.acc[2] == 100, "a rest with a blank falls back to 0,0,100");
    setenv("THAWMERE_WPAD_RATE", "200", 1);
    setenv("THAWMERE_WPAD_STATUS", "5", 1);
    setenv("THAWMERE_WPAD_REST", "-5,6,-7", 1);
    start(NULL);
    check(wpad_sample_period() == TIMERS_TIMEBASE_HZ / 200u, "a rate of 200 is used");
    call(cpu, "WPADInit", 0, 0, 0);
    check(call(cpu, "WPADGetStatus", 0, 0, 0) == 5, "a status of 5 is used");
    wpad_script_raw(0, &raw);
    check(raw.acc[0] == -5 && raw.acc[1] == 6 && raw.acc[2] == -7 && raw.ext_acc[2] == -7, "a rest of -5,6,-7 is used");
    check(wpad_report_ignored_settings(WPAD_MODE_OFF) == 3, "three measuring settings set while off are reported");
    unsetenv("THAWMERE_WPAD_RATE");
    unsetenv("THAWMERE_WPAD_STATUS");
    setenv("THAWMERE_WPAD_REST", "", 1);
    check(wpad_report_ignored_settings(WPAD_MODE_OFF) == 0, "unset or empty settings are not reported");
    unsetenv("THAWMERE_WPAD_REST");
    const char* all[] = {"THAWMERE_WPAD_LOG",    "THAWMERE_WPAD_RATE", "THAWMERE_WPAD_STATUS",
                         "THAWMERE_WPAD_DEVICE", "THAWMERE_WPAD_REST", "THAWMERE_KPAD_LOG",
                         "THAWMERE_KPAD_DUMP",   "THAWMERE_KPADPROBE", "THAWMERE_KPADPROBE_CASES"};
    for (u32 i = 0; i < 9u; i++)
        setenv(all[i], "1", 1);
    check(wpad_report_ignored_settings(WPAD_MODE_OFF) == 9, "every measuring setting is reported");
    check(wpad_report_ignored_settings(WPAD_MODE_STAGE1) == 0, "the stage-1 build ignores none");
    check(wpad_report_ignored_settings(WPAD_MODE_NATIVE_KPAD) == 4,
          "native KPAD ignores the rest, the record dump and the probe settings");
    for (u32 i = 0; i < 9u; i++)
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

/** The measuring build's controller holds what each existing script holds per retrace. */
static void test_script(CPUState* cpu, const char* text) {
    PadScript script;
    check(pad_parse_script(text, &script), "the script parses");
    start(text);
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
    free(g_map.entries);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("wpad test passed\n");
    return 0;
}
