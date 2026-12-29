// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _FILE_OFFSET_BITS 64

#include "nand.h"

#include "events.h"
#include "hooks.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define NAND_RESULT_OK 0
#define NAND_RESULT_ACCESS (-1)
#define NAND_RESULT_ALLOC_FAILED (-2)
#define NAND_RESULT_BUSY (-3)
#define NAND_RESULT_CORRUPT (-4)
#define NAND_RESULT_ECC_CRIT (-5)
#define NAND_RESULT_EXISTS (-6)
#define NAND_RESULT_INVALID (-8)
#define NAND_RESULT_MAXBLOCKS (-9)
#define NAND_RESULT_MAXFD (-10)
#define NAND_RESULT_MAXFILES (-11)
#define NAND_RESULT_NOEXISTS (-12)
#define NAND_RESULT_NOTEMPTY (-13)
#define NAND_RESULT_OPENFD (-14)
#define NAND_RESULT_AUTHENTICATION (-15)
#define NAND_RESULT_MAXDEPTH (-16)
#define NAND_RESULT_UNKNOWN (-64)
#define NAND_RESULT_FATAL_ERROR (-128)

#define NAND_ACCESS_READ 1u
#define NAND_ACCESS_WRITE 2u
#define NAND_ACCESS_RW 3u
#define NAND_SEEK_BEG 0u
#define NAND_SEEK_CUR 1u
#define NAND_SEEK_END 2u
#define NAND_TYPE_NONE 0u
#define NAND_TYPE_FILE 1u
#define NAND_TYPE_DIR 2u
#define NAND_PERM_OWNER_RW 0x30u
#define NAND_BLOCK_SIZE (2048u * 8u * 8u)
#define NAND_CHECK_USER_BLOCKS 0x4u
#define NAND_CHECK_USER_FILES 0x8u

#define NAND_PATH_MAX 64u
#define NAND_COMPONENT_MAX 12u
#define NAND_DEPTH_MAX 8u
#define NAND_HANDLE_MAX 16u
#define HOME_DEPTH 4u
#define RESOLVE_MAX (NAND_PATH_MAX * 2u + 2u)

#define INFO_FD 0x00u
#define INFO_PATH 0x08u
#define INFO_ACCESS 0x88u
#define INFO_SIZE 0x89u
#define STATUS_SIZE 0x08u
#define BLOCK_SIZE_GUEST 0xB8u

#define WORK_PREFIX ".alchemilla-work."
#define CLEAN_DEPTH_MAX 16u
#define REMOVE_DEPTH_MAX 64u
#define COPY_CHUNK 65536u
#define ARGS_MAX 7u
#define REASON_MAX 96u

typedef enum NandCall {
    CALL_INIT,
    CALL_OPEN,
    CALL_PRIVATE_OPEN,
    CALL_OPEN_ASYNC,
    CALL_PRIVATE_OPEN_ASYNC,
    CALL_CLOSE,
    CALL_CLOSE_ASYNC,
    CALL_READ,
    CALL_WRITE,
    CALL_READ_ASYNC,
    CALL_WRITE_ASYNC,
    CALL_SEEK_ASYNC,
    CALL_PRIVATE_CREATE,
    CALL_CREATE_ASYNC,
    CALL_PRIVATE_CREATE_ASYNC,
    CALL_CREATE_DIR_ASYNC,
    CALL_PRIVATE_CREATE_DIR_ASYNC,
    CALL_DELETE,
    CALL_PRIVATE_DELETE,
    CALL_DELETE_ASYNC,
    CALL_PRIVATE_DELETE_ASYNC,
    CALL_PRIVATE_GET_STATUS,
    CALL_PRIVATE_GET_STATUS_ASYNC,
    CALL_PRIVATE_GET_TYPE_ASYNC,
    CALL_SAFE_OPEN_ASYNC,
    CALL_SAFE_CLOSE,
    CALL_SAFE_CLOSE_ASYNC,
    CALL_CHECK_ASYNC,
    CALL_GET_FREE_AREA,
    CALL_COUNT
} NandCall;

typedef enum ArgKind { KIND_NONE, KIND_PATH, KIND_HANDLE } ArgKind;

typedef struct CallInfo {
    const char* name;
    u32 argc;
    int callback_arg;
    bool is_private;
    ArgKind kind;
    const char* arg_names[ARGS_MAX];
} CallInfo;

static const CallInfo g_calls[CALL_COUNT] = {
    {"NANDInit", 0, -1, false, KIND_NONE, {NULL}},
    {"NANDOpen", 3, -1, false, KIND_PATH, {"path", "info", "access"}},
    {"NANDPrivateOpen", 3, -1, true, KIND_PATH, {"path", "info", "access"}},
    {"NANDOpenAsync", 5, 3, false, KIND_PATH, {"path", "info", "access", "cb", "block"}},
    {"NANDPrivateOpenAsync", 5, 3, true, KIND_PATH, {"path", "info", "access", "cb", "block"}},
    {"NANDClose", 1, -1, false, KIND_HANDLE, {"info"}},
    {"NANDCloseAsync", 3, 1, false, KIND_HANDLE, {"info", "cb", "block"}},
    {"NANDRead", 3, -1, false, KIND_HANDLE, {"info", "buf", "len"}},
    {"NANDWrite", 3, -1, false, KIND_HANDLE, {"info", "buf", "len"}},
    {"NANDReadAsync", 5, 3, false, KIND_HANDLE, {"info", "buf", "len", "cb", "block"}},
    {"NANDWriteAsync", 5, 3, false, KIND_HANDLE, {"info", "buf", "len", "cb", "block"}},
    {"NANDSeekAsync", 5, 3, false, KIND_HANDLE, {"info", "offset", "whence", "cb", "block"}},
    {"NANDPrivateCreate", 3, -1, true, KIND_PATH, {"path", "perm", "attr"}},
    {"NANDCreateAsync", 5, 3, false, KIND_PATH, {"path", "perm", "attr", "cb", "block"}},
    {"NANDPrivateCreateAsync", 5, 3, true, KIND_PATH, {"path", "perm", "attr", "cb", "block"}},
    {"NANDCreateDirAsync", 5, 3, false, KIND_PATH, {"path", "perm", "attr", "cb", "block"}},
    {"NANDPrivateCreateDirAsync", 5, 3, true, KIND_PATH, {"path", "perm", "attr", "cb", "block"}},
    {"NANDDelete", 1, -1, false, KIND_PATH, {"path"}},
    {"NANDPrivateDelete", 1, -1, true, KIND_PATH, {"path"}},
    {"NANDDeleteAsync", 3, 1, false, KIND_PATH, {"path", "cb", "block"}},
    {"NANDPrivateDeleteAsync", 3, 1, true, KIND_PATH, {"path", "cb", "block"}},
    {"NANDPrivateGetStatus", 2, -1, true, KIND_PATH, {"path", "status"}},
    {"NANDPrivateGetStatusAsync", 4, 2, true, KIND_PATH, {"path", "status", "cb", "block"}},
    {"NANDPrivateGetTypeAsync", 4, 2, true, KIND_PATH, {"path", "type", "cb", "block"}},
    {"NANDSafeOpenAsync", 7, 5, false, KIND_PATH, {"path", "info", "access", "buffer", "bufferSize", "cb", "block"}},
    {"NANDSafeClose", 1, -1, false, KIND_HANDLE, {"info"}},
    {"NANDSafeCloseAsync", 3, 1, false, KIND_HANDLE, {"info", "cb", "block"}},
    {"NANDCheckAsync", 5, 3, false, KIND_NONE, {"neededBlocks", "neededFiles", "answer", "cb", "block"}},
    {"nand_get_free_area", 2, -1, false, KIND_NONE, {"freeBlocks", "freeInodes"}},
};

