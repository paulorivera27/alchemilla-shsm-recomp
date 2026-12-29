// SPDX-License-Identifier: GPL-3.0-or-later
#include "sc.h"

#include "events.h"
#include "hooks.h"
#include "nand.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SC_SYSCONF_PATH "/shared2/sys/SYSCONF"
#define SC_FILE_SIZE 0x4000u
#define SC_FOOTER_OFFSET 0x3FFCu
#define SC_HEADER_SIZE 6u
#define SC_NAND_NOEXISTS (-12)

#define SC_LOG_LINES_MAX 16u
#define SC_BOOL_TRUE 1u
#define SC_BOOL_FALSE 0u
#define SC_ANY 0xFFFFFFFFu

#define SC_DINF_SIZE 0x461u
#define SC_CDIF_SIZE 0x205u
#define SC_IDLE_SIZE 2u

#define SC_ASPECT_4_3 0u
#define SC_ASPECT_16_9 1u

typedef enum {
    TYPE_BIG_ARRAY = 1,
    TYPE_SMALL_ARRAY = 2,
    TYPE_BYTE = 3,
    TYPE_SHORT = 4,
    TYPE_LONG = 5,
    TYPE_LONG_LONG = 6,
    TYPE_BOOL = 7
} ItemType;

typedef enum {
    ROW_ASPECT,
    ROW_DISPLAY_OFFSET,
    ROW_LANGUAGE,
    ROW_SCREEN_SAVER,
    ROW_SOUND,
    ROW_COUNTER_BIAS,
    ROW_IDLE,
    ROW_SENSIBILITY,
    ROW_MOTOR,
    ROW_BAR,
    ROW_SPEAKER,
    ROW_DEVICES,
    ROW_COMPANIONS,
    ROW_COUNT
} Row;

typedef struct {
    const char* name;
    u8 type;
    u16 size;
    u32 min;
    u32 max;
    u32 fallback;
} RowSpec;

static const RowSpec g_rows[ROW_COUNT] = {
    [ROW_ASPECT] = {"IPL.AR", TYPE_BYTE, 1, 0, 1, SC_ASPECT_16_9},
    [ROW_DISPLAY_OFFSET] = {"IPL.DH", TYPE_BYTE, 1, 0, SC_ANY, 0},
    [ROW_LANGUAGE] = {"IPL.LNG", TYPE_BYTE, 1, 0, 9, 1},
    [ROW_SCREEN_SAVER] = {"IPL.SSV", TYPE_BYTE, 1, 0, 1, 0},
    [ROW_SOUND] = {"IPL.SND", TYPE_BYTE, 1, 0, 2, 1},
    [ROW_COUNTER_BIAS] = {"IPL.CB", TYPE_LONG, 4, 0, SC_ANY, 0},
    [ROW_IDLE] = {"IPL.IDL", TYPE_SMALL_ARRAY, SC_IDLE_SIZE, 0, SC_ANY, 0},
    [ROW_SENSIBILITY] = {"BT.SENS", TYPE_LONG, 4, 0, 5, 2},
    [ROW_MOTOR] = {"BT.MOT", TYPE_BYTE, 1, 0, 1, 1},
    [ROW_BAR] = {"BT.BAR", TYPE_BYTE, 1, 0, 1, 0},
    [ROW_SPEAKER] = {"BT.SPKV", TYPE_BYTE, 1, 0, 127, 89},
    [ROW_DEVICES] = {"BT.DINF", TYPE_BIG_ARRAY, SC_DINF_SIZE, 0, SC_ANY, 0},
    [ROW_COMPANIONS] = {"BT.CDIF", TYPE_BIG_ARRAY, SC_CDIF_SIZE, 0, SC_ANY, 0},
};

typedef struct {
    Row row;
    const char* label;
    const char* variable;
    const char* const* words;
    u32 word_count;
} Setting;

static const char* const g_language_words[] = {
    "japanese",
    "english",
    "german",
    "french",
    "spanish",
    "italian",
    "dutch",
    "simplified-chinese",
    "traditional-chinese",
    "korean",
};
static const char* const g_sound_words[] = {"mono", "stereo", "surround"};
static const char* const g_switch_words[] = {"off", "on"};

#define SC_WORDS(words) words, sizeof(words) / sizeof((words)[0])

static const Setting g_settings[] = {
    {ROW_LANGUAGE, "language", "ALCHEMILLA_LANGUAGE", SC_WORDS(g_language_words)},
    {ROW_SOUND, "sound", "ALCHEMILLA_SOUND", SC_WORDS(g_sound_words)},
    {ROW_SCREEN_SAVER, "screen saver", "ALCHEMILLA_SCREENSAVER", SC_WORDS(g_switch_words)},
};

