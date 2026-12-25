// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE

#include "boot.h"
#include "events.h"
#include "hooks.h"
#include "nand.h"
#include "sc.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define FN_BASE 0x80100000u
#define CALLER 0x80180000u
#define CALLBACK_FN 0x80190000u
#define STACK 0x80300000u
#define STRINGS 0x80400000u
#define STRING_SLOTS 64u
#define STRING_SLOT 0x100u
#define INFOS 0x80500000u
#define INFO_STRIDE 0x100u
#define BLOCK 0x80600000u
#define BUFFER 0x80700000u
#define OUT 0x80710000u
#define MEM2_BUFFER 0x90001000u
#define CALLS_MAX 64u
#define CALL_SECONDS 15u
#define FIFO_BYTES "in the fifo"

#define OK 0
#define ACCESS (-1)
#define BUSY (-3)
#define CORRUPT (-4)
#define EXISTS (-6)
#define INVALID (-8)
#define MAXFD (-10)
#define NOEXISTS (-12)
#define OPENFD (-14)
#define MAXDEPTH (-16)
#define UNKNOWN (-64)
#define FATAL (-128)

#define A_READ 1u
#define A_WRITE 2u
#define A_RW 3u

enum {
    F_INIT,
    F_OPEN,
    F_PRIVATE_OPEN,
    F_OPEN_ASYNC,
    F_PRIVATE_OPEN_ASYNC,
    F_CLOSE,
    F_CLOSE_ASYNC,
    F_READ,
    F_WRITE,
    F_READ_ASYNC,
    F_WRITE_ASYNC,
    F_SEEK_ASYNC,
    F_PRIVATE_CREATE,
    F_CREATE_ASYNC,
    F_PRIVATE_CREATE_ASYNC,
    F_CREATE_DIR_ASYNC,
    F_PRIVATE_CREATE_DIR_ASYNC,
    F_DELETE,
    F_PRIVATE_DELETE,
    F_DELETE_ASYNC,
    F_PRIVATE_DELETE_ASYNC,
    F_PRIVATE_STATUS,
    F_PRIVATE_STATUS_ASYNC,
    F_PRIVATE_TYPE_ASYNC,
    F_SAFE_OPEN_ASYNC,
    F_SAFE_CLOSE,
    F_SAFE_CLOSE_ASYNC,
    F_CHECK_ASYNC,
    F_FREE_AREA,
    F_COUNT
};

static const char* const g_names[F_COUNT] = {
    "NANDInit",
    "NANDOpen",
    "NANDPrivateOpen",
    "NANDOpenAsync",
    "NANDPrivateOpenAsync",
    "NANDClose",
    "NANDCloseAsync",
    "NANDRead",
    "NANDWrite",
    "NANDReadAsync",
    "NANDWriteAsync",
    "NANDSeekAsync",
    "NANDPrivateCreate",
    "NANDCreateAsync",
    "NANDPrivateCreateAsync",
    "NANDCreateDirAsync",
    "NANDPrivateCreateDirAsync",
    "NANDDelete",
    "NANDPrivateDelete",
    "NANDDeleteAsync",
    "NANDPrivateDeleteAsync",
    "NANDPrivateGetStatus",
    "NANDPrivateGetStatusAsync",
    "NANDPrivateGetTypeAsync",
    "NANDSafeOpenAsync",
    "NANDSafeClose",
    "NANDSafeCloseAsync",
    "NANDCheckAsync",
    "nand_get_free_area",
};

typedef enum Special { FIFO_ALONE, FIFO_HELD, SOCKET, DIRECTORY, SYMLINK, SPECIAL_COUNT } Special;

static const char* const g_special_names[SPECIAL_COUNT] = {
    "FIFO with no other end", "FIFO held open", "socket", "directory", "symbolic link",
};

static CPUState g_cpu;
static SymMap g_map;
static u32 g_string_next;
static s32 g_results[CALLS_MAX];
static u32 g_blocks[CALLS_MAX];
static u32 g_call_count;
static char g_base[64];
static char g_log_path[128];
static char g_home[64];
static char g_home_host[512];
static NandHostSpace g_fake_space;
static int g_fake_error;
static bool g_own_mem2;
static u32 g_hook_runs;
static const char* g_staged;
static bool g_hook_failed;
static bool g_no_permission;
static int g_fifo = -1;

/** Records each delivered callback's result and block instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    (void)fn;
    if (g_call_count < CALLS_MAX) {
        g_results[g_call_count] = argc > 0 ? (s32)args[0] : 0;
        g_blocks[g_call_count] = argc > 1 ? args[1] : 0;
    }
    g_call_count++;
    return true;
}

/** Test space query: the fixed figures, or a failure with g_fake_error (errno set to an unrelated value). */
static int fake_space(int root_fd, NandHostSpace* space) {
    (void)root_fd;
    if (g_fake_error) {
        errno = ENOENT;
        return g_fake_error;
    }
    *space = g_fake_space;
    return 0;
}

static u8* ram(u32 address, u32 size) {
    return guest_range(&g_cpu, address, size);
}

static u32 rd32(u32 address) {
    const u8* p = ram(address, 4);
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

/** Writes a string into the next guest scratch slot and returns its address. */
static u32 str(const char* text) {
    const u32 address = STRINGS + (g_string_next++ % STRING_SLOTS) * STRING_SLOT;
    const size_t n = strlen(text) + 1u;
    memcpy(ram(address, (u32)n), text, n);
    return address;
}

static u32 info(u32 n) {
    return INFOS + n * INFO_STRIDE;
}

/**
 * Calls the named NAND function as guest code would, under a time limit; returns r3, or 0x7FFFFFFF when nothing
 * replaced it.
 */
static s32 call(int id, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6) {
    const u32 address = FN_BASE + (u32)id * 0x10u;
    g_cpu.lr = CALLER;
    g_cpu.pc = address;
    g_cpu.gpr[1] = STACK;
    const u32 a[7] = {a0, a1, a2, a3, a4, a5, a6};
    for (u32 i = 0; i < 7u; i++)
        g_cpu.gpr[3u + i] = a[i];
    alarm(CALL_SECONDS);
    const bool replaced = hooks_dispatch(&g_cpu, address);
    alarm(0);
    if (!replaced || g_cpu.pc != CALLER)
        return 0x7FFFFFFF;
    return (s32)g_cpu.gpr[3];
}

/** Runs the queued callbacks and returns how many ran. */
static u32 deliver(void) {
    g_call_count = 0;
    g_cpu.msr |= PPC_MSR_EE;
    g_cpu.gpr[1] = STACK;
    events_deliver(&g_cpu);
    return g_call_count;
}

/** Makes an async call and returns its callback result; INT32_MIN when the call or delivery went wrong. */
static s32 acall(int id, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6) {
    const s32 sync = call(id, a0, a1, a2, a3, a4, a5, a6);
    if (sync != OK || deliver() != 1u)
        return (s32)0x80000001;
    return g_results[0];
}

static s32 open_(const char* path, u32 n, u32 access) {
    return call(F_OPEN, str(path), info(n), access, 0, 0, 0, 0);
}

static s32 popen_(const char* path, u32 n, u32 access) {
    return call(F_PRIVATE_OPEN, str(path), info(n), access, 0, 0, 0, 0);
}

static s32 create(const char* path) {
    return call(F_PRIVATE_CREATE, str(path), 0x30, 0, 0, 0, 0, 0);
}

static s32 mkdir_(const char* path) {
    return acall(F_PRIVATE_CREATE_DIR_ASYNC, str(path), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0);
}

static s32 close_(u32 n) {
    return call(F_CLOSE, info(n), 0, 0, 0, 0, 0, 0);
}

static s32 read_(u32 n, u32 buf, u32 len) {
    return call(F_READ, info(n), buf, len, 0, 0, 0, 0);
}

static s32 write_(u32 n, const char* text) {
    const u32 len = (u32)strlen(text);
    memcpy(ram(BUFFER, len), text, len);
    return call(F_WRITE, info(n), BUFFER, len, 0, 0, 0, 0);
}

static s32 write_n(u32 n, u32 buf, u32 len) {
    return call(F_WRITE, info(n), buf, len, 0, 0, 0, 0);
}

static s32 seek(u32 n, s32 offset, u32 whence) {
    return acall(F_SEEK_ASYNC, info(n), (u32)offset, whence, CALLBACK_FN, BLOCK, 0, 0);
}

static s32 status(const char* path) {
    return call(F_PRIVATE_STATUS, str(path), OUT, 0, 0, 0, 0, 0);
}

static s32 type(const char* path, u8* out) {
    *ram(OUT, 1) = 0xFF;
    const s32 r = acall(F_PRIVATE_TYPE_ASYNC, str(path), OUT, CALLBACK_FN, BLOCK, 0, 0, 0);
    *out = *ram(OUT, 1);
    return r;
}

static s32 safe_open(const char* path, u32 n, u32 access) {
    return acall(F_SAFE_OPEN_ASYNC, str(path), info(n), access, BUFFER + 0x1000u, 0x4000u, CALLBACK_FN, BLOCK);
}

static s32 safe_close(u32 n) {
    return call(F_SAFE_CLOSE, info(n), 0, 0, 0, 0, 0, 0);
}

static s32 del(const char* path) {
    return call(F_PRIVATE_DELETE, str(path), 0, 0, 0, 0, 0, 0);
}

/** Formats a host path under the test's base directory. */
static const char* host(const char* fmt, ...) {
    static char out[4][1024];
    static u32 next;
    char* p = out[next++ % 4u];
    const int n = snprintf(p, 1024, "%s/", g_base);
    va_list args;
    va_start(args, fmt);
    vsnprintf(p + n, 1024 - (size_t)n, fmt, args);
    va_end(args);
    return p;
}

static bool exists(const char* path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static bool is_dir(const char* path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void put_file(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    if (!f) {
        printf("cannot write %s\n", path);
        exit(2);
    }
    fputs(text, f);
    fclose(f);
}

/** Returns the host file's text, or "<missing>". */
static const char* file_text(const char* path) {
    static char text[256];
    FILE* f = fopen(path, "rb");
    if (!f)
        return "<missing>";
    const size_t n = fread(text, 1, sizeof(text) - 1u, f);
    text[n] = 0;
    fclose(f);
    return text;
}

/** Returns the size of the captured standard error so far, to search only what comes after. */
static long log_mark(void) {
    fflush(stderr);
    struct stat st;
    return stat(g_log_path, &st) == 0 ? (long)st.st_size : 0;
}

/** Returns true when the captured standard error after mark contains needle. */
static bool logged_since(long mark, const char* needle) {
    fflush(stderr);
    FILE* f = fopen(g_log_path, "rb");
    if (!f)
        return false;
    fseek(f, mark, SEEK_SET);
    static char text[1 << 20];
    const size_t n = fread(text, 1, sizeof(text) - 1u, f);
    text[n] = 0;
    fclose(f);
    return strstr(text, needle) != NULL;
}

/** Points the library at a fresh root directory (created empty unless it exists) and registers the hooks. */
static void start_root(const char* name, const char* id, bool init) {
    const char* root = host("%s", name);
    mkdir(root, 0700);
    nand_shutdown();
    setenv("THAWMERE_NAND", root, 1);
    nand_setup(id, false);
    hooks_init(&g_map);
    nand_hooks_init(&g_map);
    nand_set_space_query(NULL);
    nand_set_open_hook(NULL);
    if (init)
        check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK, "N1e NANDInit returns OK");
    snprintf(g_home_host, sizeof(g_home_host), "%s%s", root, g_home);
}

static const char* in_home(const char* rel) {
    static char out[4][1024];
    static u32 next;
    char* p = out[next++ % 4u];
    snprintf(p, 1024, "%s/%s", g_home_host, rel);
    return p;
}

static const char* nand_home(const char* rel) {
    static char out[4][128];
    static u32 next;
    char* p = out[next++ % 4u];
    snprintf(p, 128, "%s/%s", g_home, rel);
    return p;
}

static void make_map(SymMap* map, int skip) {
    map->capacity = F_COUNT + 1;
    map->count = 0;
    map->entries = (SymMapEntry*)calloc(map->capacity, sizeof(SymMapEntry));
    for (int i = 0; i <= F_COUNT; i++) {
        if (i == skip)
            continue;
        test_sym_add(map, FN_BASE + (u32)i * 0x10u, 0x10, i == F_COUNT ? "SCInit" : g_names[i]);
    }
}

static void test_root_settings(void) {
    long mark = log_mark();
    setenv("THAWMERE_NAND", "", 1);
    nand_setup("ZZZZ01", true);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (empty)") == 0,
          "N34a a set but empty THAWMERE_NAND is invalid, no fallback");
    check(logged_since(mark, "[nand] root: invalid (empty)"), "N34b the start line gives the reason class");
    put_file(host("plainfile"), "x");
    setenv("THAWMERE_NAND", host("plainfile"), 1);
    nand_setup("ZZZZ01", true);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (not a directory)") == 0,
          "N34c a THAWMERE_NAND that is not a directory is invalid");
    setenv("THAWMERE_NAND", host("missing-dir"), 1);
    nand_setup("ZZZZ01", true);
    check(!nand_root_valid() && !exists(host("missing-dir")), "N34d a missing THAWMERE_NAND is invalid, not created");
    unsetenv("THAWMERE_NAND");

    mkdir(host("xdg"), 0700);
    mkdir(host("home"), 0700);
    setenv("HOME", host("home"), 1);
    setenv("XDG_DATA_HOME", host("xdg"), 1);
    nand_setup("ZZZZ01", false);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (unset outside a play session)") == 0 &&
              !exists(host("xdg/Thawmere")),
          "N34e unset outside a play session is invalid and creates nothing");
    unsetenv("THAWMERE_PAD");
    check(!nand_play_session(false, false), "N34f no play session outside window mode");
    check(!nand_play_session(true, true), "N34g no play session with --limit");
    setenv("THAWMERE_PAD", "", 1);
    check(!nand_play_session(true, false), "N34h no play session with THAWMERE_PAD set but empty");
    setenv("THAWMERE_PAD", "1:0", 1);
    check(!nand_play_session(true, false), "N34i no play session with THAWMERE_PAD set");
    unsetenv("THAWMERE_PAD");
    check(nand_play_session(true, false), "N34j a play session: window, no --limit, no THAWMERE_PAD");

    mkdir(host("xdg/Thawmere"), 0755);
    nand_setup("ZZZZ01", true);
    struct stat st;
    check(nand_root_valid() && strcmp(nand_root_status(), "XDG_DATA_HOME default") == 0 &&
              is_dir(host("xdg/Thawmere/nand")),
          "N34k the default comes from an absolute XDG_DATA_HOME");
    check(stat(host("xdg/Thawmere/nand"), &st) == 0 && (st.st_mode & 0777) == 0700,
          "N34l a missing default directory is made with mode 0700");
    check(stat(host("xdg/Thawmere"), &st) == 0 && (st.st_mode & 0777) == 0755,
          "N34m an existing parent of the default is left as it is");
    setenv("XDG_DATA_HOME", "relative/xdg", 1);
    nand_setup("ZZZZ01", true);
    check(nand_root_valid() && strcmp(nand_root_status(), "HOME default") == 0 &&
              is_dir(host("home/.local/share/Thawmere/nand")) && !exists("relative"),
          "N34n a relative XDG_DATA_HOME is ignored and HOME gives the default");
    unsetenv("XDG_DATA_HOME");
    unsetenv("HOME");
    nand_setup("ZZZZ01", true);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (no home variable)") == 0,
          "N29a HOME unset gives an invalid default root");
    setenv("HOME", "", 1);
    nand_setup("ZZZZ01", true);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (no home variable)") == 0,
          "N29b HOME empty gives an invalid default root");
    setenv("HOME", "relative-home", 1);
    nand_setup("ZZZZ01", true);
    check(!nand_root_valid() && !exists("relative-home"), "N29c HOME relative gives an invalid default root");
    unsetenv("HOME");

    mkdir(host("rel"), 0700);
    char cwd[1024];
    if (!getcwd(cwd, sizeof(cwd)) || chdir(g_base) != 0) {
        printf("cannot change directory\n");
        exit(2);
    }
    setenv("THAWMERE_NAND", "rel", 1);
    nand_setup("ZZZZ01", false);
    if (chdir(cwd) != 0)
        exit(2);
    hooks_init(&g_map);
    nand_hooks_init(&g_map);
    check(nand_root_valid() && strcmp(nand_root_status(), "THAWMERE_NAND") == 0,
          "N26a a relative THAWMERE_NAND is a valid root");
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK && is_dir(host("rel%s", g_home)),
          "N26b a relative root is resolved against the start directory, once");
    nand_shutdown();
}