static const struct {
    s32 value;
    const char* name;
} g_result_names[] = {
    {NAND_RESULT_OK, "OK"},
    {NAND_RESULT_ACCESS, "ACCESS"},
    {NAND_RESULT_ALLOC_FAILED, "ALLOC_FAILED"},
    {NAND_RESULT_BUSY, "BUSY"},
    {NAND_RESULT_CORRUPT, "CORRUPT"},
    {NAND_RESULT_ECC_CRIT, "ECC_CRIT"},
    {NAND_RESULT_EXISTS, "EXISTS"},
    {NAND_RESULT_INVALID, "INVALID"},
    {NAND_RESULT_MAXBLOCKS, "MAXBLOCKS"},
    {NAND_RESULT_MAXFD, "MAXFD"},
    {NAND_RESULT_MAXFILES, "MAXFILES"},
    {NAND_RESULT_NOEXISTS, "NOEXISTS"},
    {NAND_RESULT_NOTEMPTY, "NOTEMPTY"},
    {NAND_RESULT_OPENFD, "OPENFD"},
    {NAND_RESULT_AUTHENTICATION, "AUTHENTICATION"},
    {NAND_RESULT_MAXDEPTH, "MAXDEPTH"},
    {NAND_RESULT_UNKNOWN, "UNKNOWN"},
    {NAND_RESULT_FATAL_ERROR, "FATAL_ERROR"},
};

#define RESULT_KINDS (sizeof(g_result_names) / sizeof(g_result_names[0]))
#define CALL_STARTUP CALL_COUNT
#define STARTUP_LABEL "init (start-up)"
#define CALL_HOST_READ (CALL_COUNT + 1u)
#define HOST_READ_LABEL "host read (system)"

typedef enum PathUse { USE_READ, USE_WRITE } PathUse;

typedef struct NandPath {
    char text[RESOLVE_MAX];
    char component[NAND_DEPTH_MAX][NAND_COMPONENT_MAX + 1u];
    u32 count;
} NandPath;

typedef struct Handle {
    bool used;
    bool safe;
    bool working;
    u32 info;
    int fd;
    int dir_fd;
    u8 access;
    char path[NAND_PATH_MAX];
    char leaf[NAND_COMPONENT_MAX + 1u];
} Handle;

typedef struct Meta {
    char path[NAND_PATH_MAX];
    u8 perm;
    u8 attr;
} Meta;

typedef struct Call {
    CPUState* cpu;
    NandCall id;
    u32 args[ARGS_MAX];
    u32 callback;
    u32 block;
    bool has_path;
    bool path_readable;
    bool path_too_long;
    char input[NAND_PATH_MAX];
    char reason[REASON_MAX];
} Call;

static int g_root_fd = -1;
static bool g_root_valid;
static char g_root_status[REASON_MAX + 32u];
static char g_home[HOME_DEPTH][NAND_COMPONENT_MAX + 1u];
static char g_home_text[NAND_PATH_MAX];
static bool g_have_home;
static bool g_initialised;
static bool g_log;
static Handle g_handles[NAND_HANDLE_MAX];
static Meta* g_meta;
static u32 g_meta_count;
static u32 g_meta_capacity;
static u64 g_counts[CALL_COUNT + 2u][RESULT_KINDS];
static bool g_setup_done;
static u64 g_cleaned;
static NandSpaceFn g_space_query;
static NandOpenFn g_open_hook;

static const char* result_name(s32 result) {
    if (result > 0)
        return "OK";
    for (u32 i = 0; i < RESULT_KINDS; i++)
        if (g_result_names[i].value == result)
            return g_result_names[i].name;
    return "?";
}

static u32 result_index(s32 result) {
    if (result > 0)
        return 0;
    for (u32 i = 0; i < RESULT_KINDS; i++)
        if (g_result_names[i].value == result)
            return i;
    return 0;
}

/** Maps a host error number to a NAND result. */
static s32 host_result(int error) {
    switch (error) {
    case ENOENT:
    case ENOTDIR:
        return NAND_RESULT_NOEXISTS;
    case EEXIST:
        return NAND_RESULT_EXISTS;
    case ENOTEMPTY:
        return NAND_RESULT_NOTEMPTY;
    case ELOOP:
    case EACCES:
    case EPERM:
    case EROFS:
        return NAND_RESULT_ACCESS;
    case ENOSPC:
    case EDQUOT:
    case EFBIG:
        return NAND_RESULT_MAXBLOCKS;
    case EMFILE:
    case ENFILE:
        return NAND_RESULT_MAXFD;
    case ENAMETOOLONG:
        return NAND_RESULT_INVALID;
    case ENOMEM:
        return NAND_RESULT_ALLOC_FAILED;
    case EIO:
        return NAND_RESULT_CORRUPT;
    default:
        return NAND_RESULT_UNKNOWN;
    }
}

/** Sets the call's report reason. */
static void set_reason(Call* c, const char* text) {
    snprintf(c->reason, sizeof(c->reason), "%s", text);
}

/** Sets the call's report reason to a host error and returns its NAND result. */
static s32 host_failure(Call* c, int error) {
    snprintf(c->reason, sizeof(c->reason), "host error %d", error);
    return host_result(error);
}

/**
 * Returns the host pointer for size bytes of guest memory at address, or NULL unless all of them lie in one region
 * (guest_range: no wrap, a size larger than the region refused).
 */
static u8* guest(CPUState* cpu, u32 address, u32 size) {
    if (!address || !size)
        return NULL;
    return guest_range(cpu, address, size);
}

static Handle* find_handle(u32 info) {
    for (u32 i = 0; i < NAND_HANDLE_MAX; i++)
        if (g_handles[i].used && g_handles[i].info == info)
            return &g_handles[i];
    return NULL;
}

static u32 handle_number(const Handle* h) {
    return (u32)(h - g_handles) + 1u;
}

/**
 * Prints the labelled subject of a report line: path="..." for a path call, info=<address> and, when one is open,
 * handle=<number> for a handle call, nothing for the usage calls.
 */
static void print_subject(const Call* c) {
    const CallInfo* info = &g_calls[c->id];
    if (info->kind == KIND_PATH) {
        if (c->path_readable)
            fprintf(stderr, " path=\"%s%s\"", c->input, c->path_too_long ? "..." : "");
        else
            fprintf(stderr, " path=(outside guest memory)");
    } else if (info->kind == KIND_HANDLE) {
        const Handle* h = find_handle(c->args[0]);
        fprintf(stderr, " info=%08x", c->args[0]);
        if (h)
            fprintf(stderr, " handle=%u", handle_number(h));
    }
}

/** Prints the per-call log line: every argument with its name, then the result. */
static void print_log(const Call* c, s32 result) {
    const CallInfo* info = &g_calls[c->id];
    fprintf(stderr, "[nand] call %s(", info->name);
    for (u32 i = 0; i < info->argc && i < ARGS_MAX; i++)
        fprintf(stderr, "%s%s=%08x", i ? ", " : "", info->arg_names[i], c->args[i]);
    fprintf(stderr, ")");
    if (info->kind == KIND_PATH && c->path_readable)
        fprintf(stderr, " path \"%s\"", c->input);
    fprintf(stderr, " -> %d %s\n", result, result_name(result));
}

/** Prints the refusal line and, with logging, the call line; counts the result; delivers it. */
static void finish(Call* c, s32 result) {
    const CallInfo* info = &g_calls[c->id];
    g_counts[c->id][result_index(result)]++;
    if (result < 0) {
        fprintf(stderr, "[nand] %s", info->name);
        print_subject(c);
        fprintf(stderr, " -> %s (%s)\n", result_name(result), c->reason[0] ? c->reason : "refused");
    }
    if (g_log)
        print_log(c, result);
    if (info->callback_arg >= 0) {
        const u32 args[2] = {(u32)result, c->block};
        events_post(c->callback, args, 2);
        hook_return(c->cpu, (u32)NAND_RESULT_OK);
    } else {
        hook_return(c->cpu, (u32)result);
    }
}

/**
 * Copies a path call's guest string for the report and the pointer check; readable when covered up to its NUL or
 * 64 bytes.
 */
static void load_path(Call* c, u32 address) {
    c->has_path = true;
    for (u32 i = 0; i < NAND_PATH_MAX; i++) {
        const u8* p = address + i < address ? NULL : guest(c->cpu, address + i, 1);
        if (!p) {
            c->input[0] = 0;
            return;
        }
        c->input[i] = (char)*p;
        if (!*p) {
            c->path_readable = true;
            return;
        }
    }
    c->input[NAND_PATH_MAX - 1u] = 0;
    c->path_too_long = true;
    c->path_readable = true;
}

/**
 * Starts a call: reads its arguments (and a path call's path, for the report), then applies the first two checks
 * (a null callback is refused at once; an uninitialised library or invalid root gives FATAL_ERROR). Returns false
 * when the call is already finished.
 */
