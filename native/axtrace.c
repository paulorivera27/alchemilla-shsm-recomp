// SPDX-License-Identifier: GPL-3.0-or-later
#include "axtrace.h"

#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOT_MAX 64u
#define VOICE_MAX 64u
#define WINDOW_MAX 0x400u
#define WORDS (WINDOW_MAX / 4u)
#define CALL_LINES_MAX 600u
#define FRAME_LINES_MAX 300u
#define SAMPLES 4u
#define CALL_DEPTH_MAX 8u
#define RANGE_COUNT_MAX 0x100u

typedef struct Slot {
    char name[64];
    u32 address;
    bool voice;
    bool acquire;
    bool registers;
    u64 calls;
    u8 touched[WINDOW_MAX];
} Slot;

typedef struct Call {
    Slot* slot;
    u32 voice_ptr;
    bool used;
    u8 before[WINDOW_MAX];
} Call;

typedef struct Voice {
    u32 ptr;
    u8 shadow[WINDOW_MAX];
    u8 entry[WINDOW_MAX];
} Voice;

typedef struct WordStats {
    u64 count;
    u32 samples[SAMPLES][2];
    u32 sample_count;
} WordStats;

static u32 g_window = 0x300u;
static u64 g_dump_frame;
static const char* g_peek;
static u32 g_range[3];
static const SymMap* g_map;
static FILE* g_out;
static Slot g_slots[SLOT_MAX];
static Call g_pending[CALL_DEPTH_MAX];
static u32 g_slot_count;
static Voice g_voices[VOICE_MAX];
static u32 g_voice_count;
static u32 g_call_lines;
static u32 g_frame_lines;
static u64 g_frames;
static WordStats g_outside[WORDS];
static WordStats g_inside[WORDS];

/** Returns a host pointer to the voice window at addr, or NULL when it is not in RAM. */
static u8* window(CPUState* cpu, u32 addr) {
    return get_ram_ptr(cpu, addr, g_window, NULL);
}

static Voice* find_voice(u32 ptr) {
    for (u32 i = 0; i < g_voice_count; i++)
        if (g_voices[i].ptr == ptr)
            return &g_voices[i];
    return NULL;
}

/** Remembers a voice the game acquired and takes the first shadow copy of its structure. */
static void add_voice(CPUState* cpu, u32 ptr) {
    if (!ptr || find_voice(ptr) || g_voice_count == VOICE_MAX)
        return;
    u8* w = window(cpu, ptr);
    if (!w)
        return;
    Voice* v = &g_voices[g_voice_count++];
    v->ptr = ptr;
    memcpy(v->shadow, w, g_window);
    memcpy(v->entry, w, g_window);
}

static void add_sample(WordStats* s, u32 before, u32 after) {
    s->count++;
    for (u32 i = 0; i < s->sample_count; i++)
        if (s->samples[i][0] == before && s->samples[i][1] == after)
            return;
    if (s->sample_count < SAMPLES) {
        s->samples[s->sample_count][0] = before;
        s->samples[s->sample_count][1] = after;
        s->sample_count++;
    }
}

