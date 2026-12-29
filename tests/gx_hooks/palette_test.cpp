// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_hooks.h"

extern "C" {
#include "gx_aurora.h"
#include "hooks.h"
}
#include "test_sym.h"
#include "test_util.h"

#include "gx/fifo.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <unistd.h>

void gx_aurora_display_copied(void) {}

bool gx_aurora_capturing(void) {
    return false;
}

namespace {

constexpr u32 kCaller = 0x80100800u;
constexpr u32 kStack = 0x80300000u;
constexpr u32 kTexObj = 0x80210000u;
constexpr u32 kPalette = 0x80220000u;
constexpr u32 kLightObj = 0x80230000u;
constexpr u32 kTexels = 0x00240000u;
constexpr u32 kSmallData = 0x80250000u;
constexpr u32 kImage0Offset = 0x1b5u;
constexpr u32 kImage3Offset = 0x113u;
constexpr u32 kFormatOffset = 0x14fu;
constexpr u32 kTlutOffset = 0x179u;
constexpr u32 kFlagsOffset = 0x13bu;
constexpr u32 kRegisterOffset = 0x1ebu;
constexpr u32 kImageBytes = 30u;
constexpr u32 kC8 = 9u;
constexpr u32 kI8 = 1u;

const char* const kNames[] = {"GXInit",
                              "GXBegin",
                              "GXCallDisplayList",
                              "GXLoadTexObj",
                              "GXLoadTlut",
                              "GXLoadLightObjImm",
                              "GXAbortFrame",
                              "GXSetDrawSync",
                              "GXSetCPUFifo",
                              "GXSetGPFifo",
                              "GXSaveCPUFifo",
                              "GXGetGPStatus",
                              "GXEnableBreakPt",
                              "GXDisableBreakPt",
                              "GXReadDrawSync",
                              "GXDrawDone",
                              "gx_break_callback",
                              "gx_draw_sync_callback",
                              "gx_draw_done_callback"};

const char kLayout[] = "gx_lib_lo = 0x80271000\ngx_lib_hi = 0x80271300\nstate_pointer_r2 = -0x7c3\n"
                       "z_offset_word = 0x1d3\nz_scale_word = 0x2e7\ntexobj_mode0 = 0x163\ntexobj_mode1 = 0x127\n"
                       "texobj_image0 = 0x1b5\ntexobj_image3 = 0x113\ntexobj_format = 0x14f\ntexobj_tlut = 0x179\n"
                       "texobj_flags = 0x13b\nlight_color = 0x2a5\nlight_params = 0x1c9\ndirty_state = 0x3c5\n"
                       "fifo_object_size = 0x3c\nfifo_base = 0x34\nfifo_size = 0x1c\nfifo_read = 0x10\n"
                       "fifo_write = 0x08\nfifo_count = 0x2c\n"
                       "byname_replace = GXBegin, GXCallDisplayList, GXLoadTexObj, GXLoadLightObjImm\n";

CPUState g_cpu;
SymMap g_map;
std::string g_map_path;
std::string g_layout_path;
std::string g_capture_path;
u32 g_metadata_bytes;
u32 g_sent;
u32 g_unrecorded;
u32 g_mode_runs;

/** Runs action with the stream fd sent to a scratch file; returns the lines written that contain text. */
template <typename Action> std::vector<std::string> lines_with(FILE* stream, const char* text, Action action) {
    std::fflush(stream);
    const int fd = fileno(stream);
    const int saved = dup(fd);
    FILE* scratch = std::fopen(g_capture_path.c_str(), "w");
    if (saved < 0 || !scratch)
        std::abort();
    dup2(fileno(scratch), fd);
    action();
    std::fflush(stream);
    dup2(saved, fd);
    close(saved);
    std::fclose(scratch);
    std::vector<std::string> found;
    std::ifstream in(g_capture_path);
    for (std::string line; std::getline(in, line);)
        if (line.find(text) != std::string::npos)
            found.push_back(line);
    return found;
}

/** Returns the synthetic address of a name. */
u32 address_of(const char* name) {
    return sym_map_address_of(&g_map, name);
}

/** Runs the hook of name with r3 and r4 set; returns whether the game's function is replaced. */
bool enter_function(const char* name, u32 a0, u32 a1) {
    g_cpu.lr = kCaller;
    g_cpu.pc = address_of(name);
    g_cpu.gpr[1] = kStack;
    g_cpu.gpr[3] = a0;
    g_cpu.gpr[4] = a1;
    return hooks_dispatch(&g_cpu, address_of(name));
}

/** Returns from a function the hook let run, its argument registers overwritten. */
void leave_function() {
    g_cpu.gpr[3] = 0xAAAAAAAAu;
    g_cpu.gpr[4] = 0xBBBBBBBBu;
    g_cpu.pc = g_cpu.lr;
    if (g_cpu.pc == HOOKS_RETURN_TRAP)
        check(hooks_return(&g_cpu), "a trapped return is taken");
    check(g_cpu.pc == kCaller, "the function returns to its caller");
}

/** Loads the palette object under name as the game's function would, which leaves value in the register word. */
void load_palette(u32 object, u32 name, u32 value) {
    mem_write32(&g_cpu, object + kRegisterOffset, 0x00FFFFFFu);
    check(!enter_function("GXLoadTlut", object, name), "GXLoadTlut stays the game's own function");
    mem_write32(&g_cpu, object + kRegisterOffset, value);
    leave_function();
    mem_write32(&g_cpu, object + kRegisterOffset, 0x00EEEEEEu);
}

/** Loads a texture into map and returns the bytes Aurora got; a colour-index one names a palette. */
std::vector<u8> load_texture(u32 map, bool indexed, u32 palette) {
    mem_write32(&g_cpu, kTexObj + kImage0Offset, (indexed ? kC8 : kI8) << 20 | 7u << 10 | 7u);
    mem_write32(&g_cpu, kTexObj + kImage3Offset, kTexels >> 5);
    mem_write32(&g_cpu, kTexObj + kFormatOffset, indexed ? kC8 : kI8);
    mem_write32(&g_cpu, kTexObj + kTlutOffset, palette);
    mem_write8(&g_cpu, kTexObj + kFlagsOffset, indexed ? 0u : 2u);
    aurora::gx::fifo::clear_buffer();
    const bool replaced = enter_function("GXLoadTexObj", kTexObj, map);
    const u8* data = aurora::gx::fifo::get_buffer_data();
    std::vector<u8> bytes(data, data + aurora::gx::fifo::get_buffer_size());
    check(replaced == gx_byname_active(), "only the by-name mode replaces the function");
    if (!replaced)
        leave_function();
    return bytes;
}

/** Returns whether the five bytes at offset are a BP write of value to reg. */
bool bp_write_at(const std::vector<u8>& bytes, size_t offset, u32 reg, u32 value) {
    const u8 want[5] = {0x61, static_cast<u8>(reg), static_cast<u8>(value >> 16), static_cast<u8>(value >> 8),
                        static_cast<u8>(value)};
    return offset + sizeof want <= bytes.size() && std::memcmp(bytes.data() + offset, want, sizeof want) == 0;
}

/** Checks that a load into map under palette sent value to reg, once and after Aurora's registers. */
void expect_recorded(u32 map, u32 palette, u32 reg, u32 value, const char* what) {
    g_sent++;
    const std::vector<u8> bytes = load_texture(map, true, palette);
    check(bytes.size() == kImageBytes + g_metadata_bytes + 5u, "one palette register is sent");
    check(bytes.size() > kImageBytes && bytes[kImageBytes] != 0x61, "Aurora's own palette register is not sent");
    check(bytes.size() >= 5u && bp_write_at(bytes, bytes.size() - 5u, reg, value), what);
}

/** Checks that a load into map under palette sent only Aurora's own register reg, which carries the name. */
void expect_unrecorded(u32 map, u32 palette, u32 reg, const char* what) {
    g_unrecorded++;
    const std::vector<u8> bytes = load_texture(map, true, palette);
    check(bytes.size() == kImageBytes + 5u + g_metadata_bytes, "one palette register is sent");
    check(bp_write_at(bytes, kImageBytes, reg, palette & 0x3FFu), what);
}

/** Runs the game's GXInit under its hook. */
void run_init() {
    check(!enter_function("GXInit", 0, 0), "GXInit stays the game's own function");
    leave_function();
}

/** Writes the layout with extra lines appended. */
void write_layout(const std::string& extra) {
    std::ofstream(g_layout_path) << kLayout << extra;
}

/** Starts a mode on a fresh hook table: by name next to a window, else shadow or, with check_mode, the check. */
void start(bool byname, bool check_mode) {
    hooks_init(&g_map);
    setenv("ALCHEMILLA_GX_BYNAME", check_mode ? "1" : "0", 1);
    const bool started = byname ? gx_byname_init(&g_cpu, &g_map, g_map_path.c_str(), g_layout_path.c_str())
                                : gx_shadow_init(&g_cpu, &g_map, g_map_path.c_str(), g_layout_path.c_str());
    check(started, "the mode starts");
    run_init();
    g_metadata_bytes = static_cast<u32>(load_texture(0, false, 0).size()) - kImageBytes;
    check(g_metadata_bytes > 5u && g_metadata_bytes < 100u, "a direct-colour texture sends no palette register");
}

/** The palette cases that hold in every mode. */
void test_records() {
    expect_unrecorded(2, 5, 0x9A, "without a record Aurora's register is sent");
    load_palette(kPalette, 5, 0x98000923u);
    load_palette(kPalette + 0x1000u, 6, 0x00000456u);
    expect_recorded(0, 5, 0x98, 0x000923u, "the record's low 24 bits reach map 0");
    expect_recorded(3, 6, 0x9B, 0x000456u, "a second name has its own record, map 3");
    expect_recorded(4, 5, 0xB8, 0x000923u, "map 4 uses the second register range");
    expect_recorded(7, 6, 0xBB, 0x000456u, "map 7 uses the second register range");
    expect_unrecorded(5, 7, 0xB9, "a name without a record gets Aurora's register");
    load_palette(kPalette + 0x2000u, 5, 0x00000B21u);
    expect_recorded(1, 5, 0x99, 0x000B21u, "a later load under the same name replaces the record");
    expect_recorded(6, 6, 0xBA, 0x000456u, "the other name keeps its record");
    load_palette(kPalette, 0xFFFFFFFFu, 0x00ABCDEFu);
    load_palette(kPalette, 0x80000005u, 0x00000111u);
    expect_recorded(0, 0xFFFFFFFFu, 0x98, 0xABCDEFu, "names are 32 bits wide");
    expect_recorded(0, 5, 0x98, 0x000B21u, "names differing in high bits are different");

    check(!enter_function("GXLoadTlut", kPalette, 8), "the game's function runs");
    expect_unrecorded(0, 8, 0x98, "nothing is recorded before the function returns");
    hooks_drop_returns(0);

    run_init();
    expect_unrecorded(0, 5, 0x98, "GXInit drops the records");
    load_palette(kPalette, 5, 0x00000321u);
    expect_recorded(0, 5, 0x98, 0x000321u, "palettes are recorded again after GXInit");
}

/** Checks that map ids past the last map send nothing; twelve loads a mode, of which eight in all are printed. */
void test_refused_maps() {
    const auto printed = lines_with(stdout, "which does not exist; not sent", [] {
        for (u32 i = 0; i < 6; i++) {
            check(load_texture(8, true, 5).empty(), "map 8 is refused with nothing sent");
            check(load_texture(0xFF, false, 0).empty(), "map 0xFF is refused with nothing sent");
        }
    });
    check(printed.size() == (g_mode_runs == 0 ? 8u : 0u), "the first eight refused loads are printed");
}

/**
 * Checks that a palette load whose return address is the trap already drops the record of its name; ten a mode, of
 * which eight in all are printed, with no cause.
 */
void test_untrapped_returns() {
    load_palette(kPalette, 5, 0x00000321u);
    load_palette(kPalette, 6, 0x00000654u);
    const auto printed = lines_with(stderr, "GXLoadTlut could not be trapped; palette 5 not recorded", [] {
        for (u32 i = 0; i < 10; i++) {
            g_cpu.lr = HOOKS_RETURN_TRAP;
            g_cpu.gpr[1] = kStack;
            g_cpu.gpr[3] = kPalette;
            g_cpu.gpr[4] = 5;
            check(!hooks_dispatch(&g_cpu, address_of("GXLoadTlut")), "the game's function still runs");
            check(g_cpu.lr == HOOKS_RETURN_TRAP, "the return address is left alone");
        }
    });
    check(printed.size() == (g_mode_runs == 0 ? 8u : 0u), "the first eight untrapped returns are printed");
    expect_unrecorded(0, 5, 0x98, "an untrapped return drops the record of its name");
    expect_recorded(0, 6, 0x98, 0x000654u, "the records of other names stay");
}

/** Checks the counts of the run report against the loads made so far, in every mode. */
void test_report() {
    g_mode_runs++;
    const std::string counts = std::to_string(g_sent) + " sent from recorded palettes, " +
                               std::to_string(g_unrecorded) + " colour-index loads without one, " +
                               std::to_string(10 * g_mode_runs) + " palette loads whose return could not be trapped, " +
                               std::to_string(12 * g_mode_runs) + " texture loads into a map that does not exist";
    check(lines_with(stdout, counts.c_str(), gx_shadow_report).size() == 1, "one report line has the palette counts");
}

/** Runs every case of one started mode. */
void test_mode() {
    test_records();
    test_refused_maps();
    test_untrapped_returns();
    test_report();
}

/** Checks that each light id goes to the light registers it names. */
void test_lights() {
    for (u32 n = 0; n < 8; n++) {
        aurora::gx::fifo::clear_buffer();
        enter_function("GXLoadLightObjImm", kLightObj, 1u << n);
        const u8* data = aurora::gx::fifo::get_buffer_data();
        const u8 want[5] = {0x10, 0x00, 0x0F, 0x06, static_cast<u8>(n << 4)};
        check(aurora::gx::fifo::get_buffer_size() >= 5u && std::memcmp(data, want, sizeof want) == 0,
              "a light goes to the registers its id names");
    }
}

/** Starts the by-name mode without the palette key: no record, one line on stderr. */
void test_without_key() {
    write_layout("tlut_callback_word = 0x123\ntlut_regions = 0x84\n");
    const auto named = lines_with(stderr, "tlutobj_register", [] { start(true, false); });
    check(named.size() == 1, "one line says that the key is missing");
    load_palette(kPalette, 5, 0x00000923u);
    expect_unrecorded(0, 5, 0x98, "without the layout key nothing is recorded");
}

} // namespace

