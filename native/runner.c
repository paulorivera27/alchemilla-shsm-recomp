// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/cpu.h"
#include "gxruntime/loader.h"

#include "StaticRecompABI.h"

#include "ai.h"
#include "app_paths.h"
#include "audio.h"
#include "boot.h"
#include "camera.h"
#include "dvd.h"
#include "events.h"
#include "gx.h"
#include "gx_aurora.h"
#include "gx_hooks.h"
#include "gxfifo.h"
#include "hooks.h"
#include "host_sdl.h"
#include "inflate_hooks.h"
#include "interp.h"
#include "kpad_hooks.h"
#include "locked_cache.h"
#include "mesh.h"
#include "module_path.h"
#include "nand.h"
#include "os.h"
#include "player_options.h"
#include "realtime.h"
#include "rvlax_hooks.h"
#include "sc.h"
#include "skip_intro.h"
#include "state.h"
#include "stm.h"
#include "sym_map.h"
#include "system.h"
#include "threads.h"
#include "timers.h"
#include "vi.h"
#include "wpad.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MEM1_PHYSICAL_SIZE 0x01800000u
#define MEM2_PHYSICAL_BASE 0x10000000u
#define MMIO_SITES_MAX 4096u
#define IDLE_SPINS_MAX 1000u
#define STALL_MAX 100000u
#define HEARTBEAT_DISPATCHES 20000000ull
#define BACKTRACE_MAX 16u
#define VECTOR_AREA_END 0x00003000u
#define GUEST_CALL_STEPS_MAX 50000000ull
#define QUIET_SKIPS_MAX 100000u
#define PATH_SIZE 4400u

typedef struct MmioSite {
    u32 ea;
    u32 first_pc;
    u32 first_lr;
    u8 size;
    u8 is_write;
    u64 count;
    u64 last_value;
} MmioSite;

typedef enum RunStop {
    STOP_IDLE,
    STOP_LIMIT,
    STOP_RETRACES,
    STOP_SIGNAL,
    STOP_STALL,
    STOP_QUIET,
    STOP_GAME,
} RunStop;

typedef struct Runtime {
    SymMap map;
    const StaticRecompModuleDesc* module;
    MmioSite mmio[MMIO_SITES_MAX];
    u32 mmio_count;
    u64 mmio_total;
    u64 mmio_unknown;
    u64 physical_accesses;
    u64 uncovered_total;
    u64 uncovered_outside_vectors;
    u64 trace_budget;
    u64 cycle_remainder;
    u64 idle_skips;
    u64 dispatches;
    u64 dispatch_limit;
    u64 retrace_limit;
    bool confirm_idle;
    bool game_stopped;
} Runtime;

/** What the command line asks for; a path that was not given is NULL. */
typedef struct Options {
    const char* game;
    const char* module;
    const char* map;
    const char* verified_map;
    const char* ax_layout;
    const char* kpad_layout;
    const char* mesh_layout;
    u64 limit;
    u64 retraces;
    bool limit_given;
    bool retraces_given;
} Options;

/** The graphics mode ALCHEMILLA_GX asks for. */
typedef enum GraphicsMode { GRAPHICS_NONE, GRAPHICS_AURORA, GRAPHICS_SHADOW } GraphicsMode;

/** The map files a run reads, from the command line or at their default places. */
typedef struct RunFiles {
    char map[PATH_SIZE];
    char verified_map[PATH_SIZE];
    char ax_layout[PATH_SIZE];
    char gx_layout[PATH_SIZE];
    char kpad_layout[PATH_SIZE];
    char mesh_layout[PATH_SIZE];
} RunFiles;

static Runtime g_rt;
static CPUState* g_cpu;
static volatile sig_atomic_t g_interrupted;

static void on_signal(int sig) {
    (void)sig;
    g_interrupted = 1;
}

/** Returns whether the run has been asked to end. */
static bool is_interrupted(void) {
    return g_interrupted;
}

/** Ends the run at the game's own request, with its own stop reason. */
static void stop_for_game(void) {
    g_rt.game_stopped = true;
    g_interrupted = 1;
}

/** Names the hardware block that owns a memory-mapped register address, or returns NULL. */
static const char* mmio_device(u32 ea) {
    static const struct {
        u32 first;
        u32 end;
        const char* name;
    } blocks[] = {
        {0xCC000000u, 0xCC001000u, "CP"},        {0xCC001000u, 0xCC002000u, "PE"}, {0xCC002000u, 0xCC003000u, "VI"},
        {0xCC003000u, 0xCC004000u, "PI"},        {0xCC004000u, 0xCC005000u, "MI"}, {0xCC005000u, 0xCC006000u, "DSP"},
        {0xCC008000u, 0xCC008100u, "GX FIFO"},   {0xCD006000u, 0xCD006400u, "DI"}, {0xCD006400u, 0xCD006800u, "SI"},
        {0xCD006800u, 0xCD006C00u, "EXI"},       {0xCD006C00u, 0xCD007000u, "AI"}, {0xCD000000u, 0xCD000400u, "IPC"},
        {0xCD800000u, 0xCD800400u, "Hollywood"},
    };
    for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
        if (ea >= blocks[i].first && ea < blocks[i].end)
            return blocks[i].name;
    return NULL;
}