static u32 be32(const u8* p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

/** Prints the runs of bytes that differ between two copies of a voice window. */
static void print_runs(const u8* a, const u8* b, u8* touched) {
    for (u32 i = 0; i < g_window;) {
        if (a[i] == b[i]) {
            i++;
            continue;
        }
        u32 j = i;
        while (j < g_window && a[j] != b[j])
            j++;
        fprintf(g_out, "    changed +0x%03x len %u:", i, j - i);
        for (u32 k = i; k < j && k < i + 16u; k++)
            fprintf(g_out, " %02x", a[k]);
        fprintf(g_out, " ->");
        for (u32 k = i; k < j && k < i + 16u; k++)
            fprintf(g_out, " %02x", b[k]);
        fprintf(g_out, "\n");
        if (touched)
            for (u32 k = i; k < j; k++)
                touched[k] = 1;
        i = j;
    }
}

/** Counts the words that differ between a voice's two copies into stats. */
static void count_words(const Voice* v, const u8* base, const u8* now, WordStats* stats, const char* tag) {
    for (u32 w = 0; w < g_window / 4u; w++) {
        const u32 a = be32(base + w * 4u);
        const u32 b = be32(now + w * 4u);
        if (a == b)
            continue;
        add_sample(&stats[w], a, b);
        if (g_frame_lines < FRAME_LINES_MAX) {
            g_frame_lines++;
            fprintf(g_out, "FRAME %" PRIu64 " %s voice %u +0x%03x %08x -> %08x\n", g_frames, tag, (u32)(v - g_voices),
                    w * 4u, a, b);
        }
    }
}

static void dump_range(CPUState* cpu, const char* when);
static void print_peeks(CPUState* cpu, const char* when);
static void add_slot(const char* name, u32 address, bool voice, bool acquire, bool at);

/** Keeps the bytes a setter changed out of the frame function's own diff. */
static void adopt_changes(Voice* v, const u8* before, const u8* after) {
    for (u32 i = 0; i < g_window; i++)
        if (before[i] != after[i])
            v->entry[i] = after[i];
}

static void exit_call(CPUState* cpu, void* context) {
    Call* c = (Call*)context;
    Slot* s = c->slot;
    const u32 ret = cpu->gpr[3];
    if (!strcmp(s->name, "AXInit")) {
        dump_range(cpu, "after AXInit");
        print_peeks(cpu, "after AXInit");
    }
    if (s->calls <= 8u || g_call_lines < CALL_LINES_MAX) {
        g_call_lines++;
        fprintf(g_out, "RET  %s -> %08x\n", s->name, ret);
    }
    if (s->acquire && ret) {
        Voice* known = find_voice(ret);
        u8* after = window(cpu, ret);
        if (known && after) {
            fprintf(g_out, "  acquire changed a known voice (index %u):\n", (u32)(known - g_voices));
            print_runs(known->shadow, after, s->touched);
            adopt_changes(known, known->shadow, after);
            memcpy(known->shadow, after, g_window);
        } else {
            add_voice(cpu, ret);
        }
    }
    if (c->voice_ptr) {
        u8* after = window(cpu, c->voice_ptr);
        if (after) {
            if (s->calls <= 8u || g_call_lines < CALL_LINES_MAX)
                print_runs(c->before, after, s->touched);
            else
                for (u32 i = 0; i < g_window; i++)
                    if (c->before[i] != after[i])
                        s->touched[i] = 1;
            Voice* v = find_voice(c->voice_ptr);
            if (v) {
                adopt_changes(v, c->before, after);
                memcpy(v->shadow, after, g_window);
            }
        }
    }
    c->used = false;
}

static bool entry(CPUState* cpu, u32 index) {
    Slot* s = &g_slots[index];
    s->calls++;
    Call* c = NULL;
    for (u32 i = 0; i < CALL_DEPTH_MAX; i++) {
        if (g_pending[i].used && !hooks_return_pending(&g_pending[i]))
            g_pending[i].used = false;
        if (!c && !g_pending[i].used)
            c = &g_pending[i];
    }
    if (!c) {
        fprintf(stderr, "[axtrace] more than %u calls in progress, %s not traced\n", CALL_DEPTH_MAX, s->name);
        return false;
    }
    c->slot = s;
    c->used = true;
    c->voice_ptr = 0;
    if (!strcmp(s->name, "AXInit"))
        print_peeks(cpu, "before AXInit");
    if (s->voice) {
        u8* w = window(cpu, cpu->gpr[3]);
        if (w) {
            c->voice_ptr = cpu->gpr[3];
            memcpy(c->before, w, g_window);
        }
    }
    if (s->calls <= 8u || g_call_lines < CALL_LINES_MAX) {
        g_call_lines++;
        u32 offset = 0;
        const char* caller = sym_map_lookup(g_map, cpu->lr, &offset);
        fprintf(g_out,
                "CALL %s #%" PRIu64 " frame %" PRIu64 " lr %08x (%s+0x%x) r3-r8 %08x %08x %08x %08x %08x %08x f1 %g\n",
                s->name, s->calls, g_frames, cpu->lr, caller ? caller : "?", offset, cpu->gpr[3], cpu->gpr[4],
                cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8], cpu->fpr[1]);
        if (cpu->gpr[3] >= 0x80000000u && get_ram_ptr(cpu, cpu->gpr[3], 16, NULL))
            fprintf(g_out, "  *r3: %08x %08x %08x %08x\n", mem_read32(cpu, cpu->gpr[3]),
                    mem_read32(cpu, cpu->gpr[3] + 4u), mem_read32(cpu, cpu->gpr[3] + 8u),
                    mem_read32(cpu, cpu->gpr[3] + 12u));
    }
    if (s->registers && cpu->gpr[3]) {
        bool known = false;
        for (u32 i = 0; i < g_slot_count; i++)
            known = known || g_slots[i].address == cpu->gpr[3];
        if (!known) {
            char label[48];
            snprintf(label, sizeof(label), "cb_%s_%u", s->name + 2, g_slot_count);
            add_slot(label, cpu->gpr[3], false, false, true);
        }
    }
    if (!hooks_after(cpu, exit_call, c)) {
        fprintf(stderr, "[axtrace] return of %s not watched\n", s->name);
        c->used = false;
    }
    return false;
}