#define SC_SETTING_COUNT (sizeof(g_settings) / sizeof(g_settings[0]))

typedef enum {
    FN_INIT,
    FN_CHECK_STATUS,
    FN_FLUSH,
    FN_ASPECT,
    FN_DISPLAY_OFFSET,
    FN_LANGUAGE,
    FN_SCREEN_SAVER,
    FN_SOUND,
    FN_COUNTER_BIAS,
    FN_IDLE,
    FN_SENSIBILITY,
    FN_MOTOR,
    FN_BAR,
    FN_SPEAKER,
    FN_SET_MOTOR,
    FN_SET_SPEAKER,
    FN_GET_DEVICES,
    FN_GET_COMPANIONS,
    FN_SET_DEVICES,
    FN_SET_COMPANIONS,
    FN_PRODUCT_AREA,
    FN_GAME_REGION,
    FN_OTHER_FIRST,
    FN_FIND_BYTES = FN_OTHER_FIRST,
    FN_FIND_U8,
    FN_FIND_S8,
    FN_FIND_U32,
    FN_REPLACE_BYTES,
    FN_REPLACE_U8,
    FN_FLUSH_SYNC_CALLBACK,
    FN_RELOAD,
    FN_PRODUCT_STRING,
    FN_COUNT
} Fn;

static const char* const g_fn_names[FN_COUNT] = {
    [FN_INIT] = "SCInit",
    [FN_CHECK_STATUS] = "SCCheckStatus",
    [FN_FLUSH] = "SCFlushAsync",
    [FN_ASPECT] = "SCGetAspectRatio",
    [FN_DISPLAY_OFFSET] = "SCGetDisplayOffsetH",
    [FN_LANGUAGE] = "SCGetLanguage",
    [FN_SCREEN_SAVER] = "SCGetScreenSaverMode",
    [FN_SOUND] = "SCGetSoundMode",
    [FN_COUNTER_BIAS] = "SCGetCounterBias",
    [FN_IDLE] = "SCGetIdleMode",
    [FN_SENSIBILITY] = "SCGetBtDpdSensibility",
    [FN_MOTOR] = "SCGetWpadMotorMode",
    [FN_BAR] = "SCGetWpadSensorBarPosition",
    [FN_SPEAKER] = "SCGetWpadSpeakerVolume",
    [FN_SET_MOTOR] = "SCSetWpadMotorMode",
    [FN_SET_SPEAKER] = "SCSetWpadSpeakerVolume",
    [FN_GET_DEVICES] = "SCGetBtDeviceInfoArray",
    [FN_GET_COMPANIONS] = "SCGetBtCmpDevInfoArray",
    [FN_SET_DEVICES] = "SCSetBtDeviceInfoArray",
    [FN_SET_COMPANIONS] = "SCSetBtCmpDevInfoArray",
    [FN_PRODUCT_AREA] = "SCGetProductArea",
    [FN_GAME_REGION] = "SCGetProductGameRegion",
    [FN_FIND_BYTES] = "SCFindByteArrayItem",
    [FN_FIND_U8] = "SCFindU8Item",
    [FN_FIND_S8] = "SCFindS8Item",
    [FN_FIND_U32] = "SCFindU32Item",
    [FN_REPLACE_BYTES] = "SCReplaceByteArrayItem",
    [FN_REPLACE_U8] = "SCReplaceU8Item",
    [FN_FLUSH_SYNC_CALLBACK] = "__SCFlushSyncCallback",
    [FN_RELOAD] = "SCReloadConfFileAsync",
    [FN_PRODUCT_STRING] = "__SCF1",
};

typedef enum { STATE_ABSENT, STATE_UNREADABLE, STATE_INVALID, STATE_LOADED } FileState;

typedef enum { LOOKUP_OK, LOOKUP_MISSING, LOOKUP_TYPE, LOOKUP_SIZE, LOOKUP_RANGE } Lookup;

typedef enum { ASPECT_DEFAULT, ASPECT_ENV, ASPECT_ENV_INVALID, ASPECT_FILE } AspectSource;

typedef struct {
    bool found;
    u8 type;
    u16 offset;
    u16 size;
} FileItem;

static const char* const g_lookup_text[] = {"valid", "missing", "wrong type", "wrong size", "out of range"};