/** Returns the host pointer for a physical (untranslated) RAM address, or NULL. */
static u8* physical_ram(CPUState* cpu, u32 ea, u8 size) {
    if (ea < MEM1_PHYSICAL_SIZE && ea + size <= cpu->ram_size)
        return cpu->ram + ea;
    if (ea >= MEM2_PHYSICAL_BASE && ea - MEM2_PHYSICAL_BASE + size <= cpu->exram_size)
        return cpu->exram + (ea - MEM2_PHYSICAL_BASE);
    return NULL;
}

static void mmio_record(CPUState* cpu, u32 ea, u8 size, bool is_write, u64 value) {
    const char* device = mmio_device(ea);
    g_rt.mmio_total++;
    if (!device)
        g_rt.mmio_unknown++;
    if (g_rt.trace_budget) {
        g_rt.trace_budget--;
        const char* name = sym_map_lookup(&g_rt.map, cpu->lr, NULL);
        fprintf(stderr, "[mmio] %-10s %s %08x (%u) = %0*" PRIx64 " pc=%08x lr=%08x %s\n", device ? device : "UNKNOWN",
                is_write ? "wr" : "rd", ea, size, size * 2, value, cpu->pc, cpu->lr, name ? name : "");
    }
    for (u32 i = 0; i < g_rt.mmio_count; i++) {
        MmioSite* site = &g_rt.mmio[i];
        if (site->ea == ea && site->is_write == (u8)is_write) {
            site->count++;
            site->last_value = value;
            return;
        }
    }
    if (g_rt.mmio_count < MMIO_SITES_MAX) {
        MmioSite* site = &g_rt.mmio[g_rt.mmio_count++];
        site->ea = ea;
        site->first_pc = cpu->pc;
        site->first_lr = cpu->lr;
        site->size = size;
        site->is_write = (u8)is_write;
        site->count = 1;
        site->last_value = value;
    }
}

static u64 external_read(CPUState* cpu, u32 ea, u8 size) {
    const u8* ram = physical_ram(cpu, ea, size);
    if (ram) {
        g_rt.physical_accesses++;
        switch (size) {
        case 1:
            return ram[0];
        case 2:
            return read_be16(ram);
        case 4:
            return read_be32(ram);
        default:
            return read_be64(ram);
        }
    }
    u64 cached = 0;
    if (locked_cache_read(ea, size, &cached))
        return cached;
    if (gxfifo_read(ea, size, &cached))
        return cached;
    mmio_record(cpu, ea, size, false, 0);
    return 0;
}

static void external_write(CPUState* cpu, u32 ea, u64 value, u8 size) {
    if (gxfifo_write(cpu, ea, value, size))
        return;
    u8* ram = physical_ram(cpu, ea, size);
    if (ram) {
        g_rt.physical_accesses++;
        switch (size) {
        case 1:
            ram[0] = (u8)value;
            break;
        case 2:
            write_be16(ram, (u16)value);
            break;
        case 4:
            write_be32(ram, (u32)value);
            break;
        default:
            write_be64(ram, value);
            break;
        }
        return;
    }
    if (locked_cache_write(ea, value, size))
        return;
    mmio_record(cpu, ea, size, true, value);
}

static const StaticRecompModuleDesc* load_module(void** out_handle, const char* path) {
    void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        fprintf(stderr, "error: dlopen(%s): %s\n", path, dlerror());
        return NULL;
    }
    StaticRecompGetModuleFn get = (StaticRecompGetModuleFn)dlsym(handle, STATICRECOMP_GET_MODULE_SYMBOL);
    const StaticRecompModuleDesc* desc = get ? get() : NULL;
    if (!desc) {
        fprintf(stderr, "error: %s has no usable %s\n", path, STATICRECOMP_GET_MODULE_SYMBOL);
        dlclose(handle);
        return NULL;
    }
    if (desc->abi_version != STATICRECOMP_ABI_VERSION || desc->cpu_abi_version != GXRUNTIME_CPU_ABI_VERSION ||
        desc->cpu_state_size != sizeof(CPUState)) {
        fprintf(stderr,
                "error: module ABI mismatch (module abi=%u cpu_abi=%u state=%u; host abi=%u cpu_abi=%u state=%zu)\n",
                desc->abi_version, desc->cpu_abi_version, desc->cpu_state_size, STATICRECOMP_ABI_VERSION,
                GXRUNTIME_CPU_ABI_VERSION, sizeof(CPUState));
        dlclose(handle);
        return NULL;
    }
    *out_handle = handle;
    return desc;
}

/**
 * Returns how many cycles the module may run through direct calls before the runner has work: 0 while callbacks are
 * queued or a possible idle loop is being confirmed, else the cycles to the next timer deadline.
 */
static s64 direct_call_budget(const CPUState* cpu) {
    return events_pending() || g_rt.confirm_idle ? 0 : timers_cycles_left(cpu, g_rt.cycle_remainder);
}

/**
 * Runs the code at cpu->pc: one recompiled segment with the calls it makes directly, or one interpreted instruction
 * outside the module. A return trap it ends at is taken at once, so the run loop sees the real return address.
 */