#define HANDLER(n)                                                                                                     \
    static bool handler_##n(CPUState* cpu) {                                                                           \
        return entry(cpu, n);                                                                                          \
    }
HANDLER(0)
HANDLER(1)
HANDLER(2)
HANDLER(3)
HANDLER(4)
HANDLER(5)
HANDLER(6)
HANDLER(7)
HANDLER(8)
HANDLER(9)
HANDLER(10)
HANDLER(11)
HANDLER(12)
HANDLER(13)
HANDLER(14)
HANDLER(15)
HANDLER(16)
HANDLER(17)
HANDLER(18)
HANDLER(19)
HANDLER(20)
HANDLER(21)
HANDLER(22)
HANDLER(23)
HANDLER(24)
HANDLER(25)
HANDLER(26)
HANDLER(27)
HANDLER(28)
HANDLER(29)
HANDLER(30)
HANDLER(31)
HANDLER(32)
HANDLER(33)
HANDLER(34)
HANDLER(35)
HANDLER(36)
HANDLER(37)
HANDLER(38)
HANDLER(39)
HANDLER(40)
HANDLER(41)
HANDLER(42)
HANDLER(43)
HANDLER(44)
HANDLER(45)
HANDLER(46)
HANDLER(47)
HANDLER(48)
HANDLER(49)
HANDLER(50)
HANDLER(51)
HANDLER(52)
HANDLER(53)
HANDLER(54)
HANDLER(55)
HANDLER(56)
HANDLER(57)
HANDLER(58)
HANDLER(59)
HANDLER(60)
HANDLER(61)
HANDLER(62)
HANDLER(63)

static HookFilterFn const g_handlers[SLOT_MAX] = {
    handler_0,  handler_1,  handler_2,  handler_3,  handler_4,  handler_5,  handler_6,  handler_7,
    handler_8,  handler_9,  handler_10, handler_11, handler_12, handler_13, handler_14, handler_15,
    handler_16, handler_17, handler_18, handler_19, handler_20, handler_21, handler_22, handler_23,
    handler_24, handler_25, handler_26, handler_27, handler_28, handler_29, handler_30, handler_31,
    handler_32, handler_33, handler_34, handler_35, handler_36, handler_37, handler_38, handler_39,
    handler_40, handler_41, handler_42, handler_43, handler_44, handler_45, handler_46, handler_47,
    handler_48, handler_49, handler_50, handler_51, handler_52, handler_53, handler_54, handler_55,
    handler_56, handler_57, handler_58, handler_59, handler_60, handler_61, handler_62, handler_63,
};