static u8 g_file[SC_FILE_SIZE + 1u];
static FileItem g_items[ROW_COUNT];
static FileState g_state;
static int g_nand_result;
static bool g_read_error;
static const char* g_reason;
static u32 g_item_count;

static bool g_overlay_set[ROW_COUNT];
static u8 g_overlay_byte[ROW_COUNT];
static u8 g_overlay_devices[SC_DINF_SIZE];
static u8 g_overlay_companions[SC_CDIF_SIZE];

static bool g_chosen[ROW_COUNT];
static u32 g_chosen_value[ROW_COUNT];

static bool g_aspect_wide = true;
static AspectSource g_aspect_source;
static Lookup g_aspect_reason;

static bool g_log;
static bool g_initialised;
static u64 g_calls[FN_COUNT];
static u32 g_lines[FN_COUNT];
static Lookup g_note[ROW_COUNT];
static Row g_note_order[ROW_COUNT];
static u32 g_note_count;

/** Prints one line per call, with the call's name and the text given, when ALCHEMILLA_SC_LOG=1. */
static void log_call(Fn fn, const char* format, ...) __attribute__((format(printf, 2, 3)));
static void log_call(Fn fn, const char* format, ...) {
    if (!g_log)
        return;
    char text[160];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fprintf(stderr, "[sc] %s%s\n", g_fn_names[fn], text);
}

/** Returns true while fewer than 16 report lines have been printed for fn, and counts this one. */
static bool line_allowed(Fn fn) {
    return g_lines[fn]++ < SC_LOG_LINES_MAX;
}

/** Returns the big-endian number of size 1, 2 or 4 bytes at p. */
static u32 read_be(const u8* p, u32 size) {
    u32 value = 0;
    for (u32 i = 0; i < size; i++)
        value = (value << 8) | p[i];
    return value;
}

/** Returns the row whose SYSCONF name is the length bytes at name, or ROW_COUNT. */
static Row row_of(const u8* name, u32 length) {
    for (u32 r = 0; r < ROW_COUNT; r++)
        if (strlen(g_rows[r].name) == length && memcmp(g_rows[r].name, name, length) == 0)
            return (Row)r;
    return ROW_COUNT;
}

/**
 * Checks the item at offset against the format and reports its row and data position. Returns false for an item that
 * breaks the format: a bad type, an offset inside the table or a last byte at or past the footer.
 */
static bool parse_item(const u8* file, u32 offset, u32 table_end, FileItem* items) {
    if (offset < table_end || offset >= SC_FOOTER_OFFSET)
        return false;
    const u32 type = file[offset] >> 5;
    const u32 name_length = (u32)(file[offset] & 0x1Fu) + 1u;
    const u32 name = offset + 1u;
    u32 position = name + name_length;
    u32 size = 0;
    switch (type) {
    case TYPE_BIG_ARRAY:
        if (position + 2u > SC_FOOTER_OFFSET)
            return false;
        size = read_be(file + position, 2) + 1u;
        position += 2u;
        break;
    case TYPE_SMALL_ARRAY:
        if (position + 1u > SC_FOOTER_OFFSET)
            return false;
        size = (u32)file[position] + 1u;
        position += 1u;
        break;
    case TYPE_BYTE:
    case TYPE_BOOL:
        size = 1;
        break;
    case TYPE_SHORT:
        size = 2;
        break;
    case TYPE_LONG:
        size = 4;
        break;
    case TYPE_LONG_LONG:
        size = 8;
        break;
    default:
        return false;
    }
    if (position + size > SC_FOOTER_OFFSET)
        return false;
    const Row row = row_of(file + name, name_length);
    if (row != ROW_COUNT && !items[row].found) {
        items[row].found = true;
        items[row].type = (u8)type;
        items[row].offset = (u16)position;
        items[row].size = (u16)size;
    }
    return true;
}

/**
 * Checks the whole file image against the format. On success fills items with the first item of each row's name and
 * returns NULL; else returns the reason class of the first fault.
 */
static const char* parse_file(const u8* file, FileItem* items, u32* count) {
    if (memcmp(file, "SCv0", 4) != 0 || memcmp(file + SC_FOOTER_OFFSET, "SCed", 4) != 0)
        return "magic";
    *count = read_be(file + 4, 2);
    const u32 table_end = SC_HEADER_SIZE + 2u * *count + 2u;
    if (table_end > SC_FOOTER_OFFSET)
        return "table";
    for (u32 i = 0; i < *count; i++)
        if (!parse_item(file, read_be(file + SC_HEADER_SIZE + 2u * i, 2), table_end, items))
            return "item";
    return NULL;
}