static bool begin(Call* c, CPUState* cpu, NandCall id) {
    memset(c, 0, sizeof(*c));
    c->cpu = cpu;
    c->id = id;
    const CallInfo* info = &g_calls[id];
    for (u32 i = 0; i < info->argc && i < ARGS_MAX; i++)
        c->args[i] = hook_arg(cpu, i);
    if (info->kind == KIND_PATH)
        load_path(c, c->args[0]);
    if (info->callback_arg >= 0) {
        c->callback = c->args[info->callback_arg];
        c->block = c->args[info->callback_arg + 1];
        if (!c->callback) {
            g_counts[id][result_index(NAND_RESULT_INVALID)]++;
            fprintf(stderr, "[nand] %s", info->name);
            print_subject(c);
            fprintf(stderr, " -> INVALID (null callback)\n");
            if (g_log)
                print_log(c, NAND_RESULT_INVALID);
            hook_return(cpu, (u32)NAND_RESULT_INVALID);
            return false;
        }
    }
    if (!g_initialised || !g_root_valid) {
        set_reason(c, g_initialised ? "invalid root" : "not initialised");
        finish(c, NAND_RESULT_FATAL_ERROR);
        return false;
    }
    return true;
}

/** Pointer check for the command block of an async call: it must be covered by guest memory. */
static bool block_ok(Call* c) {
    if (g_calls[c->id].callback_arg < 0 || guest(c->cpu, c->block, BLOCK_SIZE_GUEST))
        return true;
    set_reason(c, "command block outside guest memory");
    return false;
}

/** Pointer check for a guest pointer to size bytes; sets the reason when it is not covered. */
static bool pointer_ok(Call* c, u32 address, u32 size, const char* what) {
    if (guest(c->cpu, address, size))
        return true;
    snprintf(c->reason, sizeof(c->reason), "%s outside guest memory", what);
    return false;
}

/** Pointer check for the path argument: its guest string must be covered up to its end or 64 bytes. */
static bool path_ok(Call* c) {
    if (c->path_readable)
        return true;
    set_reason(c, "path outside guest memory");
    return false;
}

/** Resolves the call's path against the home directory and validates it; returns OK, INVALID or MAXDEPTH. */
static s32 resolve(Call* c, NandPath* p) {
    memset(p, 0, sizeof(*p));
    if (c->path_too_long) {
        set_reason(c, "path longer than 64 bytes");
        return NAND_RESULT_INVALID;
    }
    if (c->input[0] == '/')
        snprintf(p->text, sizeof(p->text), "%s", c->input);
    else
        snprintf(p->text, sizeof(p->text), "%s/%s", g_home_text, c->input);
    if (strlen(p->text) + 1u > NAND_PATH_MAX) {
        set_reason(c, "path longer than 64 bytes");
        return NAND_RESULT_INVALID;
    }
    for (const char* s = p->text; *s; s++) {
        if ((unsigned char)*s < 0x20u || (unsigned char)*s > 0x7Eu) {
            set_reason(c, "character outside printable ASCII");
            return NAND_RESULT_INVALID;
        }
    }
    if (strcmp(p->text, "/") == 0)
        return NAND_RESULT_OK;
    u32 count = 0;
    bool deep = false;
    const char* s = p->text + 1;
    for (;;) {
        const char* end = strchr(s, '/');
        const size_t n = end ? (size_t)(end - s) : strlen(s);
        if (n == 0 || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) {
            set_reason(c, "empty, . or .. component");
            return NAND_RESULT_INVALID;
        }
        if (n > NAND_COMPONENT_MAX) {
            set_reason(c, "component longer than 12 characters");
            return NAND_RESULT_INVALID;
        }
        if (count < NAND_DEPTH_MAX) {
            memcpy(p->component[count], s, n);
            p->component[count][n] = 0;
        } else {
            deep = true;
        }
        count++;
        if (!end)
            break;
        s = end + 1;
    }
    if (deep) {
        set_reason(c, "deeper than 8 components");
        return NAND_RESULT_MAXDEPTH;
    }
    p->count = count;
    return NAND_RESULT_OK;
}

/** Returns true when the path is the home directory (if allowed) or below it, compared component by component. */
static bool in_home(const NandPath* p, bool home_itself) {
    if (p->count < HOME_DEPTH || (!home_itself && p->count == HOME_DEPTH))
        return false;
    for (u32 i = 0; i < HOME_DEPTH; i++)
        if (strcmp(p->component[i], g_home[i]) != 0)
            return false;
    return true;
}

/** Path checks of a path call: resolve and validate, the private area for public calls, then the write or read rule. */
static s32 check_path(Call* c, NandPath* p, PathUse use) {
    const s32 resolved = resolve(c, p);
    if (resolved != NAND_RESULT_OK)
        return resolved;
    if (!g_calls[c->id].is_private && p->count >= 1 && strcmp(p->component[0], "shared2") == 0) {
        set_reason(c, "private area refused to a public call");
        return NAND_RESULT_ACCESS;
    }
    if (use == USE_WRITE && !in_home(p, false)) {
        set_reason(c, "write outside the home directory");
        return NAND_RESULT_ACCESS;
    }
    if (use == USE_READ && !in_home(p, true)) {
        set_reason(c, "read outside the home directory");
        return NAND_RESULT_NOEXISTS;
    }
    return NAND_RESULT_OK;
}

/** Returns true when path is dir or lies below it. */
static bool path_within(const char* path, const char* dir) {
    const size_t n = strlen(dir);
    return strncmp(path, dir, n) == 0 && (path[n] == 0 || path[n] == '/');
}

/**
 * Opens the host directory holding the path's last component, one component at a time from the root with no
 * symbolic link followed. Returns OK and the descriptor in out_fd, or a NAND result.
 */
static s32 open_parent(Call* c, const NandPath* p, int* out_fd) {
    int fd = openat(g_root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return host_failure(c, errno);
    for (u32 i = 0; i + 1u < p->count; i++) {
        const int next = openat(fd, p->component[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            const int error = errno;
            struct stat st;
            const bool link = fstatat(fd, p->component[i], &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode);
            close(fd);
            if (link) {
                set_reason(c, "symbolic link in the path");
                return NAND_RESULT_ACCESS;
            }
            if (error == ENOENT || error == ENOTDIR) {
                set_reason(c, "parent does not exist");
                return NAND_RESULT_NOEXISTS;
            }
            return host_failure(c, error);
        }
        close(fd);
        fd = next;
    }
    *out_fd = fd;
    return NAND_RESULT_OK;
}

/** Finds the host type of name in dir without following a link: OK with kind set, or ACCESS for a link. */
static s32 leaf_kind(Call* c, int dir, const char* name, u32* kind) {
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            *kind = NAND_TYPE_NONE;
            return NAND_RESULT_OK;
        }
        return host_failure(c, errno);
    }
    if (S_ISLNK(st.st_mode)) {
        set_reason(c, "symbolic link in the path");
        return NAND_RESULT_ACCESS;
    }
    if (S_ISREG(st.st_mode)) {
        *kind = NAND_TYPE_FILE;
        return NAND_RESULT_OK;
    }
    if (S_ISDIR(st.st_mode)) {
        *kind = NAND_TYPE_DIR;
        return NAND_RESULT_OK;
    }
    set_reason(c, "not a file or directory on the host");
    return NAND_RESULT_ACCESS;
}

static const char* leaf_of(const NandPath* p) {
    return p->component[p->count - 1u];
}

static Handle* free_handle(void) {
    for (u32 i = 0; i < NAND_HANDLE_MAX; i++)
        if (!g_handles[i].used)
            return &g_handles[i];
    return NULL;
}

/** Releases a handle; a safe-open working copy is removed, so the original stays as it was. */
static void release(Handle* h) {
    if (h->fd >= 0)
        close(h->fd);
    if (h->working && h->dir_fd >= 0) {
        char work[sizeof(WORK_PREFIX) + NAND_COMPONENT_MAX];
        snprintf(work, sizeof(work), WORK_PREFIX "%s", h->leaf);
        unlinkat(h->dir_fd, work, 0);
    }
    if (h->dir_fd >= 0)
        close(h->dir_fd);
    memset(h, 0, sizeof(*h));
    h->fd = -1;
    h->dir_fd = -1;
}

/** Returns true when any open handle's file is path or lies below it. */
static bool handle_open_within(const char* path) {
    for (u32 i = 0; i < NAND_HANDLE_MAX; i++)
        if (g_handles[i].used && path_within(g_handles[i].path, path))
            return true;
    return false;
}