static void frame_exit(CPUState* cpu, void* context) {
    (void)context;
    for (u32 i = 0; i < g_voice_count; i++) {
        Voice* v = &g_voices[i];
        u8* now = window(cpu, v->ptr);
        if (!now)
            continue;
        count_words(v, v->entry, now, g_inside, "inside");
        memcpy(v->shadow, now, g_window);
    }
}

/** Writes every structure of the array named by THAWMERE_AXTRACE_RANGE (base, count, stride in hexadecimal). */
static void dump_range(CPUState* cpu, const char* when) {
    if (!g_range[1])
        return;
    fprintf(g_out, "RANGE %s\n", when);
    for (u32 i = 0; i < g_range[1]; i++) {
        const u32 address = g_range[0] + i * g_range[2];
        const u8* now = window(cpu, address);
        if (!now)
            continue;
        bool any = false;
        for (u32 w = 0; w < g_window / 4u; w++)
            any = any || be32(now + w * 4u) != 0;
        fprintf(g_out, "  element %u at %08x%s", i, address, any ? ":" : " all zero\n");
        if (!any)
            continue;
        for (u32 w = 0; w < g_window / 4u; w++)
            if (be32(now + w * 4u))
                fprintf(g_out, " +%03x=%08x", w * 4u, be32(now + w * 4u));
        fprintf(g_out, "\n");
    }
}

/** Writes the guest words named by THAWMERE_AXTRACE_PEEK. */
static void print_peeks(CPUState* cpu, const char* when) {
    if (!g_peek)
        return;
    fprintf(g_out, "PEEK %s\n", when);
    for (const char* p = g_peek; p && *p;) {
        char* end = NULL;
        const u32 address = (u32)strtoul(p, &end, 16);
        if (end == p)
            break;
        if (get_ram_ptr(cpu, address, 4, NULL))
            fprintf(g_out, "  %08x = %08x\n", address, mem_read32(cpu, address));
        else
            fprintf(g_out, "  %08x outside RAM\n", address);
        p = *end == ',' ? end + 1 : end;
    }
}

/** Writes every known voice structure, and the guest words named by THAWMERE_AXTRACE_PEEK, at the dump frame. */
static void dump(CPUState* cpu) {
    fprintf(g_out, "DUMP at frame %" PRIu64 "\n", g_frames);
    for (const char* p = g_peek; p && *p;) {
        char* end = NULL;
        const u32 address = (u32)strtoul(p, &end, 16);
        if (end == p)
            break;
        if (get_ram_ptr(cpu, address, 4, NULL))
            fprintf(g_out, "  peek %08x = %08x\n", address, mem_read32(cpu, address));
        else
            fprintf(g_out, "  peek %08x outside RAM\n", address);
        p = *end == ',' ? end + 1 : end;
    }
    for (u32 i = 0; i < g_voice_count; i++) {
        const u8* now = window(cpu, g_voices[i].ptr);
        if (!now)
            continue;
        fprintf(g_out, "  voice %u at %08x:", i, g_voices[i].ptr);
        for (u32 w = 0; w < g_window / 4u; w++)
            fprintf(g_out, "%s%08x", w % 8u ? " " : "\n    ", be32(now + w * 4u));
        fprintf(g_out, "\n");
    }
}

static bool frame_entry(CPUState* cpu) {
    g_frames++;
    if (g_dump_frame && g_frames == g_dump_frame)
        dump(cpu);
    if (g_dump_frame && g_frames == g_dump_frame)
        dump_range(cpu, "at the dump frame");
    for (u32 i = 0; i < g_voice_count; i++) {
        Voice* v = &g_voices[i];
        u8* now = window(cpu, v->ptr);
        if (!now)
            continue;
        count_words(v, v->shadow, now, g_outside, "outside");
        memcpy(v->entry, now, g_window);
    }
    if (!hooks_after(cpu, frame_exit, NULL))
        fprintf(stderr, "[axtrace] return of the frame function not watched\n");
    return false;
}