/** Reads a descriptor up to size bytes into buffer; returns the byte count, or -1 on a read error. */
static long read_all(int fd, u8* buffer, size_t size) {
    size_t total = 0;
    while (total < size) {
        const ssize_t n = read(fd, buffer + total, size - total);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return -1;
        if (n == 0)
            break;
        total += (size_t)n;
    }
    return (long)total;
}

/** Reads and checks SYSCONF through the native NAND library, once, and sets the file state. */
static void load_file(void) {
    FileItem items[ROW_COUNT];
    memset(items, 0, sizeof(items));
    g_state = STATE_ABSENT;
    const int fd = nand_host_open_read(SC_SYSCONF_PATH);
    if (fd < 0) {
        g_nand_result = fd;
        g_state = fd == SC_NAND_NOEXISTS ? STATE_ABSENT : STATE_UNREADABLE;
        return;
    }
    const long got = read_all(fd, g_file, sizeof(g_file));
    close(fd);
    if (got < 0) {
        g_read_error = true;
        g_state = STATE_UNREADABLE;
        return;
    }
    if ((size_t)got != SC_FILE_SIZE) {
        g_state = STATE_INVALID;
        g_reason = "size";
        return;
    }
    g_reason = parse_file(g_file, items, &g_item_count);
    if (g_reason) {
        g_state = STATE_INVALID;
        return;
    }
    memcpy(g_items, items, sizeof(g_items));
    g_state = STATE_LOADED;
}

/** Returns the run's stored value of an array or byte row, or NULL when the setters never wrote it. */
static const u8* overlay_of(Row row) {
    if (!g_overlay_set[row])
        return NULL;
    if (row == ROW_DEVICES)
        return g_overlay_devices;
    if (row == ROW_COMPANIONS)
        return g_overlay_companions;
    return &g_overlay_byte[row];
}

/** Finds the data of a row: the run's stored value first, then the file. Returns NULL with the reason in status. */
static const u8* lookup(Row row, Lookup* status) {
    *status = LOOKUP_OK;
    const u8* stored = overlay_of(row);
    if (stored)
        return stored;
    const FileItem* item = &g_items[row];
    if (!item->found) {
        *status = LOOKUP_MISSING;
        return NULL;
    }
    if (item->type != g_rows[row].type) {
        *status = LOOKUP_TYPE;
        return NULL;
    }
    if (item->size != g_rows[row].size) {
        *status = LOOKUP_SIZE;
        return NULL;
    }
    return g_file + item->offset;
}

/** Remembers, and prints once per row, that a getter answered row's default and why. */
static void note_default(Row row, Lookup why) {
    if (g_note[row] != LOOKUP_OK)
        return;
    g_note[row] = why;
    g_note_order[g_note_count++] = row;
    fprintf(stderr, "[sc] %s: %s; the default is answered\n", g_rows[row].name, g_lookup_text[why]);
}

/** Reads the stored value of a number row into value; returns LOOKUP_OK, or why there is no valid one. */
static Lookup stored_scalar(Row row, u32* value) {
    Lookup status;
    const u8* data = lookup(row, &status);
    if (!data)
        return status;
    *value = read_be(data, g_rows[row].size);
    return *value >= g_rows[row].min && *value <= g_rows[row].max ? LOOKUP_OK : LOOKUP_RANGE;
}

/** Returns the value of a number row: its variable's, else the valid stored one, else its default after noting why. */
static u32 scalar(Row row) {
    if (g_chosen[row])
        return g_chosen_value[row];
    u32 value;
    const Lookup status = stored_scalar(row, &value);
    if (status == LOOKUP_OK)
        return value;
    note_default(row, status);
    return g_rows[row].fallback;
}

/** Reads the variable of one setting; an unknown word is reported with the accepted ones and chooses nothing. */
static void choose_setting(const Setting* setting) {
    const char* text = getenv(setting->variable);
    if (!text || !*text)
        return;
    for (u32 i = 0; i < setting->word_count; i++) {
        if (strcmp(text, setting->words[i]) == 0) {
            g_chosen[setting->row] = true;
            g_chosen_value[setting->row] = i;
            return;
        }
    }
    fprintf(stderr, "[sc] %s \"%s\" is not one of", setting->variable, text);
    for (u32 i = 0; i < setting->word_count; i++)
        fprintf(stderr, "%s %s", i ? "," : "", setting->words[i]);
    fprintf(stderr, "; ignored\n");
}