static Meta* find_meta(const char* path) {
    for (u32 i = 0; i < g_meta_count; i++)
        if (strcmp(g_meta[i].path, path) == 0)
            return &g_meta[i];
    return NULL;
}

/** Keeps the perm and attr given at create for the rest of the run. */
static void set_meta(const char* path, u8 perm, u8 attr) {
    Meta* m = find_meta(path);
    if (!m) {
        if (g_meta_count == g_meta_capacity) {
            const u32 capacity = g_meta_capacity ? g_meta_capacity * 2u : 16u;
            Meta* grown = (Meta*)realloc(g_meta, capacity * sizeof(*g_meta));
            if (!grown)
                return;
            g_meta = grown;
            g_meta_capacity = capacity;
        }
        m = &g_meta[g_meta_count++];
        snprintf(m->path, sizeof(m->path), "%s", path);
    }
    m->perm = perm;
    m->attr = attr;
}

/** Forgets the metadata of path and everything below it. */
static void forget_meta(const char* path) {
    u32 kept = 0;
    for (u32 i = 0; i < g_meta_count; i++)
        if (!path_within(g_meta[i].path, path))
            g_meta[kept++] = g_meta[i];
    g_meta_count = kept;
}

/** Writes the guest NANDFileInfo: handle number at 0x0, absolute path at 0x8, access at 0x88, nothing else. */
static void write_info(CPUState* cpu, u32 info, u32 number, const char* path, u8 access) {
    u8* p = guest(cpu, info, INFO_SIZE);
    if (!p)
        return;
    p[INFO_FD + 0] = (u8)(number >> 24);
    p[INFO_FD + 1] = (u8)(number >> 16);
    p[INFO_FD + 2] = (u8)(number >> 8);
    p[INFO_FD + 3] = (u8)number;
    memcpy(p + INFO_PATH, path, strlen(path) + 1u);
    p[INFO_ACCESS] = access;
}

static bool access_valid(u32 access) {
    return access == NAND_ACCESS_READ || access == NAND_ACCESS_WRITE || access == NAND_ACCESS_RW;
}

/** Copies the whole of one host file into another; returns 0 or an error number. */
static int copy_file(int from, int to) {
    static u8 chunk[COPY_CHUNK];
    for (;;) {
        const ssize_t n = read(from, chunk, sizeof(chunk));
        if (n < 0)
            return errno;
        if (n == 0)
            return 0;
        for (ssize_t done = 0; done < n;) {
            const ssize_t w = write(to, chunk + done, (size_t)(n - done));
            if (w < 0)
                return errno;
            done += w;
        }
    }
}

/**
 * Gives the result of a failed open of the final entry name in dir: ACCESS for a link or a special entry, INVALID for
 * a directory, else the mapping of the host error.
 */
static s32 leaf_open_failure(Call* c, int dir, const char* name, int error) {
    u32 kind = NAND_TYPE_NONE;
    switch (error) {
    case ELOOP:
        set_reason(c, "symbolic link in the path");
        return NAND_RESULT_ACCESS;
    case EISDIR:
        set_reason(c, "a directory");
        return NAND_RESULT_INVALID;
    case ENXIO:
    case ENODEV:
    case EOPNOTSUPP:
        set_reason(c, "not a file or directory on the host");
        return NAND_RESULT_ACCESS;
    default:
        if (leaf_kind(c, dir, name, &kind) == NAND_RESULT_ACCESS)
            return NAND_RESULT_ACCESS;
        if (kind == NAND_TYPE_DIR) {
            set_reason(c, "a directory");
            return NAND_RESULT_INVALID;
        }
        return host_failure(c, error);
    }
}

/**
 * Opens the final entry name in dir with an access mode, in a way that cannot block, and decides its type on the
 * opened descriptor. Returns OK and a blocking descriptor of a regular file in out_fd, or a NAND result: INVALID for a
 * directory, ACCESS for a link or a special entry, else the mapping of the host error.
 */
static s32 open_leaf(Call* c, int dir, const char* name, int mode, int* out_fd) {
    const int fd = openat(dir, name, mode | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0)
        return leaf_open_failure(c, dir, name, errno);
    s32 result = NAND_RESULT_OK;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        result = host_failure(c, errno);
    } else if (S_ISDIR(st.st_mode)) {
        set_reason(c, "a directory");
        result = NAND_RESULT_INVALID;
    } else if (!S_ISREG(st.st_mode)) {
        set_reason(c, "not a file or directory on the host");
        result = NAND_RESULT_ACCESS;
    } else {
        const int flags = fcntl(fd, F_GETFL);
        if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) != 0)
            result = host_failure(c, errno);
    }
    if (result != NAND_RESULT_OK) {
        close(fd);
        return result;
    }
    *out_fd = fd;
    return NAND_RESULT_OK;
}

/**
 * Opens an existing file for a handle. A safe open with write access opens a hidden working copy of the file in
 * the same directory instead, leaving the original as it is.
 */