static void step(CPUState* cpu) {
    if (events_resume(cpu))
        return;
    const u32 pc = cpu->pc;
    hooks_mark_boundary();
    cpu->cycle_budget = direct_call_budget(cpu);
    if (g_rt.module->dispatch(cpu, pc)) {
        hooks_module_left(cpu);
        s64 charge = -cpu->downcount;
        cpu->downcount = 0;
        cpu->cycle_budget = 0;
        if (charge < 1)
            charge = 1;
        g_rt.cycle_remainder += (u64)charge;
    } else {
        const u32 cia = pc < cpu->ram_size ? pc | GC_RAM_BASE : pc;
        const u32 raw = mem_read32(cpu, cia);
        g_rt.uncovered_total++;
        if (pc >= VECTOR_AREA_END && cia - GC_RAM_BASE >= VECTOR_AREA_END)
            g_rt.uncovered_outside_vectors++;
        if (g_rt.trace_budget) {
            g_rt.trace_budget--;
            const char* name = sym_map_lookup(&g_rt.map, cia, NULL);
            fprintf(stderr, "[uncovered] %08x raw=%08x %s\n", cia, raw, name ? name : "");
        }
        interp_instruction(cpu, raw, cia);
        g_rt.cycle_remainder += 1u;
    }
    g_rt.dispatches++;
    cpu->timebase += g_rt.cycle_remainder / TIMERS_CYCLES_PER_TICK;
    g_rt.cycle_remainder %= TIMERS_CYCLES_PER_TICK;
    cpu->exception = 0;
    hooks_return(cpu);
}

/**
 * Runs guest function fn with args on the current stack until it returns to the caller. Returns false when it did not
 * return, with one line on stderr unless the run was told to stop.
 */
static bool guest_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    for (u32 i = 0; args && i < argc && i < 8u; i++)
        cpu->gpr[3u + i] = args[i];
    cpu->lr = EVENTS_GUEST_RETURN;
    cpu->pc = fn;
    const u32 mark = hooks_returns_mark();
    for (u64 n = 0; n < GUEST_CALL_STEPS_MAX && !g_interrupted && g_rt.dispatches < g_rt.dispatch_limit; n++) {
        if (cpu->pc == EVENTS_GUEST_RETURN)
            return true;
        step(cpu);
    }
    hooks_drop_returns(mark);
    if (!g_interrupted)
        fprintf(stderr, "[run] guest function %08x did not return\n", fn);
    return false;
}

/** Returns a number that changes on a hardware access, a replaced call or a non-timer callback. */
static u64 activity(void) {
    return g_rt.mmio_total + events_delivered() - events_timer_delivered() + hooks_handled();
}

/** Retrace observer of the window mode: keeps the retrace in step with the wall clock, then shows the frame. */
static void window_retrace(u64 retrace) {
    realtime_retrace(retrace);
    gx_aurora_frame(retrace);
}

/** Saves or loads the CPU, the run loop's own state and the console's memory. */
static void runner_state(StateIo* io) {
    CPUState* cpu = g_cpu;
    state_begin(io, "cpu", 1);
    STATE_VALUE(io, cpu->gpr);
    STATE_VALUE(io, cpu->fpr);
    STATE_VALUE(io, cpu->ps1);
    STATE_VALUE(io, cpu->pc);
    STATE_VALUE(io, cpu->lr);
    STATE_VALUE(io, cpu->ctr);
    STATE_VALUE(io, cpu->cr);
    STATE_VALUE(io, cpu->xer);
    STATE_VALUE(io, cpu->fpscr);
    STATE_VALUE(io, cpu->msr);
    STATE_VALUE(io, cpu->srr0);
    STATE_VALUE(io, cpu->srr1);
    STATE_VALUE(io, cpu->dar);
    STATE_VALUE(io, cpu->dsisr);
    STATE_VALUE(io, cpu->ear);
    STATE_VALUE(io, cpu->hid2);
    STATE_VALUE(io, cpu->timebase);
    STATE_VALUE(io, cpu->sr);
    STATE_VALUE(io, cpu->gqr);
    STATE_VALUE(io, cpu->exception);
    STATE_VALUE(io, cpu->program_exception);
    STATE_VALUE(io, cpu->tlb_last_vps);
    STATE_VALUE(io, cpu->tlb_last_index);
    STATE_VALUE(io, cpu->tlb_invalidate_count);
    STATE_VALUE(io, cpu->locked_cache_tag);
    STATE_VALUE(io, cpu->locked_cache_valid);
    STATE_VALUE(io, cpu->reserve_addr);
    STATE_VALUE(io, cpu->reserve_valid);
    STATE_VALUE(io, g_rt.cycle_remainder);
    STATE_VALUE(io, g_rt.confirm_idle);
    state_end(io);
    state_begin(io, "memory", 1);
    state_bytes(io, cpu->ram, cpu->ram_size);
    state_bytes(io, cpu->exram, cpu->exram_size);
    state_end(io);
    if (!state_loading(io) || !state_ok(io))
        return;
    cpu->downcount = 0;
    cpu->cycle_budget = 0;
    if (g_rt.module->on_state_loaded)
        g_rt.module->on_state_loaded(cpu);
}