static u32 gcd(u32 a, u32 b) {
    while (b) {
        const u32 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static int compare_u32(const void* a, const void* b) {
    const u32 x = *(const u32*)a;
    const u32 y = *(const u32*)b;
    return x < y ? -1 : x > y;
}

static void print_stats(const char* title, const WordStats* stats) {
    fprintf(g_out, "%s (voice-structure words that changed, count over all voices and frames):\n", title);
    for (u32 w = 0; w < g_window / 4u; w++) {
        if (!stats[w].count)
            continue;
        fprintf(g_out, "  +0x%03x count %" PRIu64 ":", w * 4u, stats[w].count);
        for (u32 k = 0; k < stats[w].sample_count; k++)
            fprintf(g_out, " %08x->%08x", stats[w].samples[k][0], stats[w].samples[k][1]);
        fprintf(g_out, "\n");
    }
}

void axtrace_finish(void) {
    if (!g_out)
        return;
    fprintf(g_out, "\n=== summary ===\nframes %" PRIu64 ", voices seen %u\n", g_frames, g_voice_count);
    u32 pointers[VOICE_MAX];
    for (u32 i = 0; i < g_voice_count; i++)
        pointers[i] = g_voices[i].ptr;
    qsort(pointers, g_voice_count, sizeof(u32), compare_u32);
    u32 stride = 0;
    for (u32 i = 1; i < g_voice_count; i++)
        stride = gcd(stride, pointers[i] - pointers[i - 1]);
    fprintf(g_out, "voice pointers:");
    for (u32 i = 0; i < g_voice_count; i++)
        fprintf(g_out, " %08x", pointers[i]);
    fprintf(g_out, "\nstride (gcd of differences) 0x%x, lowest pointer %08x\n", stride,
            g_voice_count ? pointers[0] : 0u);
    for (u32 i = 0; i < g_slot_count; i++) {
        const Slot* s = &g_slots[i];
        fprintf(g_out, "slot %-28s addr %08x calls %" PRIu64 "%s", s->name, s->address, s->calls,
                s->voice || s->acquire ? " touched:" : "\n");
        if (!s->voice && !s->acquire)
            continue;
        for (u32 j = 0; j < g_window;) {
            if (!s->touched[j]) {
                j++;
                continue;
            }
            u32 k = j;
            while (k < g_window && s->touched[k])
                k++;
            fprintf(g_out, " +0x%03x..+0x%03x", j, k - 1u);
            j = k;
        }
        fprintf(g_out, "\n");
    }
    print_stats("changes seen at frame entry (outside the frame function)", g_outside);
    print_stats("changes made inside the frame function", g_inside);
    fclose(g_out);
    g_out = NULL;
}

static void add_slot(const char* name, u32 address, bool voice, bool acquire, bool at) {
    if (g_slot_count >= SLOT_MAX) {
        fprintf(stderr, "[axtrace] all %u slots in use, %s not traced\n", SLOT_MAX, name);
        return;
    }
    Slot* s = &g_slots[g_slot_count];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->address = address;
    s->voice = voice;
    s->acquire = acquire;
    const bool ok = at ? hooks_filter_at(address, s->name, g_handlers[g_slot_count])
                       : hooks_filter(g_map, s->name, g_handlers[g_slot_count]);
    if (ok)
        g_slot_count++;
    else
        fprintf(stderr, "[axtrace] %s not hooked\n", name);
}

void axtrace_init(const SymMap* map) {
    const char* path = getenv("THAWMERE_AXTRACE");
    if (!path || !*path)
        return;
    g_map = map;
    const char* size = getenv("THAWMERE_AXTRACE_WINDOW");
    if (size && strtoul(size, NULL, 16) >= 0x40u && strtoul(size, NULL, 16) <= WINDOW_MAX)
        g_window = (u32)strtoul(size, NULL, 16) & ~3u;
    const char* dump_frame = getenv("THAWMERE_AXTRACE_DUMP");
    g_dump_frame = dump_frame ? strtoull(dump_frame, NULL, 10) : 0;
    g_peek = getenv("THAWMERE_AXTRACE_PEEK");
    const char* range = getenv("THAWMERE_AXTRACE_RANGE");
    if (range) {
        u32 fields[3] = {0, 0, 0};
        if (sscanf(range, "%x,%x,%x", &fields[0], &fields[1], &fields[2]) == 3 && fields[2] != 0 &&
            fields[1] <= RANGE_COUNT_MAX)
            memcpy(g_range, fields, sizeof(g_range));
        else
            fprintf(stderr, "[axtrace] THAWMERE_AXTRACE_RANGE needs base,count,stride with a count up to %x\n",
                    RANGE_COUNT_MAX);
    }
    g_out = fopen(path, "w");
    if (!g_out) {
        fprintf(stderr, "[axtrace] cannot open %s\n", path);
        return;
    }
    setvbuf(g_out, NULL, _IOLBF, 0);
    static const struct {
        const char* name;
        bool voice;
        bool acquire;
        bool registers;
    } names[] = {{"AXInit", false, false, false},
                 {"AXQuit", false, false, false},
                 {"AXIsInit", false, false, false},
                 {"AXAcquireVoice", false, true, false},
                 {"AXFreeVoice", true, false, false},
                 {"AXRegisterCallback", false, false, true},
                 {"AXSetMode", false, false, false},
                 {"AXGetMode", false, false, false},
                 {"AXGetAuxAReturnVolume", false, false, false},
                 {"AXGetAuxBReturnVolume", false, false, false},
                 {"AXGetAuxCReturnVolume", false, false, false},
                 {"AXSetAuxAReturnVolume", false, false, false},
                 {"AXSetAuxBReturnVolume", false, false, false},
                 {"AXSetAuxCReturnVolume", false, false, false},
                 {"AXRegisterAuxACallback", false, false, true},
                 {"AXRegisterAuxBCallback", false, false, true},
                 {"AXRegisterAuxCCallback", false, false, true},
                 {"AXGetAuxACallback", false, false, false},
                 {"AXRmtGetSamples", false, false, false},
                 {"AXRmtAdvancePtr", false, false, false},
                 {"AXGetMaxVoices", false, false, false},
                 {"AXSetVoiceState", true, false, false},
                 {"AXSetVoiceType", true, false, false},
                 {"AXSetVoiceSrcType", true, false, false},
                 {"AXSetVoiceAddr", true, false, false},
                 {"AXSetVoiceAdpcm", true, false, false},
                 {"AXSetVoiceSrc", true, false, false},
                 {"AXSetVoiceSrcRatio", true, false, false},
                 {"AXSetVoiceAdpcmLoop", true, false, false},
                 {"AXSetVoiceLpf", true, false, false},
                 {"AXSetVoiceLpfCoefs", true, false, false}};
    for (u32 i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        const u32 before = g_slot_count;
        add_slot(names[i].name, sym_map_address_of(map, names[i].name), names[i].voice, names[i].acquire, false);
        if (g_slot_count != before)
            g_slots[before].registers = names[i].registers;
    }
    const char* at = getenv("THAWMERE_AXTRACE_AT");
    while (at && *at) {
        char* end = NULL;
        const u32 address = (u32)strtoul(at, &end, 16);
        if (end == at || *end != ':') {
            fprintf(stderr, "[axtrace] THAWMERE_AXTRACE_AT entries are address:label, stopped at \"%s\"\n", at);
            break;
        }
        char label[48];
        u32 n = 0;
        for (end++; *end && *end != ','; end++)
            if (n + 1u < sizeof(label))
                label[n++] = *end;
        label[n] = 0;
        if (address && n)
            add_slot(label, address, true, false, true);
        else
            fprintf(stderr, "[axtrace] THAWMERE_AXTRACE_AT entry with address 0 or no label skipped\n");
        at = *end == ',' ? end + 1 : end;
    }
    if (!hooks_filter(map, "__AXOutNewFrame", frame_entry))
        fprintf(stderr, "[axtrace] __AXOutNewFrame not hooked\n");
    atexit(axtrace_finish);
}