static void test_invalid_root(void) {
    unsetenv("THAWMERE_NAND");
    nand_setup("ZZZZ01", false);
    hooks_init(&g_map);
    nand_hooks_init(&g_map);
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK, "N35a NANDInit returns OK with an invalid root");
    check(create("a") == FATAL, "N35b a call with an invalid root gives FATAL_ERROR");
    check(acall(F_DELETE_ASYNC, str("a"), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == FATAL,
          "N35c an async call with an invalid root gives FATAL_ERROR through the callback");

    long mark = log_mark();
    put_file(host("r-file"), "");
    mkdir(host("rootf"), 0700);
    put_file(host("rootf/title"), "x");
    start_root("rootf", "ZZZZ01", true);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (cannot create home)") == 0,
          "N27a a file at the first home-chain component makes the root invalid");
    check(logged_since(mark, "cannot create home"), "N27b the NANDInit line says cannot create home");
    check(create("a") == FATAL, "N27c later calls give FATAL_ERROR");
    mkdir(host("rootl"), 0700);
    mkdir(host("elsewhere"), 0700);
    if (symlink(host("elsewhere"), host("rootl/title")) != 0)
        exit(2);
    start_root("rootl", "ZZZZ01", true);
    check(!nand_root_valid() && !exists(host("elsewhere/00010000")),
          "N27d a symbolic link at the first home-chain component makes the root invalid, never followed");
    nand_shutdown();
}

static void test_init_order(void) {
    start_root("r-init", "ZZZZ01", false);
    long mark = log_mark();
    check(call(F_OPEN_ASYNC, str("x"), info(0), A_READ, 0, BLOCK, 0, 0) == INVALID && deliver() == 0,
          "N30 a null callback before init gives INVALID at once and posts nothing");
    check(create("x") == FATAL, "N33a a sync call before NANDInit gives FATAL_ERROR");
    check(acall(F_CREATE_ASYNC, str("x"), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0) == FATAL,
          "N33b an async call before NANDInit gives FATAL_ERROR through the callback");
    check(logged_since(mark, "not initialised"), "N33c a call before NANDInit is reported");
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK, "N1a NANDInit returns OK");
    check(is_dir(g_home_host), "N1b NANDInit creates the home directory chain on an empty root");
    check(create("first") == OK && exists(in_home("first")), "N1c a create in home succeeds after NANDInit");
    struct stat st;
    check(stat(g_home_host, &st) == 0 && (st.st_mode & 0777) == 0700, "N1d the home chain is made with mode 0700");
    nand_shutdown();
}

static void test_paths(void) {
    start_root("r-path", "ZZZZ01", true);
    check(create("rel") == OK && exists(in_home("rel")), "N2a a relative path resolves against home");
    check(open_(nand_home("rel"), 0, A_READ) == OK && close_(0) == OK, "N2b the absolute form names the same file");
    check(mkdir_("abcdefghijkl") == OK && mkdir_("abcdefghijkl/abcdefghijkl") == OK,
          "N3a 12-character components are accepted");
    check(create("abcdefghijkl/abcdefghijkl/abcdefg") == OK, "N3b a 63-character path (64 with the NUL) is accepted");
    check(create("abcdefghijkl/abcdefghijkl/abcdefgh") == INVALID, "N3c a 64-character path is INVALID");
    check(create("abcdefghijklm") == INVALID, "N3d a 13-character component is INVALID");
    check(mkdir_("b") == OK && mkdir_("b/c") == OK && mkdir_("b/c/d") == OK && create("b/c/d/e") == OK,
          "N3e eight components are accepted");
    check(create("b/c/d/e2/f") == MAXDEPTH, "N3f nine components give MAXDEPTH");
    check(create("./x") == INVALID && create("b/./x") == INVALID, "N3g a . component is INVALID");
    check(create("b//x") == INVALID && create("b/") == INVALID && create("") == INVALID,
          "N3h an empty component is INVALID");
    check(create("x\001y") == INVALID && create("x\177") == INVALID, "N3i a non-printable character is INVALID");
    check(create("/aaaa/bbbb/cccc/dddd/eeee/ffff/gggg/hhhh/iiii/jjjj/kkkk/llll/mmmm") == INVALID,
          "N28 a path over 64 bytes and deeper than 8 components is INVALID");
    check(create("../x") == INVALID && create("b/../../x") == INVALID && !exists(host("r-path/title/00010000/x")),
          "N4a .. components are refused, never resolved");
    check(create("/title/../x") == INVALID, "N4b /../ is refused");
    char outside[128];
    snprintf(outside, sizeof(outside), "%s/escape", g_base);
    check(create(outside) == INVALID && !exists(outside), "N4c an absolute host path with long names is INVALID");
    const bool tmp_free = !exists("/tmp/nandesc");
    check(tmp_free && create("/tmp/nandesc") == ACCESS && !exists("/tmp/nandesc"),
          "N4d an absolute host path is refused by the write rule, nothing made on the host");
    check(status("/tmp") == NOEXISTS, "N4e an absolute host path reads as missing");
    nand_shutdown();
}

