// SPDX-License-Identifier: GPL-3.0-or-later
#include "ai.h"

#include "audio.h"
#include "audio_sink.h"
#include "events.h"
#include "hooks.h"
#include "state_io.h"
#include "timers.h"

#include <inttypes.h>
#include <stdio.h>

#define AI_RATE_HZ 32000ull
#define AI_BYTES_PER_PAIR 4ull
#define AI_BLOCK_BYTES 32u
#define AI_PHYSICAL_MASK 0x3FFFFFFFu

typedef struct AiState {
    bool active;
    bool initialised;
    bool started;
    u32 callback;
    u32 address;
    u32 length;
    u32 playing_length;
    u64 periods;
    u64 callbacks_queued;
    u64 callbacks_cancelled;
    u64 registrations;
    u64 inits;
    u64 stack_given;
} AiState;

static AiState g_ai;

/** Returns the timebase ticks the interface takes to play length bytes of 16-bit stereo samples at 32 kHz. */
static u64 period_for(u32 length) {
    return (u64)length * TIMERS_TIMEBASE_HZ / (AI_BYTES_PER_PAIR * AI_RATE_HZ);
}

/** Rounds a byte count down to whole 32-byte DMA blocks. */
static u32 whole_blocks(u32 bytes) {
    return bytes & ~(AI_BLOCK_BYTES - 1u);
}

/**
 * One period begins: the buffer programmed during the previous period starts to play and goes to the sink, and the
 * registered callback is queued. Returns the length of the new period.
 */
static u64 period_begins(CPUState* cpu) {
    g_ai.periods++;
    audio_sink_period(audio_sink_for(cpu));
    g_ai.playing_length = g_ai.length;
    if (g_ai.callback && events_post_owned(g_ai.callback, NULL, 0, EVENTS_OWNER_AI))
        g_ai.callbacks_queued++;
    return period_for(g_ai.playing_length);
}

/** Stops the periods and drops the callbacks the library queued that have not run. */
static void stop_dma(CPUState* cpu) {
    g_ai.started = false;
    audio_sink_stop(audio_sink_for(cpu));
    timers_tick_stop();
    g_ai.callbacks_cancelled += events_cancel_owned(EVENTS_OWNER_AI);
}

/**
 * AIInit: the first call makes the library ready with no callback and the DMA stopped; later calls do nothing. The
 * callback stack argument is counted and otherwise ignored: callbacks run on the stack of the interrupted code.
 */
static void ai_init(CPUState* cpu) {
    g_ai.inits++;
    if (hook_arg(cpu, 0))
        g_ai.stack_given++;
    if (!g_ai.initialised) {
        g_ai.initialised = true;
        g_ai.callback = 0;
        stop_dma(cpu);
    }
    hook_return(cpu, 0);
}

/** AICheckInit: 1 once AIInit has run, else 0. */
static void ai_check_init(CPUState* cpu) {
    hook_return(cpu, g_ai.initialised ? 1u : 0u);
}

/** AIRegisterDMACallback: sets the callback queued at each period (0 for none) and returns the previous one. */
static void ai_register_dma_callback(CPUState* cpu) {
    const u32 previous = g_ai.callback;
    g_ai.callback = hook_arg(cpu, 0);
    g_ai.registrations++;
    hook_return(cpu, previous);
}

/** AIInitDMA: programs the buffer (address, length in bytes) that plays from the next period on. */
static void ai_init_dma(CPUState* cpu) {
    g_ai.address = hook_arg(cpu, 0);
    g_ai.length = hook_arg(cpu, 1);
    audio_sink_arm(audio_sink_for(cpu), g_ai.address, g_ai.length);
    hook_return(cpu, 0);
}

/**
 * AIStartDMA: starts the periods; the first ends one programmed length from now. A running period keeps its deadline;
 * when the periods ended on a zero length, a start with a buffer of some length begins them again.
 */
static void ai_start_dma(CPUState* cpu) {
    if (!g_ai.started) {
        g_ai.started = true;
        audio_sink_start(audio_sink_for(cpu));
    }
    u64 next = 0;
    u64 period = 0;
    if (!timers_tick_phase(&next, &period)) {
        g_ai.playing_length = g_ai.length;
        timers_tick_start(cpu, period_for(g_ai.length), period_begins);
    }
    hook_return(cpu, 0);
}