static RunStop run(CPUState* cpu) {
    u64 heartbeat_at = HEARTBEAT_DISPATCHES;
    u64 quiet_activity = activity();
    u32 quiet_skips = 0;
    u32 idle_spins = 0;
    u32 stall = 0;
    u32 gpr_before[32];

    while (!g_interrupted && g_rt.dispatches < g_rt.dispatch_limit) {
        if (g_rt.dispatches >= heartbeat_at) {
            heartbeat_at = g_rt.dispatches + HEARTBEAT_DISPATCHES;
            const char* name = sym_map_lookup(&g_rt.map, cpu->pc, NULL);
            fprintf(stderr, "[hb] pc=%08x %-28s dispatches=%" PRIu64 " mmio=%" PRIu64 " retraces=%" PRIu64 "\n",
                    cpu->pc, name ? name : "", g_rt.dispatches, g_rt.mmio_total, timers_retraces());
        }
        if (g_state_wanted)
            state_poll();
        if (cpu->timebase >= g_timers_due) {
            timers_poll(cpu);
            if (timers_retraces() >= g_rt.retrace_limit)
                return STOP_RETRACES;
        }
        if (events_pending()) {
            events_deliver(cpu);
            if (g_interrupted || g_rt.dispatches >= g_rt.dispatch_limit)
                break;
        }

        const u32 pc = cpu->pc;
        const u32 msr = cpu->msr;
        const u64 mmio = g_rt.mmio_total;
        const u32 flow[4] = {cpu->ctr, cpu->cr, cpu->lr, cpu->xer};
        memcpy(gpr_before, cpu->gpr, sizeof(gpr_before));
        step(cpu);

        const bool spinning = cpu->pc == pc && cpu->msr == msr && g_rt.mmio_total == mmio && cpu->ctr == flow[0] &&
                              cpu->cr == flow[1] && cpu->lr == flow[2] && cpu->xer == flow[3] &&
                              memcmp(gpr_before, cpu->gpr, sizeof(gpr_before)) == 0;
        const bool confirmed = g_rt.confirm_idle;
        g_rt.confirm_idle = spinning;
        if (!spinning) {
            idle_spins = 0;
            stall = 0;
        } else if (!confirmed) {
            continue;
        } else if (!(msr & PPC_MSR_EE)) {
            if (++stall >= STALL_MAX)
                return STOP_STALL;
        } else if (g_timers_due != TIMERS_NO_DEADLINE) {
            if (g_timers_due > cpu->timebase) {
                cpu->timebase = g_timers_due;
                g_rt.idle_skips++;
                if (activity() != quiet_activity) {
                    quiet_activity = activity();
                    quiet_skips = 0;
                } else if (++quiet_skips >= QUIET_SKIPS_MAX) {
                    return STOP_QUIET;
                }
            }
            idle_spins = 0;
        } else if (++idle_spins >= IDLE_SPINS_MAX) {
            return STOP_IDLE;
        }
    }
    if (g_rt.game_stopped)
        return STOP_GAME;
    return g_interrupted ? STOP_SIGNAL : STOP_LIMIT;
}

static int site_compare(const void* lhs, const void* rhs) {
    const MmioSite* a = (const MmioSite*)lhs;
    const MmioSite* b = (const MmioSite*)rhs;
    if (a->ea != b->ea)
        return a->ea < b->ea ? -1 : 1;
    return (int)a->is_write - (int)b->is_write;
}

/** Prints an address with the name and offset of the function that holds it. */
static void print_address(const char* label, u32 address) {
    u32 offset = 0;
    const char* name = sym_map_lookup(&g_rt.map, address, &offset);
    if (name)
        printf("  %s %08x %s+0x%x\n", label, address, name, offset);
    else
        printf("  %s %08x\n", label, address);
}

static void report(CPUState* cpu, RunStop stop) {
    static const char* reasons[] = {"spinning with interrupts enabled and nothing pending",
                                    "dispatch limit",
                                    "retrace limit",
                                    "interrupted",
                                    "stalled (same state, interrupts disabled)",
                                    "quiet: no hardware access, replaced call or non-timer callback for a long stretch",
                                    "the game switched the console off or restarted it"};
    printf("\n=== alchemilla-native report ===\n");
    printf("stop reason   : %s\n", reasons[stop]);
    printf("emulated time : %.3f s (timebase %" PRIu64 ", %" PRIu64 " idle skips)\n",
           (double)cpu->timebase / (double)TIMERS_TIMEBASE_HZ, cpu->timebase, g_rt.idle_skips);
    printf("msr           : %08x (r2 %08x, r13 %08x)\n", cpu->msr, cpu->gpr[2], cpu->gpr[13]);
    timers_report(cpu);
    printf("uncovered ins : %" PRIu64 " (%" PRIu64 " outside the exception vector area)\n", g_rt.uncovered_total,
           g_rt.uncovered_outside_vectors);
    printf("interp miss   : %" PRIu64 "\n", interp_unhandled());
    printf("physical RAM  : %" PRIu64 " untranslated accesses\n", g_rt.physical_accesses);
    printf("callbacks run : %" PRIu64 "%s\n", events_delivered(), events_pending() ? " (more are queued)" : "");
    printf("\ncall stack:\n");
    print_address("pc", cpu->pc);
    print_address("lr", cpu->lr);
    u32 frame = cpu->gpr[1];
    for (u32 i = 0; i < BACKTRACE_MAX && get_ram_ptr(cpu, frame, 8, NULL); i++) {
        frame = mem_read32(cpu, frame);
        if (!get_ram_ptr(cpu, frame, 8, NULL))
            break;
        print_address("<-", mem_read32(cpu, frame + 4u));
    }

    qsort(g_rt.mmio, g_rt.mmio_count, sizeof(g_rt.mmio[0]), site_compare);
    printf("\nMMIO accesses : %" PRIu64 " total, %u distinct sites\n", g_rt.mmio_total, g_rt.mmio_count);
    printf("  device     dir  address   size  count       last      first pc  first lr\n");
    for (u32 i = 0; i < g_rt.mmio_count; i++) {
        const MmioSite* site = &g_rt.mmio[i];
        const char* device = mmio_device(site->ea);
        const char* name = sym_map_lookup(&g_rt.map, site->first_pc, NULL);
        printf("  %-10s %s  %08x  %u     %-10" PRIu64 "  %08" PRIx64 "  %08x  %08x  %s\n", device ? device : "UNKNOWN",
               site->is_write ? "wr" : "rd", site->ea, site->size, site->count, site->last_value, site->first_pc,
               site->first_lr, name ? name : "");
    }
    printf("MMIO outside known devices: %" PRIu64 "\n", g_rt.mmio_unknown);
}