static void test_rules(void) {
    start_root("r-rule", "ZZZZ01", true);
    mkdir(host("outside"), 0700);
    long mark = log_mark();
    if (symlink(host("outside"), in_home("ln")) != 0)
        exit(2);
    check(create("ln/x") == ACCESS && !exists(host("outside/x")), "N4e a symbolic link in home is refused, ACCESS");
    check(logged_since(mark, "symbolic link"), "N24a the link is reported");
    check(mkdir_("sub") == OK, "N4f a subdirectory is made");
    put_file(host("outside/target"), "secret");
    if (symlink(host("outside/target"), in_home("sub/ln2")) != 0)
        exit(2);
    check(popen_("sub/ln2", 0, A_READ) == ACCESS, "N24b a link met as the last component of an open gives ACCESS");
    u8 t = 0;
    check(type("sub/ln2", &t) == ACCESS && status("sub/ln2") == ACCESS, "N24c status and type of a link give ACCESS");
    check(del("sub/ln2") == ACCESS && exists(host("outside/target")) && exists(in_home("sub/ln2")),
          "N24d deleting a link gives ACCESS and touches neither link nor target");
    if (symlink(host("outside"), host("r-rule/title/00010000/up")) != 0)
        exit(2);
    check(call(F_PRIVATE_STATUS, str("/title/00010000/up"), OUT, 0, 0, 0, 0, 0) == NOEXISTS,
          "N4g a link planted in the root outside home is never reached");

    char sibling[64];
    snprintf(sibling, sizeof(sibling), "%s2", g_home);
    mkdir(host("r-rule%s2", g_home), 0700);
    char sibling_file[80];
    snprintf(sibling_file, sizeof(sibling_file), "%s/x", sibling);
    mark = log_mark();
    check(create(sibling_file) == ACCESS && !exists(host("r-rule%s2/x", g_home)),
          "N5a a sibling whose name starts with the home name is outside home");
    check(logged_since(mark, "write outside the home directory"), "N5b the refusal is reported");
    check(create("/title/00010000/x") == ACCESS, "N5c a write above home is refused");
    check(mkdir_(g_home) == ACCESS, "N5e a create on home itself is refused");
    check(del(g_home) == ACCESS, "N5f a delete of home itself is refused");
    check(is_dir(g_home_host), "N5d home survives a refused delete");
    check(status("/title") == NOEXISTS, "N6a a status outside home is NOEXISTS though the host has /title");
    check(type("/title", &t) == NOEXISTS && t == 0, "N6b a type query outside home writes NONE, NOEXISTS");
    put_file(host("r-rule/title/00010000/plain"), "p");
    check(open_("/title/00010000/plain", 0, A_READ) == NOEXISTS &&
              popen_("/title/00010000/plain", 0, A_READ) == NOEXISTS,
          "N6c a read-only open outside home is NOEXISTS");
    check(status(g_home) == OK && type(g_home, &t) == OK && t == 2, "N6d home itself counts as inside for reads");

    check(open_("/shared2/x", 0, 0) == INVALID, "N7a NANDOpen of /shared2/x with access 0 is INVALID (step 3)");
    check(open_("/shared2/x", 0, A_READ) == ACCESS, "N7b a read-only public open of /shared2 is ACCESS");
    check(open_("/shared2", 0, A_READ) == ACCESS, "N7c the public refusal covers /shared2 itself");
    check(popen_("/shared2/x", 0, A_READ) == NOEXISTS, "N7d NANDPrivateOpen of /shared2/x is NOEXISTS");
    check(create("/shared2/x") == ACCESS, "N7e NANDPrivateCreate of /shared2/x is ACCESS (write rule)");
    check(call(F_DELETE, str("/shared2/x"), 0, 0, 0, 0, 0, 0) == ACCESS, "N7f NANDDelete on /shared2 is ACCESS");
    check(acall(F_DELETE_ASYNC, str("/shared2/x"), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == ACCESS,
          "N7g NANDDeleteAsync on /shared2 is ACCESS");
    check(status("/shared2/x") == NOEXISTS, "N7h NANDPrivateGetStatus on /shared2 is NOEXISTS");
    check(type("/shared2/x", &t) == NOEXISTS && t == 0, "N7i NANDPrivateGetTypeAsync on /shared2 writes NONE");
    check(acall(F_CREATE_ASYNC, str("/shared2/x"), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0) == ACCESS,
          "N7j a public create on /shared2 is ACCESS");
    nand_shutdown();
}

static void test_files(void) {
    start_root("r-file2", "ZZZZ01", true);
    check(create("f") == OK && open_("f", 0, A_RW) == OK, "N8a create a file and open it read-write");
    check(write_(0, "hello") == 5, "N8c a write returns the bytes written");
    check(seek(0, 0, 0) == 0, "N8d seek to the start returns 0");
    memset(ram(BUFFER, 16), 0, 16);
    check(read_(0, BUFFER, 16) == 5 && memcmp(ram(BUFFER, 5), "hello", 5) == 0, "N8e a read returns the bytes read");
    check(read_(0, BUFFER, 16) == 0, "N8f a read at the end returns 0");
    check(seek(0, -2, 2) == 3 && read_(0, BUFFER, 16) == 2 && memcmp(ram(BUFFER, 2), "lo", 2) == 0,
          "N8g seek from the end then read");
    check(seek(0, -1, 1) == 4, "N8h seek from the current position");
    check(seek(0, 0, 2) == 5 && write_(0, "!") == 1, "N8i a write at the end extends the file");
    check(close_(0) == OK && strcmp(file_text(in_home("f")), "hello!") == 0, "N8j close keeps the bytes on the host");
    check(close_(0) == INVALID, "N8k a close with no open handle is INVALID");
    check(read_(0, BUFFER, 4) == INVALID, "N8l a read with no open handle is INVALID");
    check(acall(F_READ_ASYNC, info(0), BUFFER, 4, CALLBACK_FN, BLOCK, 0, 0) == INVALID,
          "N8m an async read with no handle is INVALID through the callback");
    check(open_("f", 1, A_READ) == OK && acall(F_READ_ASYNC, info(1), BUFFER, 3, CALLBACK_FN, BLOCK, 0, 0) == 3 &&
              acall(F_CLOSE_ASYNC, info(1), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == OK,
          "N8n async read and close");
    check(open_("f", 2, A_WRITE) == OK, "N21a open write-only");
    check(read_(2, BUFFER, 4) == ACCESS, "N21b a read on a write-only handle is ACCESS");
    check(close_(2) == OK && open_("f", 2, A_READ) == OK && write_(2, "x") == ACCESS,
          "N21c a write on a read-only handle is ACCESS");
    check(seek(2, -1, 0) == INVALID, "N22a a seek below 0 is INVALID");
    check(seek(2, 7, 0) == INVALID, "N22b a seek past the end is INVALID");
    check(seek(2, 6, 0) == 6, "N22c a seek to the end is accepted");
    check(seek(2, 0, 3) == INVALID, "N22d whence 3 is INVALID");
    close_(2);
    check(open_("missing", 3, A_READ) == NOEXISTS, "N8o opening a missing file is NOEXISTS and creates nothing");
    check(!exists(in_home("missing")), "N8p opening never creates");
    check(mkdir_("d") == OK && open_("d", 3, A_READ) == INVALID, "N8q opening a directory is INVALID");
    check(open_("f", 3, 4) == INVALID, "N8r access 4 is INVALID");
    check(acall(F_OPEN_ASYNC, str("f"), info(3), A_READ, CALLBACK_FN, BLOCK, 0, 0) == OK && close_(3) == OK,
          "N8s NANDOpenAsync opens");

    for (u32 i = 0; i < 16u; i++)
        check(open_("f", 10u + i, A_READ) == OK, "N9a sixteen handles open");
    check(open_("f", 40, A_READ) == MAXFD, "N9b a seventeenth is MAXFD");
    for (u32 i = 0; i < 16u; i++)
        close_(10u + i);
    check(open_("f", 40, A_READ) == OK && close_(40) == OK, "N9c a closed handle frees its slot");

    check(create("f") == EXISTS, "N10a creating an existing file is EXISTS");
    check(mkdir_("d") == EXISTS && create("d") == EXISTS, "N10b creating over a directory is EXISTS");
    check(create("nodir/f") == NOEXISTS, "N10c a missing parent is NOEXISTS");
    check(acall(F_CREATE_DIR_ASYNC, str("e"), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0) == OK && is_dir(in_home("e")),
          "N10d NANDCreateDirAsync makes a directory");
    check(acall(F_CREATE_ASYNC, str("e/g"), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0) == OK && exists(in_home("e/g")) &&
              strcmp(file_text(in_home("e/g")), "") == 0,
          "N10e NANDCreateAsync makes an empty file");

    check(del("e/g") == OK && !exists(in_home("e/g")), "N11a delete a file");
    check(create("d/x") == OK && mkdir_("d/y") == OK && create("d/y/z") == OK, "N11b fill a directory");
    check(del("d") == OK && !exists(in_home("d")), "N11c delete a non-empty directory with its contents");
    check(open_("f", 0, A_READ) == OK, "N11d open a file");
    check(del("f") == OPENFD && exists(in_home("f")), "N11e deleting an open file is OPENFD");
    check(mkdir_("h") == OK && create("h/i") == OK && open_("h/i", 1, A_READ) == OK, "N11f open a file in a dir");
    check(del("h") == OPENFD && exists(in_home("h/i")), "N11g deleting a dir holding an open file is OPENFD");
    check(close_(0) == OK && close_(1) == OK && del("f") == OK && del("h") == OK, "N11h after close both delete");
    check(del("f") == NOEXISTS, "N11i deleting a missing file is NOEXISTS");
    check(acall(F_DELETE_ASYNC, str("e"), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == OK && !exists(in_home("e")),
          "N11j NANDDeleteAsync deletes");
    check(acall(F_PRIVATE_DELETE_ASYNC, str("e"), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == NOEXISTS,
          "N11k NANDPrivateDeleteAsync of a missing path is NOEXISTS");

    check(call(F_PRIVATE_CREATE, str("s"), 0x3F, 0x05, 0, 0, 0, 0) == OK, "N12a create with perm and attr");
    memset(ram(OUT, 8), 0xEE, 8);
    check(status("s") == OK && rd32(OUT) == 0 && ram(OUT, 8)[4] == 0 && ram(OUT, 8)[5] == 0 && ram(OUT, 8)[6] == 5 &&
              ram(OUT, 8)[7] == 0x3F,
          "N12b status gives owner 0, group 0 and the attr and perm given at create");
    put_file(in_home("planted"), "p");
    memset(ram(OUT, 8), 0xEE, 8);
    check(acall(F_PRIVATE_STATUS_ASYNC, str("planted"), OUT, CALLBACK_FN, BLOCK, 0, 0, 0) == OK &&
              ram(OUT, 8)[6] == 0 && ram(OUT, 8)[7] == 0x30,
          "N12c a file the run did not create reports perm 0x30, attr 0");
    check(status("nothing") == NOEXISTS, "N12d status of a missing path is NOEXISTS");
    u8 t = 0;
    check(type("s", &t) == OK && t == 1, "N12e type of a file is FILE");
    check(mkdir_("dd") == OK && type("dd", &t) == OK && t == 2, "N12f type of a directory is DIR");
    check(type("nothing", &t) == NOEXISTS && t == 0, "N12g type of a missing path writes NONE, NOEXISTS");
    check(type("nodir/x", &t) == NOEXISTS && t == 0, "N12h type under a missing parent writes NONE, NOEXISTS");

    u32 a = info(5);
    memset(ram(a - 8u, 0x110), 0xAA, 0x110);
    check(open_("s", 5, A_RW) == OK, "N23a open for the info check");
    const u8* p = ram(a, 0x100);
    const char* abs = nand_home("s");
    const size_t n = strlen(abs) + 1u;
    bool rest = true;
    for (u32 i = 0x89u; i < INFO_STRIDE; i++)
        rest = rest && p[i] == 0xAA;
    check(rd32(a) > 0 && rd32(a) < 0x80000000u, "N23b a positive handle number at 0x0");
    check(p[4] == 0xAA && p[5] == 0xAA && p[6] == 0xAA && p[7] == 0xAA, "N23c nothing written at 0x4");
    check(memcmp(p + 8, abs, n) == 0 && p[8 + n] == 0xAA, "N23d the absolute path and its NUL at 0x8, no more");
    bool middle = true;
    for (u32 i = 0x48; i < 0x88; i++)
        middle = middle && p[i] == 0xAA;
    check(middle, "N23e nothing written at 0x48 to 0x87");
    check(p[0x88] == A_RW && p[0x89] == 0xAA && rest, "N23f the access byte at 0x88 and nothing past it");
    check(ram(a - 8u, 8)[0] == 0xAA && ram(a - 8u, 8)[7] == 0xAA, "N23g nothing before the info");

    check(open_("s", 5, 0) == INVALID && read_(5, BUFFER, 1) == 0, "N25a a re-open failing in step 3 keeps the handle");
    check(open_("absent", 5, A_READ) == NOEXISTS && read_(5, BUFFER, 1) == INVALID,
          "N25b a re-open failing in step 5 leaves the info closed");
    check(open_("s", 5, A_READ) == OK && open_("s", 5, A_READ) == OK && close_(5) == OK && close_(5) == INVALID,
          "N25c a successful re-open replaces the handle");
    nand_shutdown();
}

static void test_safe(void) {
    start_root("r-safe", "ZZZZ01", true);
    check(safe_open("nofile", 0, A_RW) == NOEXISTS, "N13a a safe open of a missing file is NOEXISTS (callback)");
    check(safe_close(0) == INVALID, "N15a a safe close after a failed safe open is INVALID");
    check(acall(F_SAFE_CLOSE_ASYNC, info(0), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == INVALID,
          "N15b the async safe close after a failed safe open is INVALID");
    check(!exists(in_home("nofile")), "N15c no host change after a failed safe open");

    put_file(in_home("save"), "old-data");
    memset(ram(BUFFER + 0x1000u, 0x4000u), 0x5C, 0x4000u);
    check(safe_open("save", 0, A_RW) == OK, "N13b a safe open for read-write");
    check(read_(0, BUFFER, 3) == 3 && memcmp(ram(BUFFER, 3), "old", 3) == 0, "N13c the working copy holds the data");
    check(seek(0, 0, 0) == 0 && write_(0, "NEW") == 3, "N13d writes go to the working copy");
    check(strcmp(file_text(in_home("save")), "old-data") == 0, "N13e the original is unchanged before the close");
    check(ram(BUFFER + 0x1000u, 1)[0] == 0x5C && ram(BUFFER + 0x4FFFu, 1)[0] == 0x5C,
          "N13f the safe-open buffer is never written");
    check(safe_close(0) == OK && strcmp(file_text(in_home("save")), "NEW-data") == 0,
          "N13g the safe close commits the working copy");
    check(!exists(in_home(".thawmere-work.save")), "N13h no working file is left after the commit");
    check(safe_open("save", 1, A_READ) == OK && read_(1, BUFFER, 3) == 3 &&
              acall(F_SAFE_CLOSE_ASYNC, info(1), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == OK,
          "N13i a read-only safe open is a plain open and closes");
    check(open_("save", 1, A_READ) == OK && safe_close(1) == INVALID && close_(1) == OK,
          "N13j a safe close of a plain handle is INVALID");

    check(safe_open("save", 2, A_WRITE) == OK && write_(2, "PLAIN") == 5 && close_(2) == OK,
          "N16a a plain close of a safe-open write handle is OK");
    check(strcmp(file_text(in_home("save")), "NEW-data") == 0 && !exists(in_home(".thawmere-work.save")),
          "N16b it discards the working copy and leaves the original");

    check(safe_open("save", 3, A_RW) == OK && write_(3, "LOST") == 4, "N14a a safe open left without a close");
    check(strcmp(file_text(in_home("save")), "NEW-data") == 0, "N14b the original stays unchanged");
    put_file(in_home(".keepme"), "k");
    put_file(in_home(".thawmere-work.zz"), "left over");
    if (mkdir(in_home("sub"), 0700) != 0)
        exit(2);
    put_file(in_home("sub/.thawmere-work.q"), "left over");
    if (mkdir(in_home(".thawmere-work.dd"), 0700) != 0)
        exit(2);
    nand_shutdown();
    check(exists(in_home(".thawmere-work.zz")), "P1 a planted working file is in place before the next NANDInit");
    start_root("r-safe", "ZZZZ01", true);
    check(!exists(in_home(".thawmere-work.zz")) && !exists(in_home("sub/.thawmere-work.q")) &&
              !exists(in_home(".thawmere-work.save")),
          "N14d NANDInit removes leftover working files in the home tree");
    check(exists(in_home(".keepme")) && strcmp(file_text(in_home("save")), "NEW-data") == 0,
          "N14e it leaves a non-matching dot-file and the originals alone");
    check(is_dir(in_home(".thawmere-work.dd")), "N45a cleanup leaves a matching directory in place");
    check(logged_since(0, "[nand] cleanup: \".thawmere-work.dd\" is not a regular file; left in place"),
          "N45b the matching directory left in place is reported");

    check(acall(F_SAFE_OPEN_ASYNC, str("nofile"), info(4), A_RW, 0, 0x100, CALLBACK_FN, BLOCK) == INVALID,
          "N31a a safe open of a missing file with a null buffer is INVALID (step 3)");
    check(acall(F_SAFE_OPEN_ASYNC, str("save"), info(4), A_RW, BUFFER, 0, CALLBACK_FN, BLOCK) == INVALID,
          "N31b a safe open with size 0 is INVALID");
    check(safe_open("/shared2/x", 4, A_READ) == ACCESS, "N31c a public safe open on /shared2 is ACCESS");
    nand_shutdown();
}

static void test_usage(void) {
    start_root("r-use", "ZZZZ01", true);
    nand_set_space_query(fake_space);
    const u64 block = 131072u;
    g_fake_space.free_bytes = 10u * block;
    g_fake_space.free_inodes = 5;
    g_fake_space.inode_limit = true;
    const u32 answer = OUT;
    memset(ram(answer, 4), 0xEE, 4);
    check(acall(F_CHECK_ASYNC, 10, 5, answer, CALLBACK_FN, BLOCK, 0, 0) == OK && rd32(answer) == 0,
          "N17a enough room gives answer 0 and OK");
    check(acall(F_CHECK_ASYNC, 11, 1, answer, CALLBACK_FN, BLOCK, 0, 0) == OK && rd32(answer) == 4u,
          "N17b space short only sets bit 2");
    check(acall(F_CHECK_ASYNC, 1, 6, answer, CALLBACK_FN, BLOCK, 0, 0) == OK && rd32(answer) == 8u,
          "N17c inodes short only sets bit 3");
    check(acall(F_CHECK_ASYNC, 0x8000u, 6, answer, CALLBACK_FN, BLOCK, 0, 0) == OK && rd32(answer) == 12u,
          "N17d both short set bits 2 and 3, in 64 bits");
    g_fake_space.inode_limit = false;
    check(acall(F_CHECK_ASYNC, 1, 0xFFFFFFFFu, answer, CALLBACK_FN, BLOCK, 0, 0) == OK && rd32(answer) == 0,
          "N17e with no inode limit bit 3 is never set");
    check(call(F_FREE_AREA, OUT, OUT + 4u, 0, 0, 0, 0, 0) == OK && rd32(OUT) == 10u &&
              rd32(OUT + 4u) == NAND_FREE_INODES_CEILING,
          "N18a free blocks from the host; with no inode limit free inodes is the ceiling");
    g_fake_space.inode_limit = true;
    g_fake_space.free_bytes = 11u * block - 1u;
    check(call(F_FREE_AREA, OUT, OUT + 4u, 0, 0, 0, 0, 0) == OK && rd32(OUT) == 10u && rd32(OUT + 4u) == 5u,
          "N18b free blocks round down; free inodes from the host");
    g_fake_space.free_bytes = 0xFFFFFFFFFFFFull;
    g_fake_space.free_inodes = 0xFFFFFFFFFFull;
    check(call(F_FREE_AREA, OUT, OUT + 4u, 0, 0, 0, 0, 0) == OK && rd32(OUT) == NAND_FREE_BLOCKS_CEILING &&
              rd32(OUT + 4u) == NAND_FREE_INODES_CEILING,
          "N18c each figure is capped at its ceiling");
    check(acall(F_CHECK_ASYNC, 1, 1, 0, CALLBACK_FN, BLOCK, 0, 0) == INVALID, "N17f a null answer is INVALID");
    nand_set_space_query(NULL);
    check(call(F_FREE_AREA, OUT, OUT + 4u, 0, 0, 0, 0, 0) == OK && rd32(OUT) > 0,
          "N18d the host query reports room on the test's file system");
    nand_shutdown();
}

static void test_misc(void) {
    start_root("r-misc", "ZZZZ01", true);
    check(create("keep") == OK && open_("keep", 0, A_RW) == OK && write_(0, "abc") == 3, "N19a state before");
    check(create("keep2") == OK && safe_open("keep2", 1, A_RW) == OK && write_(1, "xyz") == 3,
          "N19b a safe-open write handle before");
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK, "N19c a second NANDInit returns OK");
    check(seek(0, 0, 0) == 0 && read_(0, BUFFER, 3) == 3 && exists(in_home("keep")),
          "N19d a second NANDInit leaves open handles and files alone");
    check(safe_close(1) == OK && strcmp(file_text(in_home("keep2")), "xyz") == 0,
          "N19e a second NANDInit leaves a working copy in use alone");
    close_(0);

    const u32 end = 0x80000000u + g_cpu.ram_size;
    check(ram(end - 4u, 4) != NULL && ram(end - 4u, 8) == NULL,
          "P2 guest memory ends where the test expects (black-box check)");
    check(open_("keep", 0, A_READ) == OK, "N20b open");
    check(read_(0, end - 4u, 8) == INVALID, "N20c a read buffer past guest memory is INVALID");
    check(call(F_OPEN, str("keep"), end - 0x40u, A_READ, 0, 0, 0, 0) == INVALID,
          "N20d an info past guest memory is INVALID");
    check(call(F_PRIVATE_STATUS, str("keep"), end - 4u, 0, 0, 0, 0, 0) == INVALID,
          "N20e a status past guest memory is INVALID");
    memcpy(ram(end - 3u, 3), "kee", 3);
    check(call(F_PRIVATE_CREATE, end - 3u, 0x30, 0, 0, 0, 0, 0) == INVALID && !exists(in_home("kee")),
          "N20f a path running past guest memory is INVALID");
    check(acall(F_READ_ASYNC, info(0), BUFFER, 3, CALLBACK_FN, end - 4u, 0, 0) == INVALID,
          "N20g a command block past guest memory is INVALID");
    check(call(F_FREE_AREA, OUT, end - 2u, 0, 0, 0, 0, 0) == INVALID, "N20h an output past guest memory is INVALID");
    close_(0);

    check(call(F_OPEN_ASYNC, str("keep"), info(1), A_READ, 0, BLOCK, 0, 0) == INVALID && deliver() == 0,
          "N30b a null callback after init gives INVALID at once");
    check(call(F_OPEN_ASYNC, str("missing"), info(1), A_READ, CALLBACK_FN, BLOCK + 0x100u, 0, 0) == OK &&
              call(F_CREATE_ASYNC, str("keep"), 0x30, 0, CALLBACK_FN, BLOCK + 0x200u, 0, 0) == OK &&
              call(F_CREATE_ASYNC, str("new"), 0x30, 0, CALLBACK_FN, BLOCK + 0x300u, 0, 0) == OK &&
              call(F_OPEN_ASYNC, str("/shared2/x"), info(1), A_READ, CALLBACK_FN, BLOCK + 0x400u, 0, 0) == OK,
          "N32a async calls return OK at once, errors included");
    check(deliver() == 4u && g_results[0] == NOEXISTS && g_results[1] == EXISTS && g_results[2] == OK &&
              g_results[3] == ACCESS,
          "N32b their results reach the callbacks");
    check(g_blocks[0] == BLOCK + 0x100u && g_blocks[1] == BLOCK + 0x200u && g_blocks[2] == BLOCK + 0x300u &&
              g_blocks[3] == BLOCK + 0x400u,
          "N32c in call order, each with its command block");
    nand_shutdown();

    SymMap partial = {0};
    make_map(&partial, F_SEEK_ASYNC);
    long mark = log_mark();
    hooks_init(&partial);
    nand_hooks_init(&partial);
    check(logged_since(mark, "NANDSeekAsync is not in the map"), "N37 a name missing from the map is reported");
    free(partial.entries);
}

static void test_r13_transfer(void) {
    start_root("r-r13t", "ZZZZ01", true);
    check(create("t") == OK && open_("t", 0, A_RW) == OK && write_(0, "abcdef") == 6 && seek(0, 0, 0) == 0,
          "R13a a file to transfer with");
    check(ram(0x80000000u, 4) != NULL && ram(0x90000000u, 4) != NULL && ram(MEM2_BUFFER, 16) != NULL,
          "P3 MEM1 and MEM2 are both mapped (black-box check)");
    const u32 mem1 = g_cpu.ram_size;
    const u32 mem2 = g_cpu.exram_size;
    long mark = log_mark();
    check(read_(0, BUFFER, mem1 + 0x100u) == INVALID && write_n(0, BUFFER, mem1 + 0x100u) == INVALID,
          "N48a a read and a write longer than MEM1 from a MEM1 buffer are INVALID");
    check(read_(0, MEM2_BUFFER, mem2 + 0x100u) == INVALID && write_n(0, MEM2_BUFFER, mem2 + 0x100u) == INVALID,
          "N48b a read and a write longer than MEM2 from a MEM2 buffer are INVALID");
    check(logged_since(mark, "buffer outside guest memory"), "N48c the oversize buffer is reported as such");
    check(seek(0, 0, 1) == 0, "N48d the refused transfers moved nothing");
    memcpy(ram(MEM2_BUFFER, 3), "xyz", 3);
    check(write_n(0, MEM2_BUFFER, 3) == 3 && seek(0, 0, 0) == 0 && read_(0, MEM2_BUFFER + 8u, 3) == 3 &&
              memcmp(ram(MEM2_BUFFER + 8u, 3), "xyz", 3) == 0,
          "N48e a MEM2 buffer inside MEM2 transfers");
    mark = log_mark();
    check(read_(0, BUFFER, 0x80000000u) == INVALID && write_n(0, BUFFER, 0xFFFFFFFFu) == INVALID,
          "N48f a negative length is INVALID");
    check(logged_since(mark, "length above 0x7FFFFFFF"), "N48g a negative length is refused for its length first");
    check(close_(0) == OK && open_("t", 1, A_READ) == OK && open_("t", 2, A_WRITE) == OK, "R13b one-way handles");
    mark = log_mark();
    check(write_n(1, BUFFER, 0x80000000u) == INVALID && read_(2, BUFFER, 0x80000000u) == INVALID,
          "N48h a negative length is INVALID before ACCESS on a wrong-direction handle");
    check(logged_since(mark, "length above 0x7FFFFFFF"), "N48i and is reported for its length");
    check(read_(1, 0, 0) == 0 && write_n(2, 0, 0) == 0,
          "N44a a read and a write of length 0 with a null buffer give 0");
    check(read_(1, 0xFFFFFFF0u, 0) == 0, "N44b a length-0 read with an unmapped buffer gives 0");
    check(read_(2, 0, 0) == ACCESS && write_n(1, 0, 0) == ACCESS,
          "N44c length 0 on a wrong-direction handle is ACCESS");
    check(read_(9, 0, 0) == INVALID && write_n(9, 0, 0) == INVALID,
          "N44d length 0 on an info with no open handle is INVALID");
    check(acall(F_READ_ASYNC, info(9), 0, 0, CALLBACK_FN, BLOCK, 0, 0) == INVALID,
          "N44e an async length-0 read with no handle is INVALID through the callback");

    char line[160];
    mark = log_mark();
    check(read_(9, BUFFER, 4) == INVALID, "N47a a read with no handle");
    snprintf(line, sizeof(line), "[nand] NANDRead info=%08x -> INVALID (", info(9));
    check(logged_since(mark, line), "N47b the line of a refused handle call has info= and no handle");
    const u32 number = rd32(info(1));
    mark = log_mark();
    check(write_(1, "q") == ACCESS, "N47c a write on a read-only handle");
    snprintf(line, sizeof(line), "[nand] NANDWrite info=%08x handle=%u -> ACCESS (", info(1), number);
    check(logged_since(mark, line), "N47d the line of a refused open handle has info= and handle=");
    mark = log_mark();
    check(call(F_SEEK_ASYNC, info(1), 0, 0, 0, BLOCK, 0, 0) == INVALID && deliver() == 0, "N47e a null callback");
    snprintf(line, sizeof(line), "[nand] NANDSeekAsync info=%08x handle=%u -> INVALID (null callback)", info(1),
             number);
    check(logged_since(mark, line), "N47f the null-callback line of a handle call has info= and handle=");
    mark = log_mark();
    check(create("/shared2/x") == ACCESS, "N47g a refused path call");
    check(logged_since(mark, "[nand] NANDPrivateCreate path=\"/shared2/x\" -> ACCESS ("),
          "N47h the line of a refused path call has path=");
    close_(1);
    close_(2);

    check(safe_open("t", 3, A_RW) == OK, "R13c a safe open for the oversize-buffer check");
    check(acall(F_SAFE_OPEN_ASYNC, str("t"), info(4), A_RW, BUFFER, mem1 + 1u, CALLBACK_FN, BLOCK) == INVALID,
          "N48j a safe-open buffer size larger than its region is INVALID");
    close_(3);
    nand_shutdown();
}

static void test_r13_safe(void) {
    start_root("r-r13s", "ZZZZ01", true);
    put_file(in_home("b1"), "one");
    put_file(in_home("b2"), "two");
    check(safe_open("b1", 0, A_RW) == OK && write_(0, "ONE") == 3, "R13d a write safe open of b1 on info 0");
    long mark = log_mark();
    check(safe_open("b1", 1, A_WRITE) == BUSY, "N42a a second write safe open of b1 on another info is BUSY");
    check(logged_since(mark, "-> BUSY ("), "N42b the BUSY refusal is reported");
    check(safe_open(nand_home("b1"), 1, A_RW) == BUSY, "N42c the same file by its absolute path is BUSY");
    check(safe_open("b1", 1, A_READ) == OK && close_(1) == OK, "N42d a read-only safe open of b1 is not a conflict");
    check(safe_close(0) == OK && strcmp(file_text(in_home("b1")), "ONE") == 0,
          "N42e the first handle commits normally after the refusals");
    check(safe_open("b2", 2, A_RW) == OK && write_(2, "TWO") == 3, "R13e a write safe open of b2 on info 2");
    check(safe_open(nand_home("b1"), 3, A_RW) == OK, "R13f a write safe open of b1 on info 3");
    check(safe_open("b1", 2, A_RW) == BUSY, "N42f a BUSY refusal on an info that holds another write safe open");
    check(exists(in_home(".thawmere-work.b2")) && safe_close(2) == OK && strcmp(file_text(in_home("b2")), "TWO") == 0,
          "N42g that info's handle and its working copy survive and commit");
    check(safe_open("b1", 3, A_RW) == OK && safe_close(3) == OK,
          "N42h a write safe open on the same info is no conflict");

    put_file(in_home("rg"), "orig");
    put_file(in_home(".thawmere-work.rg"), "stale-data");
    check(safe_open("rg", 4, A_RW) == OK && read_(4, BUFFER, 16) == 4 && memcmp(ram(BUFFER, 4), "orig", 4) == 0,
          "N43a a leftover regular file at the working-copy name is replaced by a fresh copy");
    check(safe_close(4) == OK && strcmp(file_text(in_home("rg")), "orig") == 0 && !exists(in_home(".thawmere-work.rg")),
          "N43b the replaced copy commits");
    put_file(in_home("lo"), "lo-data");
    if (mkdir(in_home(".thawmere-work.lo"), 0700) != 0)
        exit(2);
    mark = log_mark();
    check(safe_open("lo", 5, A_RW) == ACCESS, "N43c a leftover directory at the working-copy name gives ACCESS");
    check(logged_since(mark, "[nand] NANDSafeOpenAsync path=\"lo\" -> ACCESS ("), "N43d the refusal is reported");
    check(is_dir(in_home(".thawmere-work.lo")) && strcmp(file_text(in_home("lo")), "lo-data") == 0,
          "N43e the leftover entry and the original are left as they are");
    if (mkdir(in_home(".thawmere-work.nf"), 0700) != 0)
        exit(2);
    check(safe_open("nf", 5, A_RW) == NOEXISTS && is_dir(in_home(".thawmere-work.nf")),
          "N43f a missing original with a leftover directory is NOEXISTS");
    put_file(in_home("other"), "other-data");
    check(safe_open("other", 6, A_RW) == OK && write_(6, "CHANGED") == 7 && exists(in_home(".thawmere-work.other")),
          "R13g a write safe open of another file on info 6");
    check(safe_open("lo", 6, A_RW) == ACCESS, "N43g the same ACCESS on an info that held a write safe open");
    check(read_(6, BUFFER, 1) == INVALID && !exists(in_home(".thawmere-work.other")) &&
              strcmp(file_text(in_home("other")), "other-data") == 0,
          "N43h that handle was closed and its working copy discarded, the original unchanged");
    check(is_dir(in_home(".thawmere-work.lo")), "N43i the leftover entry is kept");
    nand_shutdown();
}

static void test_r13_usage(void) {
    start_root("r-r13u", "ZZZZ01", true);
    nand_set_space_query(fake_space);
    g_fake_error = EIO;
    memset(ram(OUT, 8), 0xEE, 8);
    long mark = log_mark();
    check(call(F_FREE_AREA, OUT, OUT + 4u, 0, 0, 0, 0, 0) == CORRUPT,
          "N46a nand_get_free_area with a failing space query gives the mapped result (EIO: CORRUPT)");
    check(rd32(OUT) == 0xEEEEEEEEu && rd32(OUT + 4u) == 0xEEEEEEEEu, "N46b its outputs are untouched");
    check(logged_since(mark, "[nand] nand_get_free_area -> CORRUPT (host error"),
          "N46c the failure is reported with no argument");
    check(acall(F_CHECK_ASYNC, 1, 1, OUT, CALLBACK_FN, BLOCK, 0, 0) == CORRUPT,
          "N46d NANDCheckAsync with a failing query gives the mapped result through the callback");
    check(rd32(OUT) == 0xEEEEEEEEu, "N46e *answer is untouched");
    g_fake_error = 0;
    nand_set_space_query(NULL);
    nand_shutdown();
}

/** Returns true when the log after mark has the report line for label with result text. */
static bool counted(long mark, const char* label, const char* result) {
    char line[96];
    snprintf(line, sizeof(line), "  %-26s %s\n", label, result);
    return logged_since(mark, line);
}

static void test_startup(void) {
    start_root("r-st1", "ZZZZ01", false);
    long mark = log_mark();
    check(nand_init_startup() == OK && nand_root_valid() && is_dir(g_home_host),
          "N38a the start-up export is a first init: it makes the home chain");
    check(create("a") == OK && open_("a", 0, A_RW) == OK && write_(0, "q") == 1,
          "N38b calls work after the start-up init alone");
    put_file(in_home(".thawmere-work.zz"), "x");
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK, "N38c a NANDInit after the export returns OK");
    check(exists(in_home(".thawmere-work.zz")) && seek(0, 0, 0) == 0 && read_(0, BUFFER, 1) == 1,
          "N38d a NANDInit after the export changes nothing");
    close_(0);
    nand_report();
    check(counted(mark, "init (start-up)", "OK 1") && counted(mark, "NANDInit", "OK 1"),
          "N38e the export is counted as init (start-up), the hook as NANDInit");

    start_root("r-st2", "ZZZZ01", true);
    mark = log_mark();
    put_file(in_home(".thawmere-work.yy"), "x");
    check(open_("a", 0, A_READ) == NOEXISTS && create("a") == OK && open_("a", 0, A_RW) == OK,
          "N39a state after a NANDInit");
    check(nand_init_startup() == OK && nand_root_valid() && exists(in_home(".thawmere-work.yy")) &&
              write_(0, "r") == 1 && close_(0) == OK,
          "N39b the export after a NANDInit returns OK and changes nothing");
    nand_report();
    check(counted(mark, "init (start-up)", "OK 1") && counted(mark, "NANDInit", "OK 1"),
          "N39c each is counted under its own label in either order");

    nand_shutdown();
    mark = log_mark();
    check(nand_init_startup() == OK && !nand_root_valid() && strcmp(nand_root_status(), "invalid (not set up)") == 0,
          "N40a the export before the root set-up gives an invalid root");
    check(logged_since(mark, "[nand] root: invalid (not set up)"), "N40b the first-init line says not set up");
    mkdir(host("r-st3"), 0700);
    setenv("THAWMERE_NAND", host("r-st3"), 1);
    nand_setup("ZZZZ01", false);
    hooks_init(&g_map);
    nand_hooks_init(&g_map);
    check(!nand_root_valid() && strcmp(nand_root_status(), "invalid (not set up)") == 0,
          "N40c a later root set-up leaves the initialised library invalid");
    check(create("a") == FATAL && call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK && create("a") == FATAL &&
              !exists(host("r-st3/title")),
          "N40d calls give FATAL_ERROR and nothing is made on the host");

    nand_shutdown();
    mkdir(host("r-st4"), 0700);
    setenv("THAWMERE_NAND", host("r-st4"), 1);
    nand_setup("ZZZZ01", false);
    hooks_init(&g_map);
    sc_hooks_init(&g_map);
    nand_hooks_init(&g_map);
    mark = log_mark();
    check(create("a") == FATAL, "N41a a call before the SCInit stand-in gives FATAL_ERROR");
    check(call(F_COUNT, 0, 0, 0, 0, 0, 0, 0) == 0, "N41b the SCInit stand-in returns 0");
    snprintf(g_home_host, sizeof(g_home_host), "%s%s", host("r-st4"), g_home);
    check(create("a") == OK && exists(in_home("a")), "N41c after the SCInit stand-in calls work");
    nand_report();
    check(counted(mark, "init (start-up)", "OK 1") && !logged_since(mark, "  NANDInit "),
          "N41d the stand-in's init is counted as init (start-up)");
    nand_shutdown();
}

/** Reads up to size bytes from a descriptor returned by the host accessor into text; returns the count or -1. */
static long read_fd(int fd, char* text, size_t size) {
    const ssize_t n = read(fd, text, size - 1u);
    if (n >= 0)
        text[n] = 0;
    return (long)n;
}

/** Returns true when the descriptor came back as a read-only, close-on-exec, blocking descriptor at position 0. */
static bool plain_read_fd(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    char byte = 'x';
    return fd >= 0 && (flags & O_ACCMODE) == O_RDONLY && !(flags & O_NONBLOCK) &&
           (fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0 && lseek(fd, 0, SEEK_CUR) == 0 && write(fd, &byte, 1) < 0 &&
           errno == EBADF;
}

/** Binds a Unix socket at the host path, leaving the socket file in place; returns false on failure. */
static bool make_socket(const char* path) {
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(address.sun_path))
        return false;
    memcpy(address.sun_path, path, strlen(path));
    const int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    const bool bound = sock >= 0 && bind(sock, (struct sockaddr*)&address, sizeof(address)) == 0;
    if (sock >= 0)
        close(sock);
    return bound;
}

static void test_host_read(void) {
    char text[64];
    start_root("r-hr1", "ZZZZ01", false);
    const char* root = host("r-hr1");
    mkdir(host("r-hr1/shared2"), 0700);
    mkdir(host("r-hr1/shared2/sys"), 0700);
    put_file(host("r-hr1/shared2/sys/CONF"), "abcdef");
    long mark = log_mark();
    int fd = nand_host_open_read("/shared2/sys/CONF");
    check(plain_read_fd(fd),
          "H7a the descriptor is read only, close-on-exec, blocking, at position 0 and a write fails");
    check(fd >= 0 && read_fd(fd, text, sizeof(text)) == 6 && strcmp(text, "abcdef") == 0,
          "H1a a file under /shared2 planted in the root is readable, bytes equal, before any init");
    if (fd >= 0)
        close(fd);
    check(!exists(host("r-hr1/title")), "H2a a host read before the first init creates no home chain");
    check(create("x") == FATAL, "H2b a host read leaves the library uninitialised");
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK && is_dir(g_home_host),
          "H2c the first init still makes the home chain");
    check(popen_("/shared2/sys/CONF", 0, A_READ) == NOEXISTS,
          "H1b NANDPrivateOpen of the same path still gives NOEXISTS: the read rule is unchanged");
    check(open_("/shared2/sys/CONF", 0, A_READ) == ACCESS, "H1c the public open of the same path still gives ACCESS");
    fd = nand_host_open_read("/shared2/sys/CONF");
    check(fd >= 0 && read_fd(fd, text, sizeof(text)) == 6, "H2d a host read after the first init works the same");
    if (fd >= 0)
        close(fd);
    put_file(in_home("own"), "mine");
    fd = nand_host_open_read(nand_home("own"));
    check(fd >= 0 && read_fd(fd, text, sizeof(text)) == 4 && strcmp(text, "mine") == 0,
          "H1d a file inside the home directory is readable too");
    if (fd >= 0)
        close(fd);

    check(nand_host_open_read("shared2/sys/CONF") == INVALID && nand_host_open_read("") == INVALID &&
              nand_host_open_read(NULL) == INVALID,
          "H4a a relative, empty or null path gives INVALID");
    check(nand_host_open_read("/aaaaaaaaaaa/bbbbbbbbbbb/ccccccccccc/ddddddddddd/eeeeeeeeeee/ab") == NOEXISTS,
          "H4b a path of 63 characters (64 bytes with the NUL) is accepted");
    check(nand_host_open_read("/aaaaaaaaaaa/bbbbbbbbbbb/ccccccccccc/ddddddddddd/eeeeeeeeeee/abc") == INVALID,
          "H4c a path of 64 characters (65 bytes with the NUL) gives INVALID");
    check(nand_host_open_read("/a/b/c/d/e/f/g/h/i") == MAXDEPTH, "H4d depth 9 gives MAXDEPTH");
    put_file(host("hr-outside"), "secret");
    check(nand_host_open_read("/../hr-outside") == INVALID && nand_host_open_read("/shared2/../x") == INVALID &&
              nand_host_open_read("/shared2/./sys/CONF") == INVALID && nand_host_open_read("//shared2") == INVALID &&
              nand_host_open_read("/shared2/") == INVALID,
          "H4e a .., ., empty or trailing-slash component gives INVALID");
    check(nand_host_open_read("/shared2/sys/CONF\x01") == INVALID &&
              nand_host_open_read("/shared2/s\xc3\xa9") == INVALID,
          "H4f a non-printable byte gives INVALID");
    check(nand_host_open_read("/shared2/abcdefghijklm") == INVALID, "H4g a 13-character component gives INVALID");
    check(nand_host_open_read("/shared2/abcdefghijkl") == NOEXISTS, "H4h a 12-character component is accepted");

    check(nand_host_open_read("/shared2/sys/none") == NOEXISTS && nand_host_open_read("/none/x") == NOEXISTS,
          "H5a a missing file or a missing middle component gives NOEXISTS");
    check(nand_host_open_read("/shared2/sys") == ACCESS && nand_host_open_read("/") == ACCESS,
          "H5b a directory at the final name, and the root itself, give ACCESS");
    if (symlink(host("hr-outside"), host("r-hr1/shared2/link")) != 0)
        exit(2);
    check(nand_host_open_read("/shared2/link") == ACCESS, "H5c a symbolic link at the final name gives ACCESS");
    if (mkfifo(host("r-hr1/shared2/fifo"), 0600) != 0)
        exit(2);
    alarm(20);
    check(nand_host_open_read("/shared2/fifo") == ACCESS, "H5d a FIFO at the final name gives ACCESS and returns");
    alarm(0);
    check(make_socket(host("r-hr1/shared2/sock")) && nand_host_open_read("/shared2/sock") == ACCESS,
          "H5f a Unix socket at the final name gives ACCESS");

    if (symlink(host("r-hr1/shared2"), host("r-hr1/dirlink")) != 0)
        exit(2);
    check(nand_host_open_read("/dirlink/sys/CONF") == ACCESS, "H6a a symbolic link at a middle component gives ACCESS");
    mkdir(host("elsewhere2"), 0700);
    put_file(host("elsewhere2/CONF"), "far");
    if (symlink(host("elsewhere2"), host("r-hr1/shared2/sys2")) != 0)
        exit(2);
    check(nand_host_open_read("/shared2/sys2/CONF") == ACCESS,
          "H6b a link to a directory outside the root is not followed");
    check(nand_host_open_read("/shared2/sys/CONF/more") == NOEXISTS,
          "H6c a regular file at a middle component gives NOEXISTS");

    fd = nand_host_open_read("/shared2/fifo2");
    check(fd == NOEXISTS, "H5e a name that does not exist gives NOEXISTS");
    check(logged_since(mark, "[nand] host read (system) path=\"/shared2/sys\" -> ACCESS (") &&
              logged_since(mark, "[nand] host read (system) path=\"/shared2/link\" -> ACCESS (") &&
              logged_since(mark, "[nand] host read (system) path=\"shared2/sys/CONF\" -> INVALID ("),
          "H9a a failure other than NOEXISTS prints one report line with the label, the NAND path and the result");
    check(!logged_since(mark, "host read (system) path=\"/shared2/sys/none\"") && !logged_since(mark, root) &&
              !logged_since(mark, g_base),
          "H9b NOEXISTS prints no line and no host path reaches the log");

    nand_shutdown();

    start_root("r-hr3", "ZZZZ01", true);
    put_file(host("r-hr3/CONF"), "k");
    fd = nand_host_open_read("/CONF");
    check(fd >= 0 && read_fd(fd, text, sizeof(text)) == 1, "H8a a host read works and its descriptor stays open");
    bool all_open = true;
    for (u32 i = 0; i < 16u; i++) {
        char name[16];
        snprintf(name, sizeof(name), "g%u", i);
        put_file(in_home(name), "q");
        all_open = all_open && open_(name, i, A_READ) == OK;
    }
    check(all_open, "H8b the host read took no game handle: sixteen game opens still succeed alongside it");
    check(open_("g0", 16, A_READ) == MAXFD, "H8c the seventeenth game open still gives MAXFD");
    int more = nand_host_open_read("/CONF");
    check(more >= 0 && more != fd, "H8d a host read still works with sixteen game handles open");
    if (more >= 0)
        close(more);
    if (fd >= 0)
        close(fd);
    for (u32 i = 0; i < 16u; i++)
        close_(i);
    check(open_("g0", 0, A_READ) == OK, "H8e closing the game handles frees them");
    close_(0);
    nand_shutdown();

    start_root("r-hr4", "ZZZZ01", false);
    put_file(host("r-hr4/CONF"), "k");
    mark = log_mark();
    int a = nand_host_open_read("/CONF");
    int b = nand_host_open_read("/CONF");
    int m1 = nand_host_open_read("/missing");
    int m2 = nand_host_open_read("/missing2");
    int m3 = nand_host_open_read("/missing3");
    int bad = nand_host_open_read("rel");
    int deep = nand_host_open_read("/a/b/c/d/e/f/g/h/i");
    int dir = nand_host_open_read("/");
    nand_report();
    check(a >= 0 && b >= 0 && m1 == NOEXISTS && m2 == NOEXISTS && m3 == NOEXISTS && bad == INVALID &&
              deep == MAXDEPTH && dir == ACCESS,
          "H9d prepare: two reads, three misses, a relative path, a path too deep and the root");
    check(counted(mark, "host read (system)", "OK 2, ACCESS 1, INVALID 1, NOEXISTS 3, MAXDEPTH 1"),
          "H9e the report counts the host reads under their own label with each result");
    check(!logged_since(mark, "  NANDOpen "), "H9f a host read is not counted as a game call");
    if (a >= 0)
        close(a);
    if (b >= 0)
        close(b);
    nand_shutdown();

    mark = log_mark();
    setenv("THAWMERE_NAND_LOG", "1", 1);
    start_root("r-hr5", "ZZZZ01", false);
    put_file(host("r-hr5/CONF"), "k");
    fd = nand_host_open_read("/CONF");
    check(logged_since(mark, "[nand] call host read (system)(path=\"/CONF\") -> 0 OK"),
          "H9g THAWMERE_NAND_LOG=1 adds one line per host read");
    if (fd >= 0)
        close(fd);
    unsetenv("THAWMERE_NAND_LOG");
    nand_shutdown();

    unsetenv("THAWMERE_NAND");
    nand_setup("ZZZZ01", false);
    mark = log_mark();
    check(nand_host_open_read("/CONF") == FATAL, "H3a an invalid root gives FATAL_ERROR");
    nand_report();
    check(counted(mark, "host read (system)", "FATAL_ERROR 1") &&
              logged_since(mark, "[nand] host read (system) path=\"/CONF\" -> FATAL_ERROR ("),
          "H3f a refused host read is counted and reported with its result");
    nand_shutdown();
    check(nand_host_open_read("/CONF") == FATAL, "H3b no root chosen yet gives FATAL_ERROR");
    mkdir(host("r-hr6"), 0700);
    put_file(host("r-hr6/title"), "x");
    put_file(host("r-hr6/CONF"), "k");
    start_root("r-hr6", "ZZZZ01", false);
    fd = nand_host_open_read("/CONF");
    check(fd >= 0, "H3c a valid root that the first init will invalidate still serves reads before it");
    if (fd >= 0)
        close(fd);
    check(call(F_INIT, 0, 0, 0, 0, 0, 0, 0) == OK && !nand_root_valid(),
          "H3d the first init finds no home chain possible");
    check(nand_host_open_read("/CONF") == FATAL, "H3e a root that became invalid at the first init gives FATAL_ERROR");
    nand_shutdown();
}

/** Ends the program with a failed check when a library call outlives its time limit. */
static void on_time_limit(int signal_number) {
    static const char text[] = "FAIL: S0 a call ran into its time limit\n";
    (void)signal_number;
    if (write(STDOUT_FILENO, text, sizeof(text) - 1u) < 0)
        _exit(3);
    _exit(1);
}

/**
 * Runs between the look at a final entry and its open: counts, and once puts the staged entry in its place, with mode
 * 0 if asked.
 */
static void open_hook(int dir_fd, const char* name) {
    g_hook_runs++;
    if (!g_staged)
        return;
    if (unlinkat(dir_fd, name, 0) != 0 || renameat(AT_FDCWD, g_staged, dir_fd, name) != 0 ||
        (g_no_permission && fchmodat(dir_fd, name, 0, 0) != 0))
        g_hook_failed = true;
    g_staged = NULL;
}

/** Makes a special entry at the host path; for HELD opens the FIFO at both ends and puts known bytes in it. */
static void make_special(const char* path, Special kind) {
    bool ok = false;
    if (kind == FIFO_ALONE || kind == FIFO_HELD)
        ok = mkfifo(path, 0600) == 0;
    else if (kind == SOCKET)
        ok = make_socket(path);
    else if (kind == DIRECTORY)
        ok = mkdir(path, 0700) == 0;
    else
        ok = symlink(host("special-target"), path) == 0;
    if (ok && kind == FIFO_HELD) {
        g_fifo = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        ok = g_fifo >= 0 && write(g_fifo, FIFO_BYTES, sizeof(FIFO_BYTES)) == (ssize_t)sizeof(FIFO_BYTES);
    }
    if (!ok) {
        printf("cannot make %s\n", path);
        exit(2);
    }
}

/** Returns true when the held FIFO, if any, still has exactly the known bytes, and closes it. */
static bool fifo_kept(void) {
    char bytes[sizeof(FIFO_BYTES) * 2u];
    if (g_fifo < 0)
        return true;
    const ssize_t n = read(g_fifo, bytes, sizeof(bytes));
    close(g_fifo);
    g_fifo = -1;
    return n == (ssize_t)sizeof(FIFO_BYTES) && memcmp(bytes, FIFO_BYTES, sizeof(FIFO_BYTES)) == 0;
}

/** Returns true when the host path is an entry of the kind. */
static bool is_special(const char* path, Special kind) {
    struct stat st;
    if (lstat(path, &st) != 0)
        return false;
    switch (kind) {
    case FIFO_ALONE:
    case FIFO_HELD:
        return S_ISFIFO(st.st_mode);
    case SOCKET:
        return S_ISSOCK(st.st_mode);
    case DIRECTORY:
        return S_ISDIR(st.st_mode);
    default:
        return S_ISLNK(st.st_mode);
    }
}

static s32 open_async(const char* path, u32 n, u32 access) {
    return acall(F_OPEN_ASYNC, str(path), info(n), access, CALLBACK_FN, BLOCK, 0, 0);
}

static const struct {
    const char* name;
    s32 (*open)(const char* path, u32 n, u32 access);
} g_openers[] = {{"NANDOpen", open_}, {"NANDOpenAsync", open_async}, {"NANDSafeOpenAsync", safe_open}};

#define OPENERS (sizeof(g_openers) / sizeof(g_openers[0]))

/** Records a failed check named by its ID, the entry kind, the call and the access. */
static void check_open(bool condition, const char* id, Special kind, u32 opener, u32 access) {
    static const char* const accesses[] = {"", "READ", "WRITE", "RW"};
    char what[160];
    snprintf(what, sizeof(what), "%s %s%s, %s for %s", id, g_special_names[kind], g_no_permission ? " of mode 0" : "",
             g_openers[opener].name, accesses[access]);
    check(condition, what);
}

/**
 * Exchanges a regular file for each kind of entry between the look and the open, for every open call; again with mode
 * 0, a link excepted.
 */
static void test_exchanged(void) {
    start_root("r-sp1", "ZZZZ01", true);
    nand_set_open_hook(open_hook);
    put_file(host("special-target"), "target");
    char path[1024];
    snprintf(path, sizeof(path), "%s", in_home("x"));
    for (u32 round = 0; round < 2u * SPECIAL_COUNT - 1u; round++) {
        const u32 kind = round % SPECIAL_COUNT;
        g_no_permission = round >= SPECIAL_COUNT;
        for (u32 opener = 0; opener < OPENERS; opener++) {
            for (u32 access = A_READ; access <= A_RW; access++) {
                put_file(path, "regular");
                make_special(host("staged"), (Special)kind);
                g_staged = host("staged");
                g_hook_runs = 0;
                g_hook_failed = false;
                const long mark = log_mark();
                const s32 result = g_openers[opener].open("x", 0, access);
                check_open(result == (kind == DIRECTORY ? INVALID : ACCESS), "S1a result of an exchanged entry",
                           (Special)kind, opener, access);
                check_open(g_hook_runs == 1u && !g_hook_failed && is_special(path, (Special)kind),
                           "S1b the exchange ran once and its entry is left in place", (Special)kind, opener, access);
                check_open(fifo_kept(), "S1c nothing read from or written to it", (Special)kind, opener, access);
                check_open(close_(0) == INVALID && !exists(in_home(".thawmere-work.x")),
                           "S1d no handle and no working copy", (Special)kind, opener, access);
                check_open(logged_since(mark, kind == DIRECTORY ? "-> INVALID (a directory)"
                                              : kind == SYMLINK ? "-> ACCESS (symbolic link in the path)"
                                                                : "-> ACCESS (not a file or directory on the host)"),
                           "S1e report line", (Special)kind, opener, access);
                if (remove(path) != 0)
                    exit(2);
            }
        }
    }
    g_no_permission = false;
    check(strcmp(file_text(host("special-target")), "target") == 0, "S1f the link's target is unchanged");
    nand_shutdown();
}

/** Makes the calls of the status, type, delete and create group on a special entry; true when all give ACCESS. */
static bool others_refused(const char* path) {
    u8 t = 0;
    bool ok = true;
    memset(ram(OUT, 8), 0xEE, 8);
    ok = ok && status(path) == ACCESS;
    ok = ok && acall(F_PRIVATE_STATUS_ASYNC, str(path), OUT, CALLBACK_FN, BLOCK, 0, 0, 0) == ACCESS;
    ok = ok && rd32(OUT) == 0xEEEEEEEEu && rd32(OUT + 4u) == 0xEEEEEEEEu;
    ok = ok && type(path, &t) == ACCESS && t == 0xFF;
    ok = ok && call(F_DELETE, str(path), 0, 0, 0, 0, 0, 0) == ACCESS && del(path) == ACCESS;
    ok = ok && acall(F_DELETE_ASYNC, str(path), CALLBACK_FN, BLOCK, 0, 0, 0, 0) == ACCESS;
    ok = ok && create(path) == ACCESS && mkdir_(path) == ACCESS;
    ok = ok && acall(F_CREATE_ASYNC, str(path), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0) == ACCESS;
    return ok && acall(F_CREATE_DIR_ASYNC, str(path), 0x30, 0, CALLBACK_FN, BLOCK, 0, 0) == ACCESS;
}

/** Calls on special entries that were there beforehand: final entry, working-copy name, middle component, contents. */
static void test_planted(void) {
    static const Special kinds[] = {FIFO_ALONE, FIFO_HELD, SOCKET};
    start_root("r-sp2", "ZZZZ01", true);
    nand_set_open_hook(open_hook);
    for (u32 k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
        const Special kind = kinds[k];
        make_special(in_home("s"), kind);
        for (u32 opener = 0; opener < OPENERS; opener++) {
            for (u32 access = A_READ; access <= A_RW; access++) {
                g_hook_runs = 0;
                const long mark = log_mark();
                check_open(g_openers[opener].open("s", 0, access) == ACCESS && close_(0) == INVALID,
                           "S2a a planted entry gives ACCESS", kind, opener, access);
                check_open(g_hook_runs == 0, "S2b a planted entry is not opened at all", kind, opener, access);
                check_open(logged_since(mark, " path=\"s\" -> ACCESS (not a file or directory on the host)"),
                           "S2c report line", kind, opener, access);
            }
        }
        check(others_refused("s"),
              "S3a status, type, delete, create and create dir on a planted entry give ACCESS, no output written");
        check(is_special(in_home("s"), kind) && fifo_kept(), "S3b the planted entry is left as it was");
        if (remove(in_home("s")) != 0)
            exit(2);
    }
    for (u32 k = 0; k < 2u; k++) {
        const Special kind = kinds[k];
        u8 t = 0xFF;
        put_file(in_home("w"), "original");
        make_special(in_home(".thawmere-work.w"), kind);
        check(safe_open("w", 0, A_WRITE) == ACCESS && safe_open("w", 0, A_RW) == ACCESS,
              "S4a a FIFO at a leftover working-copy name gives ACCESS");
        check(is_special(in_home(".thawmere-work.w"), kind) && fifo_kept() &&
                  strcmp(file_text(in_home("w")), "original") == 0,
              "S4b the FIFO and the original are left as they were");
        if (remove(in_home(".thawmere-work.w")) != 0)
            exit(2);

        make_special(in_home("m"), kind);
        for (u32 opener = 0; opener < OPENERS; opener++)
            for (u32 access = A_READ; access <= A_RW; access++)
                check_open(g_openers[opener].open("m/f", 0, access) == NOEXISTS, "S5a a middle component", kind, opener,
                           access);
        check(status("m/f") == NOEXISTS && type("m/f", &t) == NOEXISTS && t == 0 && create("m/f") == NOEXISTS &&
                  mkdir_("m/f") == NOEXISTS && del("m/f") == NOEXISTS,
              "S5b a FIFO as a middle component gives NOEXISTS to the other path calls");
        check(is_special(in_home("m"), kind) && fifo_kept(), "S5c the FIFO is left as it was");
        if (remove(in_home("m")) != 0)
            exit(2);

        check(mkdir_("d") == OK, "S6a prepare a directory");
        make_special(in_home("d/p"), kind);
        check(del("d") == OK && !exists(in_home("d")), "S6b deleting a directory that holds a FIFO removes both");
        check(fifo_kept(), "S6c the FIFO in it is not read or written");
    }
    nand_shutdown();
}

/** Returns the status flags of the one open descriptor of the host file, or -1 unless there is exactly one. */
static int flags_of(const char* path) {
    struct stat want;
    struct stat st;
    int flags = -1;
    if (stat(path, &want) != 0)
        return -1;
    for (int fd = 0; fd < 1024; fd++) {
        if (fstat(fd, &st) != 0 || st.st_dev != want.st_dev || st.st_ino != want.st_ino)
            continue;
        if (flags >= 0)
            return -1;
        flags = fcntl(fd, F_GETFL);
    }
    return flags;
}

/** Regular files: the kept descriptor is a blocking one that reads and writes, and a lease refuses the open. */
static void test_kept_descriptor(void) {
    static const int modes[] = {0, O_RDONLY, O_WRONLY, O_RDWR};
    start_root("r-sp3", "ZZZZ01", true);
    nand_set_open_hook(open_hook);
    for (u32 opener = 0; opener < OPENERS; opener++) {
        for (u32 access = A_READ; access <= A_RW; access++) {
            const bool working = g_openers[opener].open == safe_open && access != A_READ;
            char what[96];
            put_file(in_home("r"), "abcd");
            g_hook_runs = 0;
            const s32 result = g_openers[opener].open("r", 0, access);
            const int flags = flags_of(in_home(working ? ".thawmere-work.r" : "r"));
            snprintf(what, sizeof(what), "S7a %s access %u of a regular file: open, blocking, in its mode",
                     g_openers[opener].name, access);
            check(result == OK && g_hook_runs == 1u && flags >= 0 && !(flags & O_NONBLOCK) &&
                      (flags & O_ACCMODE) == (working ? O_RDWR : modes[access]),
                  what);
            snprintf(what, sizeof(what), "S7b %s access %u of a regular file reads and writes", g_openers[opener].name,
                     access);
            check(read_(0, BUFFER, 2) == (access == A_WRITE ? ACCESS : 2) &&
                      write_(0, "XY") == (access == A_READ ? ACCESS : 2) &&
                      (g_openers[opener].open == safe_open ? safe_close(0) : close_(0)) == OK &&
                      strcmp(file_text(in_home("r")), access == A_READ    ? "abcd"
                                                      : access == A_WRITE ? "XYcd"
                                                                          : "abXY") == 0,
                  what);
        }
    }

    signal(SIGIO, SIG_IGN);
    const int holder = open(in_home("r"), O_RDWR | O_CLOEXEC);
    if (holder < 0)
        exit(2);
    if (fcntl(holder, F_SETLEASE, F_WRLCK) != 0) {
        printf("no lease on this file system: S8 not tested\n");
    } else {
        const long mark = log_mark();
        check(open_("r", 0, A_READ) == UNKNOWN && logged_since(mark, "-> UNKNOWN (host error"),
              "S8a an open refused because of a lease gives the mapped host error and does not wait");
        fcntl(holder, F_SETLEASE, F_UNLCK);
        check(open_("r", 0, A_READ) == OK && close_(0) == OK, "S8b without the lease it opens");
    }
    close(holder);
    signal(SIGIO, SIG_DFL);
    nand_shutdown();
}

static void test_log(void) {
    long mark = log_mark();
    const char* roots[] = {"r-", "rel", "xdg/", "home/", "rootf", "rootl", "plainfile", "missing-dir"};
    bool clean = true;
    for (u32 i = 0; i < sizeof(roots) / sizeof(roots[0]); i++)
        clean = clean && !logged_since(0, host("%s", roots[i]));
    check(clean, "N36a without THAWMERE_NAND_LOG no host root path reaches the log");
    setenv("THAWMERE_NAND_LOG", "1", 1);
    start_root("r-log", "ZZZZ01", true);
    check(create("x") == OK && logged_since(mark, "[nand] call NANDPrivateCreate("),
          "N36b THAWMERE_NAND_LOG=1 adds one line per call");
    nand_report();
    check(counted(mark, "NANDPrivateCreate", "OK 1"), "N36c the report counts calls");
    start_root("r-log2", "ZZZZ01", false);
    check(nand_init_startup() == OK && logged_since(mark, "[nand] call init (start-up)() -> 0 OK"),
          "N38f THAWMERE_NAND_LOG=1 logs the start-up init under its label");
    unsetenv("THAWMERE_NAND_LOG");
    nand_shutdown();
}

#define STATE_AT_VERSION 16u
#define STATE_AT_VALUES 24u

/** Loads size bytes of a saved state and returns whether they were accepted. */
static bool state_loads(const uint8_t* data, size_t size) {
    StateIo io;
    state_io_load(&io, data, size);
    nand_state(&io);
    return state_ok(&io);
}

/** Saves the state into io and returns whether that worked. */
static bool state_saves(StateIo* io) {
    state_io_save(io);
    nand_state(io);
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

#define STATE_AT_PATH (STATE_AT_VALUES + 4u)
#define STATE_PATH_SIZE 64u

/** Creates path with perm and attr. */
static s32 create_with(const char* path, u32 perm, u32 attr) {
    return call(F_PRIVATE_CREATE, str(path), perm, attr, 0, 0, 0, 0);
}

/** Returns whether the status of path gives perm and attr. */
static bool status_is(const char* path, u8 perm, u8 attr) {
    return status(path) == OK && *ram(OUT + 6u, 1) == attr && *ram(OUT + 7u, 1) == perm;
}

static void test_state(void) {
    start_root("r-state", "ZZZZ01", true);
    check(create_with("one", 0x3C, 5) == OK && create_with("two", 0x34, 6) == OK, "two files are created");
    check(!nand_busy(), "nothing is open");
    check(open_("one", 0, A_READ) == OK && nand_busy(), "an open file is busy");
    check(close_(0) == OK && !nand_busy(), "and no longer after the close");
    StateIo saved;
    check(state_saves(&saved), "a state is saved");

    check(del("one") == OK && create_with("one", 0x30, 0) == OK && create_with("three", 0x3F, 7) == OK,
          "the run goes on after the state");
    check(state_loads(saved.data, saved.size), "the state is loaded");
    check(status_is("one", 0x3C, 5) && status_is("two", 0x34, 6), "the files have the bytes of the saved moment");
    check(status_is("three", 0x30, 0), "a file the state does not know has the default ones");
    start_root("r-state", "ZZZZ01", true);
    check(status_is("two", 0x30, 0), "a new run does not know them");
    check(state_loads(saved.data, saved.size) && status_is("two", 0x34, 6), "until the state is loaded");

    check_state_refusals(&saved);
    check(state_refused_with(&saved, STATE_AT_VALUES, 1), "a state with a bad count is refused");
    memset(saved.data + STATE_AT_PATH, 'x', STATE_PATH_SIZE);
    check(!state_loads(saved.data, saved.size), "a state with a path without an end is refused");
    state_io_free(&saved);
    nand_shutdown();
}

/** Runs every test with standard error captured in the log file; returns the exit code. */
static int run_tests(void) {
    fflush(stderr);
    const int saved_stderr = dup(2);
    const int log_fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (log_fd < 0 || dup2(log_fd, 2) < 0)
        return 2;
    close(log_fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_fail_stream(stdout);

    if (!cpu_init(&g_cpu))
        return 2;
    if (!g_cpu.exram) {
        g_cpu.exram = (u8*)calloc(1, BOOT_MEM2_SIZE);
        if (!g_cpu.exram)
            return 2;
        g_cpu.exram_size = BOOT_MEM2_SIZE;
        g_own_mem2 = true;
    }
    signal(SIGALRM, on_time_limit);
    events_set_runner(record_call);
    make_map(&g_map, -1);
    snprintf(g_home, sizeof(g_home), "/title/00010000/%02x%02x%02x%02x/data", 'Z', 'Z', 'Z', 'Z');
    unsetenv("THAWMERE_NAND_LOG");
    unsetenv("THAWMERE_PAD");
    unsetenv("XDG_DATA_HOME");
    setenv("HOME", g_base, 1);

    test_root_settings();
    test_invalid_root();
    test_init_order();
    test_paths();
    test_rules();
    test_files();
    test_safe();
    test_usage();
    test_misc();
    test_r13_transfer();
    test_r13_safe();
    test_r13_usage();
    test_startup();
    test_log();
    test_host_read();
    test_exchanged();
    test_planted();
    test_kept_descriptor();
    test_state();

    fflush(stderr);
    dup2(saved_stderr, 2);
    close(saved_stderr);
    free(g_map.entries);
    if (g_own_mem2) {
        free(g_cpu.exram);
        g_cpu.exram = NULL;
        g_cpu.exram_size = 0;
    }
    cpu_free(&g_cpu);
    return test_finish("nand test: passed");
}

/** Copies the captured standard error to standard output. */
static void print_log(void) {
    char line[512];
    FILE* f = fopen(g_log_path, "rb");
    if (!f)
        return;
    puts("stderr of the run:");
    while (fgets(line, sizeof(line), f))
        fputs(line, stdout);
    fclose(f);
}

/** Runs the tests in a child process and removes the temporary directory however the child ends. */
int main(void) {
    snprintf(g_base, sizeof(g_base), "/tmp/thawmere-nand-test-XXXXXX");
    if (!mkdtemp(g_base)) {
        perror("mkdtemp");
        return 2;
    }
    snprintf(g_log_path, sizeof(g_log_path), "%s/stderr.log", g_base);
    int state = 0;
    int code = 2;
    const pid_t child = fork();
    if (child == 0)
        exit(run_tests());
    if (child > 0 && waitpid(child, &state, 0) == child)
        code = WIFEXITED(state) ? WEXITSTATUS(state) : 128 + WTERMSIG(state);
    if (code != 0)
        print_log();
    char command[256];
    snprintf(command, sizeof(command), "chmod -R u+rwX '%s' && rm -rf '%s'", g_base, g_base);
    if (system(command) != 0) {
        printf("could not remove %s\n", g_base);
        code = code ? code : 2;
    }
    return code;
}