/** Names where a setting's answer comes from: its variable, its stored item or the default. */
static const char* setting_source_text(const Setting* setting) {
    if (g_chosen[setting->row])
        return setting->variable;
    u32 value;
    return stored_scalar(setting->row, &value) == LOOKUP_OK ? g_rows[setting->row].name : "default";
}

/** Chooses the aspect ratio once, from ALCHEMILLA_ASPECT, then the stored setting, then 16:9. */
static void choose_aspect(void) {
    g_aspect_wide = true;
    g_aspect_source = ASPECT_DEFAULT;
    g_aspect_reason = LOOKUP_MISSING;
    const char* env = getenv("ALCHEMILLA_ASPECT");
    if (env && *env) {
        g_aspect_source = ASPECT_ENV;
        if (strcmp(env, "4:3") == 0) {
            g_aspect_wide = false;
        } else if (strcmp(env, "16:9") != 0) {
            fprintf(stderr, "[sc] ALCHEMILLA_ASPECT \"%s\" is not 16:9 or 4:3; using 16:9\n", env);
            g_aspect_source = ASPECT_ENV_INVALID;
        }
        return;
    }
    Lookup status;
    const u8* data = lookup(ROW_ASPECT, &status);
    if (data && *data <= g_rows[ROW_ASPECT].max) {
        g_aspect_source = ASPECT_FILE;
        g_aspect_wide = *data == SC_ASPECT_16_9;
        return;
    }
    g_aspect_reason = data ? LOOKUP_RANGE : status;
}

static const char* aspect_source_text(void) {
    switch (g_aspect_source) {
    case ASPECT_ENV:
        return "ALCHEMILLA_ASPECT";
    case ASPECT_ENV_INVALID:
        return "default (ALCHEMILLA_ASPECT invalid)";
    case ASPECT_FILE:
        return "IPL.AR";
    default:
        return "default";
    }
}

/** Prints the state of the settings file in one line. */
static void print_state(FILE* out, const char* prefix) {
    switch (g_state) {
    case STATE_ABSENT:
        fprintf(out, "%sSYSCONF absent, defaults answered", prefix);
        break;
    case STATE_UNREADABLE:
        if (g_read_error)
            fprintf(out, "%sSYSCONF unreadable (read error), defaults answered", prefix);
        else
            fprintf(out, "%sSYSCONF unreadable (NAND result %d), defaults answered", prefix, g_nand_result);
        break;
    case STATE_INVALID:
        fprintf(out, "%sSYSCONF invalid (%s), defaults answered", prefix, g_reason);
        break;
    default:
        fprintf(out, "%sSYSCONF loaded (%u items)", prefix, g_item_count);
        break;
    }
}

/** Ends the state line with the source of the aspect ratio and of each setting. */
static void print_sources(FILE* out) {
    fprintf(out, "; aspect from %s", aspect_source_text());
    for (u32 i = 0; i < SC_SETTING_COUNT; i++)
        fprintf(out, "; %s from %s", g_settings[i].label, setting_source_text(&g_settings[i]));
    fprintf(out, "\n");
}

/** SCInit: starts the native NAND library on the first call, as the console's start-up does; returns 0. */
static void hook_init(CPUState* cpu) {
    g_calls[FN_INIT]++;
    if (!g_initialised) {
        nand_init_startup();
        g_initialised = true;
    }
    log_call(FN_INIT, "() = 0");
    hook_return(cpu, 0);
}

/** SCCheckStatus: always OK. */
static void hook_check_status(CPUState* cpu) {
    g_calls[FN_CHECK_STATUS]++;
    log_call(FN_CHECK_STATUS, "() = 0");
    hook_return(cpu, 0);
}

/** SCFlushAsync(callback): writes nothing; queues a non-null callback once with result 0. */
static void hook_flush(CPUState* cpu) {
    g_calls[FN_FLUSH]++;
    const u32 callback = hook_arg(cpu, 0);
    const u32 args[1] = {0};
    if (callback)
        events_post(callback, args, 1);
    log_call(FN_FLUSH, "(%08x) posted %u", callback, callback ? 1u : 0u);
    hook_return(cpu, 0);
}

/** SCGetAspectRatio: the answer chosen at start. */
static void hook_aspect(CPUState* cpu) {
    g_calls[FN_ASPECT]++;
    if (g_aspect_source == ASPECT_DEFAULT)
        note_default(ROW_ASPECT, g_aspect_reason);
    const u32 value = g_aspect_wide ? SC_ASPECT_16_9 : SC_ASPECT_4_3;
    log_call(FN_ASPECT, "() = %u", value);
    hook_return(cpu, value);
}