/** Prints the guest word at each address in a comma-separated hex list. */
static void peek(CPUState* cpu, const char* list) {
    while (list && *list) {
        char* end = NULL;
        const u32 address = (u32)strtoul(list, &end, 16);
        if (end == list)
            break;
        printf("peek %08x = %08x\n", address, mem_read32(cpu, address));
        list = *end == ',' ? end + 1 : end;
    }
}

/** Finds the single extracted game in the folder of the extracted games. Returns false when there is none. */
static bool default_game(char* out, size_t size) {
    char games[PATH_SIZE];
    snprintf(games, sizeof(games), "%s/extracted", app_paths()->data);
    DIR* folder = opendir(games);
    if (!folder)
        return false;
    int count = 0;
    for (const struct dirent* entry = readdir(folder); entry; entry = readdir(folder)) {
        char file[2 * PATH_SIZE];
        snprintf(file, sizeof(file), "%s/%s/sys/main.dol", games, entry->d_name);
        if (entry->d_name[0] != '.' && access(file, F_OK) == 0 && ++count == 1)
            snprintf(out, size, "%s/%s", games, entry->d_name);
    }
    closedir(folder);
    return count == 1;
}

/**
 * Registers the native video library for an Aurora run: the render mode offsets come from the graphics layout, the
 * verified map is the file the runner loaded. Returns false, after the reasons are on stderr, when it refuses.
 */
static bool start_native_vi(CPUState* cpu, const char* layout_path, const char* verified_path) {
    ViRenderModeLayout layout;
    const bool has_layout = gx_layout_render_mode(layout_path, &layout.tv_mode, &layout.fb_width, &layout.efb_height);
    SymMap verified = {0};
    if (verified_path)
        sym_map_load(&verified, verified_path);
    const bool started =
        vi_native_register(cpu, &g_rt.map, &verified, has_layout ? &layout : NULL, gx_aurora_configure, 0);
    sym_map_free(&verified);
    if (!started)
        fprintf(stderr, "error: the native video library cannot start (reasons above); stopping\n");
    return started;
}

/** Writes given, or when it is NULL the default path of the disc's map file with the extension kind, to out. */
static void map_file(char out[PATH_SIZE], const char* given, const char* disc_id, const char* kind) {
    if (given)
        snprintf(out, PATH_SIZE, "%s", given);
    else
        snprintf(out, PATH_SIZE, "%s/maps/%s.%s", app_paths()->resources, disc_id, kind);
}

/** Fills files for the game disc_id. */
static void find_files(RunFiles* files, const Options* options, const char* disc_id) {
    map_file(files->map, options->map, disc_id, "map");
    map_file(files->verified_map, options->verified_map, disc_id, "verified.map");
    map_file(files->ax_layout, options->ax_layout, disc_id, "ax-layout");
    map_file(files->gx_layout, NULL, disc_id, "gx-layout");
    map_file(files->kpad_layout, options->kpad_layout, disc_id, "kpad-layout");
    map_file(files->mesh_layout, options->mesh_layout, disc_id, "mesh-layout");
}

/** Leaves out the screens before the title when ALCHEMILLA_SKIP_INTRO asks for it. */
static void skip_intro(CPUState* cpu, const char* disc_id) {
    if (!player_skip_intro())
        return;
    char list[PATH_SIZE];
    char error[128];
    map_file(list, NULL, disc_id, "skip-intro");
    if (skip_intro_apply(cpu, list, error, sizeof(error)))
        printf("skip intro    : on\n");
    else
        fprintf(stderr, "ALCHEMILLA_SKIP_INTRO: %s cannot be used: %s; the intro stays\n", list, error);
}

/** Releases the disc files, the symbol map, the module (when handle is set), MEM2 and the CPU. */
static void release(CPUState* cpu, void* handle) {
    dvd_shutdown();
    nand_shutdown();
    sym_map_free(&g_rt.map);
    if (handle)
        dlclose(handle);
    free(cpu->exram);
    cpu_free(cpu);
}

/** Stops the start-up after cpu_init succeeded: closes any window and capture, releases the rest and returns code. */
static int stop_before_run(CPUState* cpu, void* handle, int code) {
    gx_aurora_shutdown();
    audio_sink_finish();
    release(cpu, handle);
    return code;
}