static s32 open_file(Call* c, const NandPath* p, u32 info, u8 access, bool safe) {
    Handle* old = find_handle(info);
    if (old) {
        fprintf(stderr, "[nand] %s info=%08x handle=%u: the info was open; its handle is closed\n", g_calls[c->id].name,
                info, handle_number(old));
        release(old);
    }
    Handle* h = free_handle();
    if (!h) {
        set_reason(c, "too many open files");
        return NAND_RESULT_MAXFD;
    }
    int dir = -1;
    s32 result = open_parent(c, p, &dir);
    if (result != NAND_RESULT_OK)
        return result;
    u32 kind = NAND_TYPE_NONE;
    result = leaf_kind(c, dir, leaf_of(p), &kind);
    if (result == NAND_RESULT_OK && kind == NAND_TYPE_NONE) {
        set_reason(c, "no such file");
        result = NAND_RESULT_NOEXISTS;
    } else if (result == NAND_RESULT_OK && kind == NAND_TYPE_DIR) {
        set_reason(c, "a directory");
        result = NAND_RESULT_INVALID;
    }
    if (result != NAND_RESULT_OK) {
        close(dir);
        return result;
    }
    const bool working = safe && (access & NAND_ACCESS_WRITE);
    int mode = O_RDONLY;
    if (!working && access == NAND_ACCESS_WRITE)
        mode = O_WRONLY;
    else if (!working && access == NAND_ACCESS_RW)
        mode = O_RDWR;
    if (g_open_hook)
        g_open_hook(dir, leaf_of(p));
    int fd = -1;
    result = open_leaf(c, dir, leaf_of(p), mode, &fd);
    if (result != NAND_RESULT_OK) {
        close(dir);
        return result;
    }
    if (working) {
        char work[sizeof(WORK_PREFIX) + NAND_COMPONENT_MAX];
        snprintf(work, sizeof(work), WORK_PREFIX "%s", leaf_of(p));
        struct stat st;
        if (fstatat(dir, work, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (!S_ISREG(st.st_mode)) {
                set_reason(c, "working-copy name taken by an entry that is not a file");
                close(fd);
                close(dir);
                return NAND_RESULT_ACCESS;
            }
            if (unlinkat(dir, work, 0) != 0) {
                const int error = errno;
                close(fd);
                close(dir);
                return host_failure(c, error);
            }
        }
        const int copy = openat(dir, work, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        int error = copy < 0 ? errno : copy_file(fd, copy);
        close(fd);
        if (!error && lseek(copy, 0, SEEK_SET) < 0)
            error = errno;
        if (error) {
            if (copy >= 0) {
                close(copy);
                unlinkat(dir, work, 0);
            }
            close(dir);
            return host_failure(c, error);
        }
        fd = copy;
    }
    h->used = true;
    h->safe = safe;
    h->working = working;
    h->info = info;
    h->fd = fd;
    h->access = access;
    snprintf(h->path, sizeof(h->path), "%s", p->text);
    snprintf(h->leaf, sizeof(h->leaf), "%s", leaf_of(p));
    if (working) {
        h->dir_fd = dir;
    } else {
        h->dir_fd = -1;
        close(dir);
    }
    write_info(c->cpu, info, handle_number(h), h->path, access);
    return NAND_RESULT_OK;
}

/** NANDOpen, NANDPrivateOpen and their async forms: (path, info, access[, cb, block]). */
static void do_open(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u32 info = c.args[1];
    const u32 access = c.args[2] & 0xFFu;
    if (!access_valid(access)) {
        set_reason(&c, "access is not READ, WRITE or RW");
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    if (!pointer_ok(&c, info, INFO_SIZE, "file info") || !path_ok(&c) || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandPath p;
    const s32 checked = check_path(&c, &p, access == NAND_ACCESS_READ ? USE_READ : USE_WRITE);
    if (checked != NAND_RESULT_OK) {
        finish(&c, checked);
        return;
    }
    finish(&c, open_file(&c, &p, info, (u8)access, false));
}

/** Returns true when a write or RW safe-open handle on an info other than info has the NAND path path. */
static bool safe_writer_elsewhere(const char* path, u32 info) {
    for (u32 i = 0; i < NAND_HANDLE_MAX; i++) {
        const Handle* h = &g_handles[i];
        if (h->used && h->safe && (h->access & NAND_ACCESS_WRITE) && h->info != info && strcmp(h->path, path) == 0)
            return true;
    }
    return false;
}

/** NANDSafeOpenAsync(path, info, access, buffer, bufferSize, cb, block). */
static void do_safe_open(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u32 info = c.args[1];
    const u32 access = c.args[2] & 0xFFu;
    const u32 buffer = c.args[3];
    const u32 size = c.args[4];
    if (!access_valid(access)) {
        set_reason(&c, "access is not READ, WRITE or RW");
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    if (!buffer || !size) {
        set_reason(&c, "null buffer or size 0");
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    if (!pointer_ok(&c, buffer, size, "buffer") || !pointer_ok(&c, info, INFO_SIZE, "file info") || !path_ok(&c) ||
        !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandPath p;
    const s32 checked = check_path(&c, &p, access == NAND_ACCESS_READ ? USE_READ : USE_WRITE);
    if (checked != NAND_RESULT_OK) {
        finish(&c, checked);
        return;
    }
    if ((access & NAND_ACCESS_WRITE) && safe_writer_elsewhere(p.text, info)) {
        set_reason(&c, "file already open for a safe write on another info");
        finish(&c, NAND_RESULT_BUSY);
        return;
    }
    finish(&c, open_file(&c, &p, info, (u8)access, true));
}

/** Checks the file info of a call on an open file: it must be covered and have an open handle. Returns it or NULL. */
static Handle* handle_for(Call* c) {
    const u32 info = c->args[0];
    if (!pointer_ok(c, info, INFO_SIZE, "file info"))
        return NULL;
    Handle* h = find_handle(info);
    if (!h)
        set_reason(c, "no open handle for this info");
    return h;
}

/** NANDClose and NANDCloseAsync: (info[, cb, block]); a safe-open working copy is discarded. */
static void do_close(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    Handle* h = handle_for(&c);
    if (!h || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    release(h);
    finish(&c, NAND_RESULT_OK);
}

/** NANDSafeClose and NANDSafeCloseAsync: (info[, cb, block]); commits a working copy over its original. */
static void do_safe_close(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    Handle* h = handle_for(&c);
    if (h && !h->safe) {
        set_reason(&c, "not a safe-open handle");
        h = NULL;
    }
    if (!h || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    s32 result = NAND_RESULT_OK;
    if (h->working) {
        char work[sizeof(WORK_PREFIX) + NAND_COMPONENT_MAX];
        snprintf(work, sizeof(work), WORK_PREFIX "%s", h->leaf);
        if (fsync(h->fd) != 0 || renameat(h->dir_fd, work, h->dir_fd, h->leaf) != 0)
            result = host_failure(&c, errno);
        else
            h->working = false;
    }
    release(h);
    finish(&c, result);
}

/** NANDRead, NANDWrite and their async forms: (info, buf, len[, cb, block]); returns the bytes moved. */
static void do_transfer(CPUState* cpu, NandCall id, bool writing) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u32 buffer = c.args[1];
    const u32 length = c.args[2];
    Handle* h = handle_for(&c);
    if (h && length > 0x7FFFFFFFu) {
        set_reason(&c, "length above 0x7FFFFFFF");
        h = NULL;
    }
    if (!h || (length && !pointer_ok(&c, buffer, length, "buffer")) || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    if (!(h->access & (writing ? NAND_ACCESS_WRITE : NAND_ACCESS_READ))) {
        set_reason(&c, writing ? "write on a read-only handle" : "read on a write-only handle");
        finish(&c, NAND_RESULT_ACCESS);
        return;
    }
    u8* data = length ? guest(cpu, buffer, length) : NULL;
    u32 done = 0;
    while (done < length) {
        const ssize_t n = writing ? write(h->fd, data + done, length - done) : read(h->fd, data + done, length - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            finish(&c, host_failure(&c, errno));
            return;
        }
        if (n == 0)
            break;
        done += (u32)n;
    }
    finish(&c, (s32)done);
}

/** NANDSeekAsync(info, offset, whence, cb, block): returns the new position. */
static void do_seek(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const s32 offset = (s32)c.args[1];
    const u32 whence = c.args[2];
    Handle* h = handle_for(&c);
    if (h && whence != NAND_SEEK_BEG && whence != NAND_SEEK_CUR && whence != NAND_SEEK_END) {
        set_reason(&c, "whence is not BEG, CUR or END");
        h = NULL;
    }
    if (!h || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    struct stat st;
    const off_t current = lseek(h->fd, 0, SEEK_CUR);
    if (current < 0 || fstat(h->fd, &st) != 0) {
        finish(&c, host_failure(&c, errno));
        return;
    }
    const s64 base = whence == NAND_SEEK_BEG ? 0 : whence == NAND_SEEK_CUR ? (s64)current : (s64)st.st_size;
    const s64 target = base + offset;
    if (target < 0 || target > (s64)st.st_size || target > 0x7FFFFFFF) {
        set_reason(&c, "position before the start or past the end");
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    if (lseek(h->fd, (off_t)target, SEEK_SET) < 0) {
        finish(&c, host_failure(&c, errno));
        return;
    }
    finish(&c, (s32)target);
}

/** NANDPrivateCreate, NANDCreateAsync, the create-dir calls and their private forms: (path, perm, attr[, cb, block]).
 */
static void do_create(CPUState* cpu, NandCall id, bool directory) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u8 perm = (u8)c.args[1];
    const u8 attr = (u8)c.args[2];
    if (!path_ok(&c) || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandPath p;
    s32 result = check_path(&c, &p, USE_WRITE);
    if (result != NAND_RESULT_OK) {
        finish(&c, result);
        return;
    }
    int dir = -1;
    result = open_parent(&c, &p, &dir);
    if (result != NAND_RESULT_OK) {
        finish(&c, result);
        return;
    }
    u32 kind = NAND_TYPE_NONE;
    result = leaf_kind(&c, dir, leaf_of(&p), &kind);
    if (result == NAND_RESULT_OK && kind != NAND_TYPE_NONE) {
        set_reason(&c, "already exists");
        result = NAND_RESULT_EXISTS;
    }
    if (result == NAND_RESULT_OK) {
        if (directory) {
            if (mkdirat(dir, leaf_of(&p), 0700) != 0)
                result = host_failure(&c, errno);
        } else {
            const int fd = openat(dir, leaf_of(&p), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0)
                result = host_failure(&c, errno);
            else
                close(fd);
        }
    }
    close(dir);
    if (result == NAND_RESULT_OK)
        set_meta(p.text, perm, attr);
    finish(&c, result);
}

/** Removes name in dir and, for a directory, everything below it, never following a link. Returns 0 or an errno. */
static int remove_tree(int dir, const char* name, u32 depth) {
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno;
    if (!S_ISDIR(st.st_mode))
        return unlinkat(dir, name, 0) == 0 ? 0 : errno;
    if (depth >= REMOVE_DEPTH_MAX)
        return ELOOP;
    const int fd = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno;
    DIR* d = fdopendir(fd);
    if (!d) {
        const int error = errno;
        close(fd);
        return error;
    }
    int error = 0;
    struct dirent* e;
    while (!error && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        error = remove_tree(fd, e->d_name, depth + 1u);
    }
    closedir(d);
    if (!error && unlinkat(dir, name, AT_REMOVEDIR) != 0)
        error = errno;
    return error;
}

/** NANDDelete, NANDPrivateDelete and their async forms: (path[, cb, block]); a directory goes with its contents. */
static void do_delete(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    if (!path_ok(&c) || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandPath p;
    s32 result = check_path(&c, &p, USE_WRITE);
    if (result != NAND_RESULT_OK) {
        finish(&c, result);
        return;
    }
    int dir = -1;
    result = open_parent(&c, &p, &dir);
    if (result != NAND_RESULT_OK) {
        finish(&c, result);
        return;
    }
    u32 kind = NAND_TYPE_NONE;
    result = leaf_kind(&c, dir, leaf_of(&p), &kind);
    if (result == NAND_RESULT_OK && kind == NAND_TYPE_NONE) {
        set_reason(&c, "no such file or directory");
        result = NAND_RESULT_NOEXISTS;
    } else if (result == NAND_RESULT_OK && handle_open_within(p.text)) {
        set_reason(&c, "an open file");
        result = NAND_RESULT_OPENFD;
    } else if (result == NAND_RESULT_OK) {
        const int error = remove_tree(dir, leaf_of(&p), 0);
        if (error)
            result = host_failure(&c, error);
        forget_meta(p.text);
    }
    close(dir);
    finish(&c, result);
}

/** Finds the kind of an existing path for the status and type queries; OK with kind, or a NAND result. */
static s32 query_kind(Call* c, const NandPath* p, u32* kind) {
    int dir = -1;
    const s32 result = open_parent(c, p, &dir);
    if (result != NAND_RESULT_OK) {
        *kind = NAND_TYPE_NONE;
        return result == NAND_RESULT_NOEXISTS ? NAND_RESULT_OK : result;
    }
    const s32 leaf = leaf_kind(c, dir, leaf_of(p), kind);
    close(dir);
    return leaf;
}

/** NANDPrivateGetStatus and its async form: (path, status[, cb, block]). */
static void do_status(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u32 status = c.args[1];
    if (!pointer_ok(&c, status, STATUS_SIZE, "status") || !path_ok(&c) || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandPath p;
    s32 result = check_path(&c, &p, USE_READ);
    u32 kind = NAND_TYPE_NONE;
    if (result == NAND_RESULT_OK)
        result = query_kind(&c, &p, &kind);
    if (result == NAND_RESULT_OK && kind == NAND_TYPE_NONE) {
        set_reason(&c, "no such file or directory");
        result = NAND_RESULT_NOEXISTS;
    }
    if (result == NAND_RESULT_OK) {
        const Meta* m = find_meta(p.text);
        u8* s = guest(cpu, status, STATUS_SIZE);
        memset(s, 0, 6);
        s[6] = m ? m->attr : 0;
        s[7] = m ? m->perm : (u8)NAND_PERM_OWNER_RW;
    }
    finish(&c, result);
}

/** NANDPrivateGetTypeAsync(path, type, cb, block): writes FILE, DIR, or NONE for a missing path. */
static void do_type(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u32 type = c.args[1];
    if (!pointer_ok(&c, type, 1, "type") || !path_ok(&c) || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandPath p;
    s32 result = check_path(&c, &p, USE_READ);
    u32 kind = NAND_TYPE_NONE;
    if (result == NAND_RESULT_OK)
        result = query_kind(&c, &p, &kind);
    if (result == NAND_RESULT_OK && kind == NAND_TYPE_NONE) {
        set_reason(&c, "no such file or directory");
        result = NAND_RESULT_NOEXISTS;
    }
    if (result == NAND_RESULT_OK || result == NAND_RESULT_NOEXISTS)
        *guest(cpu, type, 1) = (u8)(result == NAND_RESULT_OK ? kind : NAND_TYPE_NONE);
    finish(&c, result);
}

/** Reads the host's free room with fstatvfs on the root descriptor; returns 0 or an error number. */
static int host_space(int root_fd, NandHostSpace* space) {
    struct statvfs v;
    if (fstatvfs(root_fd, &v) != 0)
        return errno ? errno : EIO;
    space->free_bytes = (u64)v.f_bavail * (u64)v.f_frsize;
    space->free_inodes = (u64)v.f_favail;
    space->inode_limit = v.f_files != 0;
    return 0;
}

/** Runs the space query (the test replacement when one is set); returns 0 or its error number. */
static int query_space(NandHostSpace* space) {
    memset(space, 0, sizeof(*space));
    return (g_space_query ? g_space_query : host_space)(g_root_fd, space);
}

static void put32(u8* p, u32 value) {
    p[0] = (u8)(value >> 24);
    p[1] = (u8)(value >> 16);
    p[2] = (u8)(value >> 8);
    p[3] = (u8)value;
}

/** NANDCheckAsync(neededBlocks, neededFiles, answer, cb, block): bit 2 for short space, bit 3 for short inodes. */
static void do_check(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    const u32 blocks = c.args[0];
    const u32 files = c.args[1];
    const u32 answer = c.args[2];
    if (!pointer_ok(&c, answer, 4, "answer") || !block_ok(&c)) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandHostSpace space;
    const int error = query_space(&space);
    if (error) {
        finish(&c, host_failure(&c, error));
        return;
    }
    u32 bits = 0;
    if ((u64)blocks * NAND_BLOCK_SIZE > space.free_bytes)
        bits |= NAND_CHECK_USER_BLOCKS;
    if (space.inode_limit && (u64)files > space.free_inodes)
        bits |= NAND_CHECK_USER_FILES;
    put32(guest(cpu, answer, 4), bits);
    finish(&c, NAND_RESULT_OK);
}

/** nand_get_free_area(freeBlocks, freeInodes): the host's room, each capped at its ceiling. */
static void do_free_area(CPUState* cpu, NandCall id) {
    Call c;
    if (!begin(&c, cpu, id))
        return;
    if (!pointer_ok(&c, c.args[0], 4, "free blocks") || !pointer_ok(&c, c.args[1], 4, "free inodes")) {
        finish(&c, NAND_RESULT_INVALID);
        return;
    }
    NandHostSpace space;
    const int error = query_space(&space);
    if (error) {
        finish(&c, host_failure(&c, error));
        return;
    }
    const u64 blocks = space.free_bytes / NAND_BLOCK_SIZE;
    const u64 inodes = space.inode_limit ? space.free_inodes : NAND_FREE_INODES_CEILING;
    put32(guest(cpu, c.args[0], 4), blocks < NAND_FREE_BLOCKS_CEILING ? (u32)blocks : NAND_FREE_BLOCKS_CEILING);
    put32(guest(cpu, c.args[1], 4), inodes < NAND_FREE_INODES_CEILING ? (u32)inodes : NAND_FREE_INODES_CEILING);
    finish(&c, NAND_RESULT_OK);
}

/** Returns true for a hidden working file's name: the prefix and then a NAND name. */
static bool is_work_name(const char* name) {
    const size_t prefix = sizeof(WORK_PREFIX) - 1u;
    if (strncmp(name, WORK_PREFIX, prefix) != 0)
        return false;
    const size_t rest = strlen(name + prefix);
    if (rest == 0 || rest > NAND_COMPONENT_MAX)
        return false;
    for (const char* s = name + prefix; *s; s++)
        if ((unsigned char)*s < 0x20u || (unsigned char)*s > 0x7Eu)
            return false;
    return true;
}

/** Deletes the hidden working files left in the tree under dir, never following a link. */
static void clean_tree(int dir, u32 depth) {
    if (depth >= CLEAN_DEPTH_MAX)
        return;
    const int fd = openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;
    DIR* d = fdopendir(fd);
    if (!d) {
        close(fd);
        return;
    }
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        struct stat st;
        if (fstatat(dir, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        if (is_work_name(e->d_name)) {
            if (!S_ISREG(st.st_mode))
                fprintf(stderr, "[nand] cleanup: \"%s\" is not a regular file; left in place\n", e->d_name);
            else if (unlinkat(dir, e->d_name, 0) == 0)
                g_cleaned++;
        } else if (S_ISDIR(st.st_mode)) {
            const int sub = openat(dir, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0) {
                clean_tree(sub, depth + 1u);
                close(sub);
            }
        }
    }
    closedir(d);
}

/** Creates the home directory chain under the root; returns its descriptor or -1. */
static int make_home(void) {
    int fd = openat(g_root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    for (u32 i = 0; fd >= 0 && i < HOME_DEPTH; i++) {
        if (mkdirat(fd, g_home[i], 0700) != 0 && errno != EEXIST) {
            close(fd);
            return -1;
        }
        const int next = openat(fd, g_home[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        fd = next;
    }
    return fd;
}

/**
 * The first init: with no root set up yet the root becomes invalid ("not set up"); otherwise creates the home chain
 * (the root becomes invalid when it cannot) and removes leftover working files. Later calls change nothing.
 */
static void init_library(void) {
    if (g_initialised)
        return;
    if (!g_setup_done) {
        g_root_valid = false;
        snprintf(g_root_status, sizeof(g_root_status), "invalid (not set up)");
        fprintf(stderr, "[nand] root: invalid (not set up); every NAND call but NANDInit fails\n");
    } else if (g_root_valid) {
        const int home = make_home();
        if (home < 0) {
            g_root_valid = false;
            snprintf(g_root_status, sizeof(g_root_status), "invalid (cannot create home)");
            fprintf(stderr, "[nand] root: invalid (cannot create home); every NAND call but NANDInit fails\n");
        } else {
            clean_tree(home, 0);
            close(home);
            if (g_cleaned)
                fprintf(stderr, "[nand] removed %" PRIu64 " leftover working file(s)\n", g_cleaned);
        }
    }
    g_initialised = true;
}

/** NANDInit(): the init, counted as NANDInit. */
static void nand_init(CPUState* cpu) {
    Call c;
    memset(&c, 0, sizeof(c));
    c.cpu = cpu;
    c.id = CALL_INIT;
    init_library();
    finish(&c, NAND_RESULT_OK);
}

s32 nand_init_startup(void) {
    init_library();
    g_counts[CALL_STARTUP][result_index(NAND_RESULT_OK)]++;
    if (g_log)
        fprintf(stderr, "[nand] call " STARTUP_LABEL "() -> %d OK\n", NAND_RESULT_OK);
    return NAND_RESULT_OK;
}

/** Copies path for a report line: at most 63 characters, anything not printable shown as '?', "(null)" for NULL. */
static void host_read_shown(const char* path, char* shown) {
    if (!path) {
        snprintf(shown, NAND_PATH_MAX, "(null)");
        return;
    }
    u32 i = 0;
    for (; i + 1u < NAND_PATH_MAX && path[i]; i++)
        shown[i] = ((unsigned char)path[i] < 0x20u || (unsigned char)path[i] > 0x7Eu) ? '?' : path[i];
    shown[i] = 0;
}

/**
 * Counts a host read under its own label, prints the report line for a failure other than NOEXISTS and the log line
 * with logging on; returns result.
 */
static s32 host_read_done(const char* path, s32 result, const char* reason) {
    char shown[NAND_PATH_MAX];
    host_read_shown(path, shown);
    g_counts[CALL_HOST_READ][result_index(result)]++;
    if (result < 0 && result != NAND_RESULT_NOEXISTS)
        fprintf(stderr, "[nand] " HOST_READ_LABEL " path=\"%s\" -> %s (%s)\n", shown, result_name(result),
                reason[0] ? reason : "refused");
    if (g_log)
        fprintf(stderr, "[nand] call " HOST_READ_LABEL "(path=\"%s\") -> %d %s\n", shown, result < 0 ? result : 0,
                result_name(result));
    return result;
}

int nand_host_open_read(const char* path) {
    Call c;
    memset(&c, 0, sizeof(c));
    if (!g_root_valid || g_root_fd < 0) {
        set_reason(&c, "invalid root");
        return host_read_done(path, NAND_RESULT_FATAL_ERROR, c.reason);
    }
    if (!path || path[0] != '/') {
        set_reason(&c, "not an absolute path");
        return host_read_done(path, NAND_RESULT_INVALID, c.reason);
    }
    c.path_too_long = strnlen(path, NAND_PATH_MAX) >= NAND_PATH_MAX;
    snprintf(c.input, sizeof(c.input), "%s", path);
    NandPath p;
    s32 result = resolve(&c, &p);
    if (result != NAND_RESULT_OK)
        return host_read_done(path, result, c.reason);
    if (p.count == 0) {
        set_reason(&c, "not a regular file");
        return host_read_done(path, NAND_RESULT_ACCESS, c.reason);
    }
    int dir = -1;
    result = open_parent(&c, &p, &dir);
    if (result != NAND_RESULT_OK)
        return host_read_done(path, result, c.reason);
    const int fd = openat(dir, leaf_of(&p), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    const int error = errno;
    close(dir);
    if (fd < 0) {
        if (error == ELOOP) {
            set_reason(&c, "symbolic link in the path");
            return host_read_done(path, NAND_RESULT_ACCESS, c.reason);
        }
        if (error == ENXIO || error == ENODEV || error == EOPNOTSUPP) {
            set_reason(&c, "not a regular file");
            return host_read_done(path, NAND_RESULT_ACCESS, c.reason);
        }
        result = host_failure(&c, error);
        return host_read_done(path, result, c.reason);
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        set_reason(&c, "not a regular file");
        return host_read_done(path, NAND_RESULT_ACCESS, c.reason);
    }
    const int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) != 0) {
        const int flag_error = errno;
        close(fd);
        result = host_failure(&c, flag_error);
        return host_read_done(path, result, c.reason);
    }
    return host_read_done(path, fd, "");
}

/** Creates every missing directory of an absolute host path with mode 0700; returns false on failure. */
static bool make_dirs(char* path) {
    for (char* s = path + 1;; s++) {
        if (*s == '/' || !*s) {
            const char saved = *s;
            *s = 0;
            const bool ok = mkdir(path, 0700) == 0 || errno == EEXIST;
            *s = saved;
            if (!ok)
                return false;
            if (!saved)
                return true;
        }
    }
}

/** Marks the root invalid with a reason class. */
static void root_invalid(const char* reason) {
    g_root_valid = false;
    snprintf(g_root_status, sizeof(g_root_status), "invalid (%s)", reason);
}

/** Opens the default root under base/suffix, creating it as needed. */
static void open_default_root(const char* base, const char* suffix, const char* source) {
    const size_t n = strlen(base) + strlen(suffix) + 1u;
    char* path = (char*)malloc(n);
    if (!path) {
        root_invalid("cannot create");
        return;
    }
    snprintf(path, n, "%s%s", base, suffix);
    if (!make_dirs(path) || (g_root_fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0) {
        root_invalid("cannot create");
    } else {
        g_root_valid = true;
        snprintf(g_root_status, sizeof(g_root_status), "%s", source);
    }
    if (g_log)
        fprintf(stderr, "[nand] root path: %s\n", path);
    free(path);
}

void nand_setup(const char* disc_id, bool play_session) {
    if (g_initialised) {
        fprintf(stderr, "[nand] root: set up after the first init; ignored, the root stays %s\n", g_root_status);
        return;
    }
    if (g_root_fd >= 0)
        close(g_root_fd);
    g_root_fd = -1;
    g_root_valid = false;
    g_setup_done = true;
    const char* log = getenv("ALCHEMILLA_NAND_LOG");
    g_log = log && strcmp(log, "1") == 0;
    if (log && *log && strcmp(log, "0") != 0 && strcmp(log, "1") != 0)
        fprintf(stderr, "[nand] ALCHEMILLA_NAND_LOG \"%s\" is not 0 or 1; logging off\n", log);
    g_have_home = disc_id && strlen(disc_id) >= 4u;
    for (u32 i = 0; g_have_home && i < 4u; i++)
        g_have_home = disc_id[i] > 0x20 && disc_id[i] < 0x7F;
    if (g_have_home) {
        snprintf(g_home[0], sizeof(g_home[0]), "title");
        snprintf(g_home[1], sizeof(g_home[1]), "00010000");
        snprintf(g_home[2], sizeof(g_home[2]), "%02x%02x%02x%02x", (unsigned char)disc_id[0], (unsigned char)disc_id[1],
                 (unsigned char)disc_id[2], (unsigned char)disc_id[3]);
        snprintf(g_home[3], sizeof(g_home[3]), "data");
        snprintf(g_home_text, sizeof(g_home_text), "/%s/%s/%s/%s", g_home[0], g_home[1], g_home[2], g_home[3]);
    }
    const char* setting = getenv("ALCHEMILLA_NAND");
    if (!g_have_home) {
        root_invalid("no disc ID");
    } else if (setting) {
        if (!*setting) {
            root_invalid("empty");
        } else if ((g_root_fd = open(setting, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0) {
            root_invalid("not a directory");
        } else {
            g_root_valid = true;
            snprintf(g_root_status, sizeof(g_root_status), "ALCHEMILLA_NAND");
        }
        if (g_log)
            fprintf(stderr, "[nand] root path: %s\n", setting);
    } else if (!play_session) {
        root_invalid("unset outside a play session");
    } else {
        const char* xdg = getenv("XDG_DATA_HOME");
        const char* home = getenv("HOME");
        if (xdg && xdg[0] == '/')
            open_default_root(xdg, "/Alchemilla/nand", "XDG_DATA_HOME default");
        else if (home && home[0] == '/')
            open_default_root(home, "/.local/share/Alchemilla/nand", "HOME default");
        else
            root_invalid("no home variable");
    }
    if (g_root_valid)
        fprintf(stderr, "[nand] root: %s\n", g_root_status);
    else
        fprintf(stderr, "[nand] root: %s; every NAND call but NANDInit fails\n", g_root_status);
}

bool nand_play_session(bool window_mode, bool limit_given) {
    return window_mode && !limit_given && getenv("ALCHEMILLA_PAD") == NULL;
}

const char* nand_root_status(void) {
    return g_root_status;
}

bool nand_root_valid(void) {
    return g_root_valid;
}

void nand_set_space_query(NandSpaceFn fn) {
    g_space_query = fn;
}

void nand_set_open_hook(NandOpenFn fn) {
    g_open_hook = fn;
}

static void h_open(CPUState* cpu) {
    do_open(cpu, CALL_OPEN);
}
static void h_private_open(CPUState* cpu) {
    do_open(cpu, CALL_PRIVATE_OPEN);
}
static void h_open_async(CPUState* cpu) {
    do_open(cpu, CALL_OPEN_ASYNC);
}
static void h_private_open_async(CPUState* cpu) {
    do_open(cpu, CALL_PRIVATE_OPEN_ASYNC);
}
static void h_close(CPUState* cpu) {
    do_close(cpu, CALL_CLOSE);
}
static void h_close_async(CPUState* cpu) {
    do_close(cpu, CALL_CLOSE_ASYNC);
}
static void h_read(CPUState* cpu) {
    do_transfer(cpu, CALL_READ, false);
}
static void h_write(CPUState* cpu) {
    do_transfer(cpu, CALL_WRITE, true);
}
static void h_read_async(CPUState* cpu) {
    do_transfer(cpu, CALL_READ_ASYNC, false);
}
static void h_write_async(CPUState* cpu) {
    do_transfer(cpu, CALL_WRITE_ASYNC, true);
}
static void h_seek_async(CPUState* cpu) {
    do_seek(cpu, CALL_SEEK_ASYNC);
}
static void h_private_create(CPUState* cpu) {
    do_create(cpu, CALL_PRIVATE_CREATE, false);
}
static void h_create_async(CPUState* cpu) {
    do_create(cpu, CALL_CREATE_ASYNC, false);
}
static void h_private_create_async(CPUState* cpu) {
    do_create(cpu, CALL_PRIVATE_CREATE_ASYNC, false);
}
static void h_create_dir_async(CPUState* cpu) {
    do_create(cpu, CALL_CREATE_DIR_ASYNC, true);
}
static void h_private_create_dir_async(CPUState* cpu) {
    do_create(cpu, CALL_PRIVATE_CREATE_DIR_ASYNC, true);
}
static void h_delete(CPUState* cpu) {
    do_delete(cpu, CALL_DELETE);
}
static void h_private_delete(CPUState* cpu) {
    do_delete(cpu, CALL_PRIVATE_DELETE);
}
static void h_delete_async(CPUState* cpu) {
    do_delete(cpu, CALL_DELETE_ASYNC);
}
static void h_private_delete_async(CPUState* cpu) {
    do_delete(cpu, CALL_PRIVATE_DELETE_ASYNC);
}
static void h_private_status(CPUState* cpu) {
    do_status(cpu, CALL_PRIVATE_GET_STATUS);
}
static void h_private_status_async(CPUState* cpu) {
    do_status(cpu, CALL_PRIVATE_GET_STATUS_ASYNC);
}
static void h_private_type_async(CPUState* cpu) {
    do_type(cpu, CALL_PRIVATE_GET_TYPE_ASYNC);
}
static void h_safe_open_async(CPUState* cpu) {
    do_safe_open(cpu, CALL_SAFE_OPEN_ASYNC);
}
static void h_safe_close(CPUState* cpu) {
    do_safe_close(cpu, CALL_SAFE_CLOSE);
}
static void h_safe_close_async(CPUState* cpu) {
    do_safe_close(cpu, CALL_SAFE_CLOSE_ASYNC);
}
static void h_check_async(CPUState* cpu) {
    do_check(cpu, CALL_CHECK_ASYNC);
}
static void h_free_area(CPUState* cpu) {
    do_free_area(cpu, CALL_GET_FREE_AREA);
}

void nand_hooks_init(const SymMap* map) {
    static const HookFn handlers[CALL_COUNT] = {
        nand_init,
        h_open,
        h_private_open,
        h_open_async,
        h_private_open_async,
        h_close,
        h_close_async,
        h_read,
        h_write,
        h_read_async,
        h_write_async,
        h_seek_async,
        h_private_create,
        h_create_async,
        h_private_create_async,
        h_create_dir_async,
        h_private_create_dir_async,
        h_delete,
        h_private_delete,
        h_delete_async,
        h_private_delete_async,
        h_private_status,
        h_private_status_async,
        h_private_type_async,
        h_safe_open_async,
        h_safe_close,
        h_safe_close_async,
        h_check_async,
        h_free_area,
    };
    for (u32 i = 0; i < CALL_COUNT; i++)
        if (!hooks_register(map, g_calls[i].name, handlers[i]))
            fprintf(stderr, "[nand] %s is not in the map; left to game code\n", g_calls[i].name);
}

bool nand_busy(void) {
    for (u32 i = 0; i < NAND_HANDLE_MAX; i++)
        if (g_handles[i].used)
            return true;
    return false;
}

void nand_state(StateIo* io) {
    u32 count = g_meta_count;
    state_begin(io, "nand", 1);
    STATE_VALUE(io, count);
    if (state_loading(io) && state_ok(io))
        g_meta_count = 0;
    for (u32 i = 0; i < count && state_ok(io); i++) {
        Meta meta = {0};
        if (!state_loading(io))
            meta = g_meta[i];
        STATE_VALUE(io, meta);
        if (!memchr(meta.path, 0, sizeof(meta.path)))
            state_fail(io);
        else if (state_loading(io) && state_ok(io))
            set_meta(meta.path, meta.perm, meta.attr);
    }
    state_end(io);
}

/** Returns the report label of count row i: a call name, or the label of a library entry point. */
static const char* count_label(u32 i) {
    if (i == CALL_HOST_READ)
        return HOST_READ_LABEL;
    return i == CALL_STARTUP ? STARTUP_LABEL : g_calls[i].name;
}

void nand_report(void) {
    fprintf(stderr, "\nNAND calls    : root %s\n", g_root_status);
    for (u32 i = 0; i <= CALL_HOST_READ; i++) {
        bool any = false;
        for (u32 r = 0; r < RESULT_KINDS; r++) {
            if (!g_counts[i][r])
                continue;
            if (!any)
                fprintf(stderr, "  %-26s", count_label(i));
            fprintf(stderr, "%s%s %" PRIu64, any ? ", " : " ", g_result_names[r].name, g_counts[i][r]);
            any = true;
        }
        if (any)
            fprintf(stderr, "\n");
    }
}

void nand_shutdown(void) {
    for (u32 i = 0; i < NAND_HANDLE_MAX; i++) {
        if (g_handles[i].used)
            release(&g_handles[i]);
        g_handles[i].fd = -1;
        g_handles[i].dir_fd = -1;
    }
    if (g_root_fd >= 0)
        close(g_root_fd);
    g_root_fd = -1;
    g_root_valid = false;
    g_initialised = false;
    g_setup_done = false;
    g_root_status[0] = 0;
    free(g_meta);
    g_meta = NULL;
    g_meta_count = 0;
    g_meta_capacity = 0;
    g_cleaned = 0;
    memset(g_counts, 0, sizeof(g_counts));
}