int main() {
    if (!cpu_init(&g_cpu))
        return 2;
    std::string directory = (std::filesystem::temp_directory_path() / "gx_palette_test.XXXXXX").string();
    if (!mkdtemp(directory.data()))
        return 2;
    g_map_path = directory + "/map";
    g_layout_path = directory + "/layout";
    g_capture_path = directory + "/capture";
    g_cpu.gpr[2] = kSmallData;
    g_map.capacity = static_cast<u32>(std::size(kNames));
    g_map.entries = static_cast<SymMapEntry*>(std::calloc(g_map.capacity, sizeof(SymMapEntry)));
    std::ofstream verified(g_map_path);
    for (const char* name : kNames) {
        const u32 address = 0x80100000u + 0x10u * g_map.count;
        test_sym_add(&g_map, address, 0x10, name);
        verified << std::hex << address << " 10 " << name << "\n";
    }
    verified.close();
    write_layout("tlutobj_register = 0x1eb\n");
    aurora::gx::fifo::init();

    start(false, false);
    const auto missing = lines_with(stdout, "no palette recorded under name 77;",
                                    [] { expect_unrecorded(0, 77, 0x98, "a missing record sends Aurora's register"); });
    check(missing.size() == 1, "a load without a record is printed with its palette name");
    test_mode();
    load_palette(kPalette, 5, 0x00000321u);
    start(false, true);
    check(!gx_byname_active(), "the check mode is not the by-name mode");
    test_mode();
    load_palette(kPalette, 5, 0x00000321u);
    start(true, false);
    check(gx_byname_active(), "the by-name mode is on");
    test_mode();
    test_lights();
    test_without_key();

    std::filesystem::remove_all(directory);
    std::free(g_map.entries);
    cpu_free(&g_cpu);
    return test_finish("gx palette tests passed");
}