/** Parses a whole text as an unsigned number, decimal or hexadecimal with 0x. Returns false otherwise. */
static bool parse_count(const char* text, u64* out) {
    const bool hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    const char* digits = hex ? text + 2 : text;
    if (hex ? !isxdigit((unsigned char)*digits) : !isdigit((unsigned char)*digits))
        return false;
    char* end = NULL;
    errno = 0;
    const unsigned long long value = strtoull(digits, &end, hex ? 16 : 10);
    if (*end || errno)
        return false;
    *out = value;
    return true;
}

/** Reads the command line into options. Returns false, with the reason or the usage on stderr, when it is wrong. */
static bool parse_options(int argc, char** argv, Options* options) {
    const struct {
        const char* name;
        const char** path;
    } paths[] = {
        {"--game", &options->game},
        {"--module", &options->module},
        {"--map", &options->map},
        {"--verified-map", &options->verified_map},
        {"--ax-layout", &options->ax_layout},
        {"--kpad-layout", &options->kpad_layout},
        {"--mesh-layout", &options->mesh_layout},
    };
    const struct {
        const char* name;
        u64* count;
        bool* given;
    } counts[] = {
        {"--limit", &options->limit, &options->limit_given},
        {"--retraces", &options->retraces, &options->retraces_given},
    };
    *options = (Options){.retraces = UINT64_MAX};
    for (int i = 1; i < argc; i += 2) {
        const char* value = i + 1 < argc ? argv[i + 1] : NULL;
        bool known = false;
        for (size_t k = 0; value && k < sizeof(paths) / sizeof(paths[0]); k++) {
            if (strcmp(argv[i], paths[k].name) == 0) {
                *paths[k].path = value;
                known = true;
            }
        }
        for (size_t k = 0; value && k < sizeof(counts) / sizeof(counts[0]); k++) {
            if (strcmp(argv[i], counts[k].name) != 0)
                continue;
            if (!parse_count(value, counts[k].count)) {
                fprintf(stderr, "error: %s %s is not a number\n", argv[i], value);
                return false;
            }
            *counts[k].given = true;
            known = true;
        }
        if (!known) {
            fprintf(stderr,
                    "usage: %s [--game <extracted dir>] [--module <g*_recomp.so>] [--map FILE] "
                    "[--verified-map FILE] [--ax-layout FILE] [--kpad-layout FILE] [--mesh-layout FILE] "
                    "[--limit N] [--retraces N]\n",
                    argv[0]);
            return false;
        }
    }
    return true;
}

/** Loads the game's executable, the boot data and the disc index into cpu. Returns false after saying why. */
static bool load_game(CPUState* cpu, const char* game_dir, DolLayout* layout, BootInfo* boot) {
    cpu->exram = (u8*)calloc(1, BOOT_MEM2_SIZE);
    if (!cpu->exram) {
        fprintf(stderr, "error: cannot allocate MEM2\n");
        return false;
    }
    cpu->exram_size = BOOT_MEM2_SIZE;
    char dol_path[PATH_SIZE];
    snprintf(dol_path, sizeof(dol_path), "%s/sys/main.dol", game_dir);
    if (!dol_load_into_ram(cpu, dol_path, layout) || !boot_setup(cpu, game_dir, layout, boot) || !dvd_init(game_dir))
        return false;
    if (!events_init(cpu)) {
        fprintf(stderr, "error: no room in the MEM1 arena for the interrupt context\n");
        return false;
    }
    printf("game %s: IOS%u, entry %08x, FST %08x (%u bytes)\n", boot->disc_id, boot->ios, layout->entry_point,
           boot->fst_address, boot->fst_size);
    return true;
}

/** Loads the symbol map and adds the verified one; a missing file leaves its symbols out. */
static void load_maps(const RunFiles* files) {
    if (sym_map_load(&g_rt.map, files->map))
        printf("loaded %u symbols from %s\n", g_rt.map.count, files->map);
    else
        memset(&g_rt.map, 0, sizeof(g_rt.map));
    if (sym_map_append(&g_rt.map, files->verified_map))
        printf("applied the verified symbols from %s (%u symbols in all)\n", files->verified_map, g_rt.map.count);
}

/** Loads the module given or the default one of disc_id. Returns 0, or the exit code after saying why it cannot. */
static int load_game_module(const char* given, const char* disc_id, void** handle) {
    char module_path[PATH_SIZE];
    if (given) {
        snprintf(module_path, sizeof(module_path), "%s", given);
    } else {
        const ModuleChoice choice =
            module_default_path(app_paths()->build, app_paths()->resources, disc_id, module_path, sizeof(module_path));
        if (choice == MODULE_NONE) {
            fprintf(stderr, "error: no built module for %s; run scripts/build-linux.sh or pass --module\n", disc_id);
            return 2;
        }
        if (choice == MODULE_UNOPTIMISED_FALLBACK)
            fprintf(stderr, "no optimised module for %s; using the level 0 module (slower)\n", disc_id);
        printf("default module: %s\n",
               choice == MODULE_OPTIMISED ? "optimised (level 3)" : "level 0 (no optimised module built)");
    }
    const int module_level = module_manifest_level(module_path);
    if (module_level < 0)
        printf("module level: unknown (no level in the module's manifest)\n");
    else
        printf("module level: %d\n", module_level);
    g_rt.module = load_module(handle, module_path);
    if (!g_rt.module)
        return 1;
    if (strncmp(g_rt.module->game_id, disc_id, 6) != 0) {
        fprintf(stderr, "error: module %s was built for %.6s, the game is %s\n", module_path, g_rt.module->game_id,
                disc_id);
        return 1;
    }
    printf("loaded module %s (%u code ranges)\n", module_path, g_rt.module->num_code_ranges);
    return 0;
}