/** Counts a call of a getter of one number row, logs it and returns the answer; the display offset is sign-extended. */
static u32 scalar_answer(Fn fn, Row row) {
    g_calls[fn]++;
    u32 value = scalar(row);
    if (row == ROW_DISPLAY_OFFSET)
        value = (u32)(s32)(s8)(u8)value;
    log_call(fn, "() = %d", (s32)value);
    return value;
}

/** Answers a getter of one number row. */
static void answer_scalar(CPUState* cpu, Fn fn, Row row) {
    hook_return(cpu, scalar_answer(fn, row));
}

static void hook_display_offset(CPUState* cpu) {
    answer_scalar(cpu, FN_DISPLAY_OFFSET, ROW_DISPLAY_OFFSET);
}

static void hook_language(CPUState* cpu) {
    answer_scalar(cpu, FN_LANGUAGE, ROW_LANGUAGE);
}

static void hook_screen_saver(CPUState* cpu) {
    answer_scalar(cpu, FN_SCREEN_SAVER, ROW_SCREEN_SAVER);
}

static void hook_sound(CPUState* cpu) {
    answer_scalar(cpu, FN_SOUND, ROW_SOUND);
}

static void hook_counter_bias(CPUState* cpu) {
    answer_scalar(cpu, FN_COUNTER_BIAS, ROW_COUNTER_BIAS);
}

static void hook_sensibility(CPUState* cpu) {
    answer_scalar(cpu, FN_SENSIBILITY, ROW_SENSIBILITY);
}

static void hook_motor(CPUState* cpu) {
    answer_scalar(cpu, FN_MOTOR, ROW_MOTOR);
}

static void hook_bar(CPUState* cpu) {
    answer_scalar(cpu, FN_BAR, ROW_BAR);
}

static void hook_speaker(CPUState* cpu) {
    answer_scalar(cpu, FN_SPEAKER, ROW_SPEAKER);
}

/** Reports a guest buffer the library refused to touch. */
static void refuse(Fn fn, u32 address, u32 size) {
    if (line_allowed(fn))
        fprintf(stderr, "[sc] %s: guest buffer %08x of %u bytes refused\n", g_fn_names[fn], address, size);
}

/**
 * Copies the data of an array row to the guest struct at the address in r3: all of it or nothing. Returns TRUE when
 * copied; a refused buffer, or an item that is missing or of the wrong shape, gives FALSE and leaves the struct alone.
 */
static void answer_array(CPUState* cpu, Fn fn, Row row) {
    g_calls[fn]++;
    const u32 address = hook_arg(cpu, 0);
    const u32 size = g_rows[row].size;
    u8* out = guest_range(cpu, address, size);
    u32 result = SC_BOOL_FALSE;
    if (!out) {
        refuse(fn, address, size);
    } else {
        Lookup status;
        const u8* data = lookup(row, &status);
        if (data) {
            memcpy(out, data, size);
            result = SC_BOOL_TRUE;
        } else {
            note_default(row, status);
        }
    }
    log_call(fn, "(size %u) = %u", size, result);
    hook_return(cpu, result);
}

static void hook_get_devices(CPUState* cpu) {
    answer_array(cpu, FN_GET_DEVICES, ROW_DEVICES);
}

static void hook_get_companions(CPUState* cpu) {
    answer_array(cpu, FN_GET_COMPANIONS, ROW_COMPANIONS);
}

/** SCGetIdleMode(out): writes the two stored bytes to the guest struct; FALSE and nothing written when none. */
static void hook_idle(CPUState* cpu) {
    g_calls[FN_IDLE]++;
    const u32 address = hook_arg(cpu, 0);
    u8* out = guest_range(cpu, address, SC_IDLE_SIZE);
    u32 result = SC_BOOL_FALSE;
    if (!out) {
        refuse(FN_IDLE, address, SC_IDLE_SIZE);
    } else {
        Lookup status;
        const u8* data = lookup(ROW_IDLE, &status);
        if (data) {
            memcpy(out, data, SC_IDLE_SIZE);
            result = SC_BOOL_TRUE;
        } else {
            note_default(ROW_IDLE, status);
        }
    }
    log_call(FN_IDLE, "() = %u", result);
    hook_return(cpu, result);
}

/** Stores the byte in r3 as the run's value of a byte row and returns TRUE. */
static void store_byte(CPUState* cpu, Fn fn, Row row) {
    g_calls[fn]++;
    const u32 value = hook_arg(cpu, 0) & 0xFFu;
    g_overlay_byte[row] = (u8)value;
    g_overlay_set[row] = true;
    log_call(fn, "(%u) = 1", value);
    hook_return(cpu, SC_BOOL_TRUE);
}