/** AIStopDMA: stops the periods and drops the callbacks the library queued that have not run. */
static void ai_stop_dma(CPUState* cpu) {
    stop_dma(cpu);
    hook_return(cpu, 0);
}

/** AIGetDMAStartAddr: the physical address of the programmed buffer in whole 32-byte blocks. */
static void ai_get_dma_start_addr(CPUState* cpu) {
    hook_return(cpu, whole_blocks(g_ai.address & AI_PHYSICAL_MASK));
}

/** AIGetDMALength: the programmed length in whole 32-byte blocks. */
static void ai_get_dma_length(CPUState* cpu) {
    hook_return(cpu, whole_blocks(g_ai.length));
}

/**
 * AIGetDMABytesLeft: the part of the playing buffer not yet played, in proportion to the time left in the period,
 * in whole 32-byte blocks; 0 while stopped.
 */
static void ai_get_dma_bytes_left(CPUState* cpu) {
    u64 next = 0;
    u64 period = 0;
    u32 left = 0;
    if (timers_tick_phase(&next, &period) && period && next > cpu->timebase)
        left = (u32)((u64)g_ai.playing_length * (next - cpu->timebase) / period);
    hook_return(cpu, whole_blocks(left));
}

typedef struct AiBinding {
    const char* name;
    HookFn fn;
} AiBinding;

static const AiBinding g_ai_bindings[] = {
    {"AIInit", ai_init},
    {"AICheckInit", ai_check_init},
    {"AIRegisterDMACallback", ai_register_dma_callback},
    {"AIInitDMA", ai_init_dma},
    {"AIStartDMA", ai_start_dma},
    {"AIStopDMA", ai_stop_dma},
    {"AIGetDMAStartAddr", ai_get_dma_start_addr},
    {"AIGetDMALength", ai_get_dma_length},
    {"AIGetDMABytesLeft", ai_get_dma_bytes_left},
};

#define AI_BINDING_COUNT (sizeof(g_ai_bindings) / sizeof(g_ai_bindings[0]))

bool ai_hooks_init(const SymMap* map) {
    g_ai = (AiState){0};
    for (size_t i = 0; i < AI_BINDING_COUNT; i++) {
        const u32 address = sym_map_address_of(map, g_ai_bindings[i].name);
        if (!address) {
            fprintf(stderr, "[ai] %s is not in the map, the native AI library cannot start\n", g_ai_bindings[i].name);
            return false;
        }
        if (hooks_has_handler(address)) {
            fprintf(stderr, "[ai] %s already has a handler, the native AI library cannot start\n",
                    g_ai_bindings[i].name);
            return false;
        }
    }
    for (size_t i = 0; i < AI_BINDING_COUNT; i++) {
        if (!hooks_register(map, g_ai_bindings[i].name, g_ai_bindings[i].fn)) {
            fprintf(stderr, "[ai] %s could not be hooked after the checks passed\n", g_ai_bindings[i].name);
            return false;
        }
    }
    g_ai.active = true;
    return true;
}

void ai_report(void) {
    if (!g_ai.active)
        return;
    u64 handled = 0;
    u64 skipped = 0;
    timers_tick_counts(&handled, &skipped);
    printf("ai            : native, %s, %s, %" PRIu64 " periods (%" PRIu64 " skipped behind), %" PRIu64
           " callbacks queued, %" PRIu64 " dropped at stop, %" PRIu64 " registrations, %" PRIu64 " inits (%" PRIu64
           " with a stack)\n",
           g_ai.initialised ? "initialised" : "not initialised", g_ai.started ? "DMA started" : "DMA stopped",
           g_ai.periods, skipped, g_ai.callbacks_queued, g_ai.callbacks_cancelled, g_ai.registrations, g_ai.inits,
           g_ai.stack_given);
}

void ai_state(StateIo* io) {
    state_begin(io, "ai", 1);
    STATE_VALUE(io, g_ai.initialised);
    STATE_VALUE(io, g_ai.started);
    STATE_VALUE(io, g_ai.callback);
    STATE_VALUE(io, g_ai.address);
    STATE_VALUE(io, g_ai.length);
    STATE_VALUE(io, g_ai.playing_length);
    state_end(io);
}