/**
 * Replaces the sound, system, disc, storage and arithmetic libraries by name. gx_stand_ins also registers the graphics
 * stand-ins of a run whose graphics library is not replaced. Returns false after saying why it cannot.
 */
static bool start_libraries(CPUState* cpu, const RunFiles* files, const char* disc_id, GraphicsMode mode,
                            bool gx_stand_ins, bool play_session) {
    hooks_init(&g_rt.map);
    os_hooks_init(&g_rt.map);
    if (!rvlax_hooks_init(cpu, &g_rt.map, files->ax_layout)) {
        fprintf(stderr, "error: the native audio library cannot start (reason above); stopping\n");
        return false;
    }
    if (!ai_hooks_init(&g_rt.map)) {
        fprintf(stderr, "error: the native AI library cannot start (reason above); stopping\n");
        return false;
    }
    const char* capture = getenv("ALCHEMILLA_AUDIO_SINK_FILE");
    if (capture)
        audio_sink_to_wav(app_paths()->data, capture);
    nand_setup(disc_id, play_session);
    if (gx_stand_ins)
        gx_hooks_init(&g_rt.map);
    if (gx_stand_ins && mode == GRAPHICS_AURORA)
        gx_hooks_count_sync_calls(&g_rt.map);
    system_hooks_init(&g_rt.map);
    if (!stm_hooks_init(&g_rt.map, stop_for_game)) {
        fprintf(stderr, "error: the power and reset functions cannot be replaced (reason above); stopping\n");
        return false;
    }
    sc_hooks_init(&g_rt.map);
    dvd_hooks_init(&g_rt.map);
    nand_hooks_init(&g_rt.map);
    inflate_hooks_init(&g_rt.map, getenv("ALCHEMILLA_ZLIB"));
    mesh_hooks_init(&g_rt.map, files->mesh_layout);
    return true;
}

/** Replaces the controller libraries by name. Returns false after saying why it cannot. */
static bool start_controllers(CPUState* cpu, const RunFiles* files) {
    const WpadMode wpad_mode = wpad_game_kpad_requested() ? WPAD_MODE_GAME_KPAD : WPAD_MODE_NATIVE_KPAD;
    wpad_report_ignored_settings(wpad_mode);
    if (!wpad_hooks_init(&g_rt.map, getenv("ALCHEMILLA_PAD"), wpad_mode))
        return false;
    if (wpad_mode == WPAD_MODE_NATIVE_KPAD) {
        if (!kpad_hooks_init(cpu, &g_rt.map, files->verified_map, files->kpad_layout))
            return false;
        wpad_speaker_tap_init(&g_rt.map, files->verified_map);
    }
    return true;
}

/** Starts the video timing and the graphics of mode. Returns false after saying why it cannot. */
static bool start_graphics(CPUState* cpu, const RunFiles* files, GraphicsMode mode, bool byname) {
    timers_hooks_init(&g_rt.map);
    if (mode != GRAPHICS_AURORA) {
        timers_watch_vi_init(&g_rt.map);
        return mode != GRAPHICS_SHADOW || gx_shadow_init(cpu, &g_rt.map, files->verified_map, files->gx_layout);
    }
    if (!start_native_vi(cpu, files->gx_layout, files->verified_map))
        return false;
    camera_hooks_init(&g_rt.map, files->verified_map);
    char shots[PATH_SIZE];
    snprintf(shots, sizeof(shots), "%s/shots", app_paths()->data);
    if ((byname && !gx_byname_init(cpu, &g_rt.map, files->verified_map, files->gx_layout)) ||
        !gx_aurora_init(cpu, &g_rt.map, shots, is_interrupted))
        return false;
    realtime_start();
    host_sdl_start();
    timers_set_retrace_observer(window_retrace);
    return true;
}

/** Returns the graphics mode of the run and reports the settings that have no effect in it. */
static GraphicsMode graphics_mode(void) {
    const char* text = getenv("ALCHEMILLA_GX");
    if (text && strcmp(text, "aurora") == 0)
        return GRAPHICS_AURORA;
    const char* pace = getenv("ALCHEMILLA_PACE");
    if (pace && *pace)
        fprintf(stderr, "ALCHEMILLA_PACE needs ALCHEMILLA_GX=aurora; ignored\n");
    if (text && strcmp(text, "shadow") == 0)
        return GRAPHICS_SHADOW;
    if (text && *text)
        fprintf(stderr, "ALCHEMILLA_GX=%s is not a mode (use aurora or shadow); running headless\n", text);
    if (gx_byname_requested(false))
        fprintf(stderr, "ALCHEMILLA_GX_BYNAME needs ALCHEMILLA_GX=aurora or shadow; ignored\n");
    return GRAPHICS_NONE;
}