static void hook_set_motor(CPUState* cpu) {
    store_byte(cpu, FN_SET_MOTOR, ROW_MOTOR);
}

static void hook_set_speaker(CPUState* cpu) {
    store_byte(cpu, FN_SET_SPEAKER, ROW_SPEAKER);
}

/** Copies the guest struct at the address in r3 into the run's value of an array row; TRUE, or FALSE if refused. */
static void store_array(CPUState* cpu, Fn fn, Row row, u8* target) {
    g_calls[fn]++;
    const u32 address = hook_arg(cpu, 0);
    const u32 size = g_rows[row].size;
    const u8* in = guest_range(cpu, address, size);
    u32 result = SC_BOOL_FALSE;
    if (!in) {
        refuse(fn, address, size);
    } else {
        memcpy(target, in, size);
        g_overlay_set[row] = true;
        result = SC_BOOL_TRUE;
    }
    log_call(fn, "(size %u) = %u", size, result);
    hook_return(cpu, result);
}

static void hook_set_devices(CPUState* cpu) {
    store_array(cpu, FN_SET_DEVICES, ROW_DEVICES, g_overlay_devices);
}

static void hook_set_companions(CPUState* cpu) {
    store_array(cpu, FN_SET_COMPANIONS, ROW_COMPANIONS, g_overlay_companions);
}

/** SCGetProductArea: USA (1); the runner's console is a USA console. */
static void hook_product_area(CPUState* cpu) {
    g_calls[FN_PRODUCT_AREA]++;
    log_call(FN_PRODUCT_AREA, "() = 1");
    hook_return(cpu, 1);
}

/** SCGetProductGameRegion: the US game region (1). */
static void hook_game_region(CPUState* cpu) {
    g_calls[FN_GAME_REGION]++;
    log_call(FN_GAME_REGION, "() = 1");
    hook_return(cpu, 1);
}

/** Answers FALSE to a call that nothing outside the library should make, without touching guest memory. */
static void unexpected(CPUState* cpu, Fn fn) {
    g_calls[fn]++;
    if (line_allowed(fn))
        fprintf(stderr, "[sc] %s: unexpected call, answering FALSE\n", g_fn_names[fn]);
    hook_return(cpu, SC_BOOL_FALSE);
}

static void hook_find_bytes(CPUState* cpu) {
    unexpected(cpu, FN_FIND_BYTES);
}

static void hook_find_u8(CPUState* cpu) {
    unexpected(cpu, FN_FIND_U8);
}

static void hook_find_s8(CPUState* cpu) {
    unexpected(cpu, FN_FIND_S8);
}

static void hook_find_u32(CPUState* cpu) {
    unexpected(cpu, FN_FIND_U32);
}

static void hook_replace_bytes(CPUState* cpu) {
    unexpected(cpu, FN_REPLACE_BYTES);
}

static void hook_replace_u8(CPUState* cpu) {
    unexpected(cpu, FN_REPLACE_U8);
}

static void hook_flush_sync_callback(CPUState* cpu) {
    unexpected(cpu, FN_FLUSH_SYNC_CALLBACK);
}

static void hook_reload(CPUState* cpu) {
    unexpected(cpu, FN_RELOAD);
}

static void hook_product_string(CPUState* cpu) {
    unexpected(cpu, FN_PRODUCT_STRING);
}

static const HookFn g_hook_fns[FN_COUNT] = {
    [FN_INIT] = hook_init,
    [FN_CHECK_STATUS] = hook_check_status,
    [FN_FLUSH] = hook_flush,
    [FN_ASPECT] = hook_aspect,
    [FN_DISPLAY_OFFSET] = hook_display_offset,
    [FN_LANGUAGE] = hook_language,
    [FN_SCREEN_SAVER] = hook_screen_saver,
    [FN_SOUND] = hook_sound,
    [FN_COUNTER_BIAS] = hook_counter_bias,
    [FN_IDLE] = hook_idle,
    [FN_SENSIBILITY] = hook_sensibility,
    [FN_MOTOR] = hook_motor,
    [FN_BAR] = hook_bar,
    [FN_SPEAKER] = hook_speaker,
    [FN_SET_MOTOR] = hook_set_motor,
    [FN_SET_SPEAKER] = hook_set_speaker,
    [FN_GET_DEVICES] = hook_get_devices,
    [FN_GET_COMPANIONS] = hook_get_companions,
    [FN_SET_DEVICES] = hook_set_devices,
    [FN_SET_COMPANIONS] = hook_set_companions,
    [FN_PRODUCT_AREA] = hook_product_area,
    [FN_GAME_REGION] = hook_game_region,
    [FN_FIND_BYTES] = hook_find_bytes,
    [FN_FIND_U8] = hook_find_u8,
    [FN_FIND_S8] = hook_find_s8,
    [FN_FIND_U32] = hook_find_u32,
    [FN_REPLACE_BYTES] = hook_replace_bytes,
    [FN_REPLACE_U8] = hook_replace_u8,
    [FN_FLUSH_SYNC_CALLBACK] = hook_flush_sync_callback,
    [FN_RELOAD] = hook_reload,
    [FN_PRODUCT_STRING] = hook_product_string,
};