/** Applies the diagnostic settings of the hooks. */
static void start_diagnostics(void) {
    hooks_add_skips(getenv("ALCHEMILLA_SKIP"));
    hooks_add_watches(getenv("ALCHEMILLA_WATCH"));
    hooks_enable_log(getenv("ALCHEMILLA_CALLS") != NULL);
    const char* tail = getenv("ALCHEMILLA_TAIL");
    hooks_enable_tail(tail ? (u32)strtoul(tail, NULL, 0) : 0u);
}

/** Connects cpu to the runner's memory, call and instruction handlers and sets it to the entry point. */
static void connect_cpu(CPUState* cpu, u32 entry_point) {
    cpu->external_read = external_read;
    cpu->external_write = external_write;
    cpu->external_user_data = cpu;
    cpu->host_call = hooks_dispatch;
    hooks_set_module(g_rt.module->dispatch);
    cpu->instruction_fallback = interp_instruction;
    cpu->spr_read = interp_spr_read;
    cpu->spr_write = interp_spr_write;
    cpu->cache_control = interp_cache_control;
    cpu->pc = entry_point;
    if (g_rt.module->on_state_loaded)
        g_rt.module->on_state_loaded(cpu);
}

/** Prints the report of every part of the run and closes the capture, the window and the sound. */
static void finish_run(CPUState* cpu, RunStop stop) {
    report(cpu, stop);
    system_report();
    stm_report();
    sc_report();
    wpad_report();
    kpad_hooks_report();
    audio_sink_finish();
    rvlax_hooks_report();
    ai_report();
    audio_report();
    realtime_report();
    dvd_report(&g_rt.map);
    nand_report();
    inflate_hooks_report();
    mesh_hooks_report();
    camera_hooks_report();
    threads_report(cpu, &g_rt.map);
    hooks_report(&g_rt.map);
    hooks_report_tail(&g_rt.map);
    gx_aurora_report();
    gx_hooks_report();
    gx_shadow_report();
    vi_native_report();
    state_report();
    host_sdl_stop();
    realtime_stop();
    gx_aurora_shutdown();
    peek(cpu, getenv("ALCHEMILLA_PEEK"));
}

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, &options))
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    const GraphicsMode mode = graphics_mode();
    if (mode == GRAPHICS_AURORA && !options.game) {
        const GxFirstRun first = gx_aurora_first_run(is_interrupted);
        if (first != GX_FIRST_RUN_GO_ON) {
            gx_aurora_shutdown();
            return first == GX_FIRST_RUN_ENDED ? 0 : 1;
        }
    }
    char game_dir[4096];
    if (options.game) {
        snprintf(game_dir, sizeof(game_dir), "%s", options.game);
    } else if (!default_game(game_dir, sizeof(game_dir))) {
        fprintf(stderr, "error: pass --game <extracted dir> (the folder with sys/ and files/)\n");
        gx_aurora_shutdown();
        return 2;
    }

    CPUState cpu;
    if (!cpu_init(&cpu)) {
        gx_aurora_shutdown();
        return 1;
    }
    DolLayout layout;
    BootInfo boot;
    void* handle = NULL;
    if (!load_game(&cpu, game_dir, &layout, &boot))
        return stop_before_run(&cpu, NULL, 1);
    static RunFiles files;
    find_files(&files, &options, boot.disc_id);
    load_maps(&files);
    const int problem = load_game_module(options.module, boot.disc_id, &handle);
    if (problem)
        return stop_before_run(&cpu, handle, problem);

    const bool limited = options.limit_given || options.retraces_given;
    const bool play_session = nand_play_session(mode == GRAPHICS_AURORA, limited);
    const bool byname = mode == GRAPHICS_AURORA && gx_byname_requested(true);
    const char* trace = getenv("ALCHEMILLA_TRACE");
    g_rt.trace_budget = trace ? strtoull(trace, NULL, 0) : 0;
    if (!start_libraries(&cpu, &files, boot.disc_id, mode, !byname, play_session) || !start_controllers(&cpu, &files))
        return stop_before_run(&cpu, handle, 2);
    if (!start_graphics(&cpu, &files, mode, byname))
        return stop_before_run(&cpu, handle, 1);
    events_set_runner(guest_call);
    events_set_scheduler(sym_map_address_of(&g_rt.map, "__OSReschedule"),
                         sym_map_address_of(&g_rt.map, "OSLoadContext"));
    skip_intro(&cpu, boot.disc_id);
    start_diagnostics();
    connect_cpu(&cpu, layout.entry_point);

    g_rt.dispatch_limit =
        player_dispatch_limit(options.limit_given ? &options.limit : NULL, options.retraces_given, play_session);
    if (g_rt.dispatch_limit == UINT64_MAX)
        printf("running from %08x (no dispatch limit)\n", cpu.pc);
    else
        printf("running from %08x (limit %" PRIu64 " dispatches)\n", cpu.pc, g_rt.dispatch_limit);
    g_rt.retrace_limit = options.retraces;
    g_cpu = &cpu;
    state_init(boot.disc_id, runner_state);
    const RunStop stop = run(&cpu);
    finish_run(&cpu, stop);
    release(&cpu, handle);
    return stop == STOP_IDLE || stop == STOP_SIGNAL || stop == STOP_GAME ? 0 : 1;
}