/** Forgets every state of an earlier start. */
static void reset_state(void) {
    memset(g_items, 0, sizeof(g_items));
    memset(g_overlay_set, 0, sizeof(g_overlay_set));
    memset(g_chosen, 0, sizeof(g_chosen));
    memset(g_calls, 0, sizeof(g_calls));
    memset(g_lines, 0, sizeof(g_lines));
    memset(g_note, 0, sizeof(g_note));
    g_note_count = 0;
    g_state = STATE_ABSENT;
    g_nand_result = 0;
    g_read_error = false;
    g_reason = "";
    g_item_count = 0;
    g_initialised = false;
    g_aspect_wide = true;
}

/** Reads ALCHEMILLA_SC_LOG: 1 logs every call, unset or 0 does not; any other value is reported and ignored. */
static void read_log_setting(void) {
    const char* text = getenv("ALCHEMILLA_SC_LOG");
    g_log = text && strcmp(text, "1") == 0;
    if (text && *text && strcmp(text, "0") != 0 && strcmp(text, "1") != 0)
        fprintf(stderr, "[sc] ALCHEMILLA_SC_LOG \"%s\" is not 0 or 1; logging off\n", text);
}

void sc_hooks_init(const SymMap* map) {
    reset_state();
    read_log_setting();
    load_file();
    choose_aspect();
    for (u32 i = 0; i < SC_SETTING_COUNT; i++)
        choose_setting(&g_settings[i]);
    print_state(stderr, "[sc] ");
    print_sources(stderr);
    for (u32 fn = 0; fn < FN_COUNT; fn++)
        hooks_register(map, g_fn_names[fn], g_hook_fns[fn]);
}

bool sc_aspect_wide(void) {
    return g_aspect_wide;
}

s8 sc_display_offset_h(void) {
    return (s8)scalar_answer(FN_DISPLAY_OFFSET, ROW_DISPLAY_OFFSET);
}

u8 sc_screen_saver_mode(void) {
    return (u8)scalar_answer(FN_SCREEN_SAVER, ROW_SCREEN_SAVER);
}

/** Prints the SYSCONF names whose default was answered for the given reasons, in first-use order. */
static void print_notes(const char* label, bool missing) {
    bool any = false;
    for (u32 i = 0; i < g_note_count; i++) {
        const Row row = g_note_order[i];
        if ((g_note[row] == LOOKUP_MISSING) != missing)
            continue;
        if (!any)
            printf("%s", label);
        printf(missing ? " %s" : " %s (%s)", g_rows[row].name, g_lookup_text[g_note[row]]);
        any = true;
    }
    if (any)
        printf("\n");
}

void sc_report(void) {
    print_state(stdout, "\nSC            : ");
    print_sources(stdout);
    bool any = false;
    u64 unexpected_calls = 0;
    for (u32 fn = 0; fn < FN_COUNT; fn++) {
        if (fn >= FN_OTHER_FIRST)
            unexpected_calls += g_calls[fn];
        if (!g_calls[fn])
            continue;
        printf("%s%s %llu", any ? ", " : "SC calls      : ", g_fn_names[fn], (unsigned long long)g_calls[fn]);
        any = true;
    }
    printf("%s", any ? "\n" : "SC calls      : none\n");
    print_notes("SC defaults   :", true);
    print_notes("SC rejected   :", false);
    if (unexpected_calls) {
        any = false;
        for (u32 fn = FN_OTHER_FIRST; fn < FN_COUNT; fn++) {
            if (!g_calls[fn])
                continue;
            printf("%s%s %llu", any ? ", " : "SC unexpected : ", g_fn_names[fn], (unsigned long long)g_calls[fn]);
            any = true;
        }
        printf("\n");
    }
}
