// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from native/gx_aurora.cpp of an earlier project by the same author (GPL-3.0-or-later),
// with the game-specific constants moved to a private layout file and the hook table limited to names in the verified
// map. Holds the shadow comparison, the by-name mode, its check and the palette records.
#include "gx_hooks.h"

#include "gx_copies.hpp"
#include "gx_layout.hpp"
#include "gx_shadow.hpp"

extern "C" {
#include "gx.h"
#include "gx_aurora.h"
#include "gx_sync.h"
#include "gxfifo.h"
#include "hooks.h"
#include "timers.h"
}

#include <dolphin/gx.h>

#include "gfx/texture.hpp"
#include "gx/fifo.hpp"
#include "gx/recomp.hpp"

#include <xxhash.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <cerrno>
#include <iterator>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

constexpr float kZMax = 16777215.0f;
/** Marks the identity of a texture that refuses a blank replacement, so that it is not cached as one that takes it. */
constexpr u32 kRefusesBlank = 0x80000000u;

enum class Mode { Shadow, Check, ByName };

Mode g_mode = Mode::Shadow;
gx_layout::Layout g_layout;
std::unordered_map<const char*, bool> g_replace_cache;
u32 g_replaced_depth;
u64 g_trap_failures;
u64 g_inner_replaced;
CPUState* g_cpu;
const char* g_call = "(boot)";
bool g_call_compare;
bool g_in_begin;
bool g_in_init;
u64 g_draws;
u64 g_frame;
u64 g_dump_at;
u32 g_dump_left;
u32 g_dump_count = 60;
u32 g_enter_args[4];
u32 g_hooked;
std::set<std::string> g_hooked_names;
u32 g_table_size;
const SymMap* g_map;

bool g_vtx_open;
u32 g_vtx_left;
u8 g_begin_fmt;
u16 g_begin_count;
u32 g_begin_bytes;
u64 g_begin_closed;
u64 g_begin_empty;
u64 g_begin_short;
u64 g_begin_size_checked;
u64 g_begin_size_mismatch;
u64 g_begin_auto;
bool g_begin_check_pending;
u64 g_begin_decoded;
u64 g_begin_api_differs;
u64 g_begin_decode_stalled;
gx_shadow::RegFile g_sent_file;
size_t g_sent_cursor;
u64 g_sent_unknown;
u64 g_sent_truncated;
bool g_sent_held;
u64 g_sent_holds;

u64 g_trip_hits;
u64 g_tex_invalidations;

u32 g_proj_out;
u32 g_proj_expect[7];
u64 g_proj_checked;
u64 g_proj_mismatch;

std::unordered_map<u32, const char*> g_replaced_starts;
bool g_store_origin_byname;
std::map<std::string, u64> g_stores_in_replaced;
u64 g_stores_checked;

std::vector<u8> g_game;
std::vector<std::pair<size_t, u32>> g_game_stores;
u64 g_vtxfmt_library;
u64 g_vtxfmt_outside;
u64 g_vtxfmt_lists;
std::set<u32> g_vtxfmt_outside_pcs;
gx_shadow::RegFile g_game_file;
gx_shadow::RegFile g_aurora_file;
gx_shadow::Comparator g_cmp;
u64 g_draw_header_mismatch;
u64 g_unknown_game;
u64 g_unknown_aurora;
u64 g_truncated_game;
u64 g_truncated_aurora;
u64 g_after_draw_bytes;
u64 g_after_draw_copies_unchecked;
std::unordered_map<const char*, u64> g_calls;
std::unordered_map<const char*, u64> g_pipe_bytes;
std::vector<std::string> g_refused;
std::vector<std::string> g_clashes;
std::vector<std::string> g_missing;
std::vector<std::string> g_omitted;

struct TexKey {
    u32 phys, image0, format, size;
    bool operator<(const TexKey& o) const {
        return std::tie(phys, image0, format, size) < std::tie(o.phys, o.image0, o.format, o.size);
    }
};
struct TexVersion {
    u64 frame = ~0ull;
    u64 invalidation = 0;
    u32 version = 0;
    u64 sample = 0;
};
std::map<TexKey, u32> g_tex_ids;
std::map<u32, TexVersion> g_tex_versions;
gx_copies::Tracker g_copies;
gx_copies::Textures g_textures;
u64 g_display_copies;
u64 g_copies_placed;
u64 g_copies_dropped;
u64 g_copies_composed;
u64 g_copies_restrided;
u64 g_tex_loads;
u64 g_tex_hashes;
u64 g_tex_rechecks;
u64 g_tex_rewrites;
u64 g_list_skipped;
u64 g_tex_unresolved;
u64 g_tlut_sent;
u64 g_tlut_unresolved;
u64 g_tlut_untrapped;
u64 g_tex_bad_maps;
std::unordered_map<u32, u32> g_palettes;

u32 g_copy_src_width;
u32 g_copy_src_height;
bool g_copy_src_valid;
u32 g_copy_format;
bool g_copy_box;
bool g_copy_dst_valid;
u32 g_copy_dst_width;
u64 g_copy_resized;
u64 g_copy_width_differs;

float g_vp[6];
bool g_vp_valid;
float g_zscale;
float g_zoffset;
bool g_z_valid;

alignas(32) u8 g_aurora_fifo[64 * 1024];

/** Returns the cached virtual address of a guest virtual or physical address. */
u32 to_virtual(u32 addr) {
    return (addr & 0x80000000u) ? addr : (addr | 0x80000000u);
}

/** Returns the physical address of a guest virtual or physical address. */
u32 to_physical(u32 addr) {
    return addr & 0x3FFFFFFFu;
}

/** Returns host memory for size bytes at a guest address, or nullptr. */
u8* host_at(u32 addr, u32 size) {
    return get_ram_ptr(g_cpu, to_virtual(addr), size ? size : 1u, nullptr);
}

/** Returns the number of bytes from a guest address to the end of its memory region, 0 outside RAM. */
u32 avail_at(u32 addr) {
    const u32 phys = to_physical(addr);
    if (phys < g_cpu->ram_size)
        return g_cpu->ram_size - phys;
    if (g_cpu->exram && phys >= 0x10000000u && phys - 0x10000000u < g_cpu->exram_size)
        return g_cpu->exram_size - (phys - 0x10000000u);
    return 0;
}

/** Converts a host pointer into guest memory to a physical address, or 0xFFFFFFFF. */
u32 host_to_phys(const void* host) {
    const u8* p = static_cast<const u8*>(host);
    if (p >= g_cpu->ram && p < g_cpu->ram + g_cpu->ram_size)
        return static_cast<u32>(p - g_cpu->ram);
    if (g_cpu->exram && p >= g_cpu->exram && p < g_cpu->exram + g_cpu->exram_size)
        return 0x10000000u + static_cast<u32>(p - g_cpu->exram);
    return 0xFFFFFFFFu;
}

/** Resolves a physical range of guest memory for the shadow parser. */
const u8* shadow_resolve(u32 phys, u32 size) {
    if (avail_at(phys) < size)
        return nullptr;
    return host_at(phys, size);
}

/** Reads integer argument n, taking arguments past the eighth from the caller's stack. */
u32 arg(CPUState* c, u32 n) {
    return n < 8 ? c->gpr[3 + n] : mem_read32(c, c->gpr[1] + 8 + 4 * (n - 8));
}

/** Reads floating-point argument n. */
float farg(CPUState* c, u32 n) {
    return static_cast<float>(c->fpr[1 + n]);
}

/** Reads a big-endian float from guest memory, flushing denormals to zero. */
float read_f32(u32 addr) {
    u32 bits = mem_read32(g_cpu, addr);
    if ((bits & 0x7F800000u) == 0)
        bits &= 0x80000000u;
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

/** Reads count big-endian floats from guest memory. */
void read_floats(u32 addr, float* out, u32 count) {
    for (u32 i = 0; i < count; i++)
        out[i] = read_f32(addr + 4 * i);
}

/** Reads a GXColor passed by reference. */
GXColor read_color(u32 addr) {
    const u32 v = mem_read32(g_cpu, addr);
    return GXColor{static_cast<u8>(v >> 24), static_cast<u8>(v >> 16), static_cast<u8>(v >> 8), static_cast<u8>(v)};
}

/** Ends an open Aurora GXBegin; one whose vertex bytes have not all arrived is counted as short. */
void close_begin() {
    if (g_in_begin) {
        if (g_vtx_open)
            g_begin_short++;
        GXEnd();
        g_in_begin = false;
        g_vtx_open = false;
    }
}

/** Returns the byte size of one direct component of a vertex attribute type. */
u32 component_size(GXCompType type) {
    switch (type) {
    case GX_U8:
    case GX_S8:
        return 1;
    case GX_U16:
    case GX_S16:
        return 2;
    case GX_F32:
        return 4;
    default:
        return 0;
    }
}

/** Returns the byte size of one direct colour of a vertex colour format. */
u32 color_size(GXCompType type) {
    switch (static_cast<u32>(type)) {
    case GX_RGB565:
    case GX_RGBA4:
        return 2;
    case GX_RGB8:
    case GX_RGBA6:
        return 3;
    case GX_RGBX8:
    case GX_RGBA8:
        return 4;
    default:
        return 0;
    }
}

/**
 * Returns the byte size of one vertex of format fmt from Aurora's vertex descriptor and attribute formats: one byte per
 * matrix index, one or two per indexed attribute (three or six for an indexed normal-binormal-tangent triple), and the
 * component bytes of each direct attribute.
 */
u32 vertex_size(u32 fmt) {
    if (fmt >= GX_MAX_VTXFMT)
        return 0;
    const GXVtxFmt vf = static_cast<GXVtxFmt>(fmt);
    u32 size = 0;
    for (u32 a = GX_VA_PNMTXIDX; a <= GX_VA_TEX7; a++) {
        const GXAttr attr = static_cast<GXAttr>(a);
        GXAttrType type = GX_NONE;
        GXGetVtxDesc(attr, &type);
        if (attr == GX_VA_NRM && type == GX_NONE)
            GXGetVtxDesc(GX_VA_NBT, &type);
        if (type == GX_NONE)
            continue;
        if (a <= GX_VA_TEX7MTXIDX) {
            size += 1;
            continue;
        }
        GXCompCnt cnt = GX_POS_XYZ;
        GXCompType comp = GX_F32;
        u8 shift = 0;
        GXGetVtxAttrFmt(vf, attr, &cnt, &comp, &shift);
        const bool triple = attr == GX_VA_NRM && cnt == GX_NRM_NBT3;
        if (type == GX_INDEX8) {
            size += triple ? 3 : 1;
        } else if (type == GX_INDEX16) {
            size += triple ? 6 : 2;
        } else if (attr == GX_VA_POS) {
            size += (cnt == GX_POS_XY ? 2 : 3) * component_size(comp);
        } else if (attr == GX_VA_NRM) {
            size += (cnt == GX_NRM_XYZ ? 3 : 9) * component_size(comp);
        } else if (attr == GX_VA_CLR0 || attr == GX_VA_CLR1) {
            size += color_size(comp);
        } else {
            size += (cnt == GX_TEX_S ? 1 : 2) * component_size(comp);
        }
    }
    return size;
}

u32 decoded_vertex_size(u32 fmt, bool* known);

/**
 * Starts the vertex count of a replaced GXBegin: Aurora's GXEnd follows the last of count vertices of format fmt, sized
 * from the CP vertex registers decoded from the bytes sent to Aurora, or from Aurora's API state when that decode is
 * stalled. With no vertex bytes to wait for, GXEnd follows at once. A count of 65535 is GX_AUTO to Aurora, which then
 * sends a sized draw whose byte length GXEnd fills in; closed after 65535 vertices, it carries the same count.
 */
void open_vertices(u32 fmt, u16 count) {
    g_begin_fmt = static_cast<u8>(fmt);
    g_begin_count = count;
    const u32 api = vertex_size(fmt);
    bool known = false;
    const u32 decoded = decoded_vertex_size(fmt, &known);
    u32 size = api;
    if (known) {
        g_begin_decoded++;
        size = decoded;
        if (decoded != api && g_begin_api_differs++ < 4)
            std::printf(
                "[gx] vertex size of format %u: %u from the CP registers sent to Aurora, %u from its API state; "
                "the CP size is used\n",
                fmt, decoded, api);
    } else {
        g_begin_decode_stalled++;
    }
    g_begin_bytes = static_cast<u32>(count) * size;
    g_begin_check_pending = g_mode == Mode::Check;
    if (count == GX_AUTO)
        g_begin_auto++;
    if (g_begin_bytes) {
        g_vtx_open = true;
        g_vtx_left = g_begin_bytes;
    } else {
        GXEnd();
        g_in_begin = false;
        g_begin_empty++;
    }
}

/**
 * Passes pipe bytes to Aurora's command buffer. While a replaced GXBegin is open, Aurora's GXEnd follows the last byte
 * of its vertices, splitting a store that runs past it.
 */
void to_aurora(const u8* data, u32 size) {
    if (g_vtx_open) {
        const u32 n = size < g_vtx_left ? size : g_vtx_left;
        if (n)
            aurora::gx::fifo::write_data(data, n);
        g_vtx_left -= n;
        data += n;
        size -= n;
        if (!g_vtx_left) {
            GXEnd();
            g_vtx_open = false;
            g_in_begin = false;
            g_begin_closed++;
        }
    }
    if (size)
        aurora::gx::fifo::write_data(data, size);
}

/**
 * Counts a pipe store made from inside a replaced function, found by the symbol map entry holding the program counter.
 * This relies on the generated code setting the program counter before each load and store, at every level.
 */
void note_store_origin() {
    if (!g_map || g_replaced_starts.empty())
        return;
    g_stores_checked++;
    u32 offset = 0;
    if (!sym_map_lookup(g_map, g_cpu->pc, &offset))
        return;
    const auto it = g_replaced_starts.find(g_cpu->pc - offset);
    if (it != g_replaced_starts.end())
        g_stores_in_replaced[it->second]++;
}

/** Returns whether the by-name modes replace the game's function of this name. */
bool is_replaced(const char* name) {
    if (g_mode == Mode::Shadow)
        return false;
    const auto cached = g_replace_cache.find(name);
    if (cached != g_replace_cache.end())
        return cached->second;
    const bool listed = g_layout.replace.count(name) != 0;
    g_replace_cache.emplace(name, listed);
    return listed;
}

/**
 * Receives one write-gather pipe store of the game. In the check mode its origin is counted, and bytes outside replaced
 * calls also go to Aurora.
 */
void on_pipe(void*, const u8* data, u32 size) {
    if (g_game_stores.empty() || g_game_stores.back().second != g_cpu->pc)
        g_game_stores.emplace_back(g_game.size(), g_cpu->pc);
    g_game.insert(g_game.end(), data, data + size);
    g_pipe_bytes[g_call] += size;
    if (g_mode != Mode::Check)
        return;
    note_store_origin();
    if (!g_replaced_depth)
        to_aurora(data, size);
}

/**
 * By-name mode: decodes the bytes added to Aurora's command buffer since the last call into the register file of the
 * bytes sent, up to the first command that is cut off or cannot be sized, and moves the cursor past them. Called with
 * no by-name draw open, so a draw's vertex bytes are complete. Does nothing once the decode is held.
 */
void decode_sent() {
    if (g_sent_held)
        return;
    const size_t size = aurora::gx::fifo::get_buffer_size();
    if (g_sent_cursor > size)
        g_sent_cursor = 0;
    gx_shadow::ParseResult r;
    g_sent_cursor += gx_shadow::parse(aurora::gx::fifo::get_buffer_data() + g_sent_cursor, size - g_sent_cursor,
                                      g_sent_file, g_call, false, shadow_resolve, host_to_phys, &r);
    if (r.unknown && ++g_sent_unknown <= 4)
        std::printf("[gx] by-name decode stopped at an unknown command %02x/%04x\n", r.unknown_opcode, r.unknown_sub);
    if (r.truncated && ++g_sent_truncated <= 4)
        std::printf("[gx] by-name decode stopped at a cut-off command %02x\n", r.truncated_opcode);
}

/**
 * Returns the vertex size of format fmt under the CP vertex registers of the bytes sent to Aurora, after Aurora's
 * GXBegin has written its state flush and draw header. The bytes from the decoded point to that header are applied to
 * the register file without moving past them (the next decode applies the same absolute writes again and skips the
 * vertices). Sets *known to true only when that decode stops at a draw header ending the buffer, the one Aurora's
 * GXBegin just wrote; false once the by-name decode is held, or at a command it cannot size or that is cut off.
 */
u32 decoded_vertex_size(u32 fmt, bool* known) {
    gx_shadow::ParseResult r;
    const u8* data = aurora::gx::fifo::get_buffer_data();
    const size_t size = aurora::gx::fifo::get_buffer_size();
    gx_shadow::RegFile& file = g_mode == Mode::Check ? g_aurora_file : g_sent_file;
    if (g_mode == Mode::ByName && g_sent_held) {
        *known = false;
        return 0;
    }
    const size_t from = g_mode == Mode::Check ? 0 : (g_sent_cursor <= size ? g_sent_cursor : size);
    const size_t used =
        gx_shadow::parse(data + from, size - from, file, g_call, true, shadow_resolve, host_to_phys, &r);
    *known = r.draw && r.unknown == 0 && from + used == size;
    return *known ? file.vertex_size(static_cast<u8>(fmt)) : 0u;
}

/** Ends a replaced call of the check mode when the game's function returns. */
void replaced_returned(CPUState*, void*) {
    if (g_replaced_depth)
        g_replaced_depth--;
}

/**
 * Starts a replaced call of the check mode: until the game's function returns, its pipe bytes go to the game stream
 * only. A call whose return cannot be trapped is counted and left in both streams.
 */
void begin_replaced(CPUState* c) {
    if (hooks_after(c, replaced_returned, nullptr))
        g_replaced_depth++;
    else
        g_trap_failures++;
}

/** Prints up to 512 bytes of a stream as hex. */
void dump_bytes(const char* label, const u8* p, size_t n) {
    std::printf("  %s (%zu bytes):", label, n);
    for (size_t i = 0; i < n && i < 512; i++)
        std::printf("%s%02X", i % 32 ? " " : "\n    ", p[i]);
    std::printf("\n");
}

/**
 * Sorts the game stream's vertex descriptor and VAT writes by the program counter of the pipe store that wrote their
 * command byte: inside the GX library, outside it, or inside a called display list. The parse started at offset base
 * of the game stream.
 */
void note_vertex_format_writes(const gx_shadow::ParseResult& gr, size_t base) {
    g_vtxfmt_lists += gr.vertex_format_in_lists;
    for (const size_t offset : gr.vertex_format_at) {
        const size_t at = base + offset;
        auto it = std::upper_bound(g_game_stores.begin(), g_game_stores.end(), at,
                                   [](size_t offset, const std::pair<size_t, u32>& s) { return offset < s.first; });
        if (it == g_game_stores.begin())
            continue;
        const u32 pc = std::prev(it)->second;
        if (pc >= g_layout.lib_lo && pc < g_layout.lib_hi) {
            g_vtxfmt_library++;
        } else {
            g_vtxfmt_outside++;
            g_vtxfmt_outside_pcs.insert(pc);
        }
    }
}

/**
 * Parses the rest of the game and Aurora streams after the first draw header each holds into their files, skipping the
 * vertices, compares the texture copies found there, adds unknown and cut-off commands to the counts, and counts the
 * game bytes parsed there. In the plain shadow mode the Aurora stream gets no vertex bytes, so only the game stream is
 * parsed there and its copies are counted, not compared.
 */
void parse_after_draw(const gx_shadow::ParseResult& gr, const gx_shadow::ParseResult& ar) {
    gx_shadow::ParseResult g2, a2;
    if (gr.draw) {
        const size_t from = gr.draw_at;
        g_after_draw_bytes += gx_shadow::parse(g_game.data() + from, g_game.size() - from, g_game_file, g_call, false,
                                               shadow_resolve, nullptr, &g2);
        note_vertex_format_writes(g2, from);
        g_unknown_game += g2.unknown;
        g_truncated_game += g2.truncated;
    }
    if (ar.draw && g_mode == Mode::Check) {
        const size_t from = ar.draw_at;
        gx_shadow::parse(aurora::gx::fifo::get_buffer_data() + from, aurora::gx::fifo::get_buffer_size() - from,
                         g_aurora_file, g_call, false, shadow_resolve, host_to_phys, &a2);
        g_unknown_aurora += a2.unknown;
        g_truncated_aurora += a2.truncated;
    }
    if (g_mode == Mode::Check && g_call_compare && (!g2.copy_list.empty() || !a2.copy_list.empty()))
        g_cmp.compare_copies(g2.copy_list, a2.copy_list, g_draws);
    else
        g_after_draw_copies_unchecked += g2.copy_list.size();
}

/**
 * Parses the previous top-level call's game and Aurora streams, compares them at the first draw or display-list call,
 * then parses the rest of both streams.
 */
void finish_call() {
    if (g_dump_at && g_draws + 3 >= g_dump_at) {
        g_dump_at = 0;
        g_dump_left = g_dump_count;
    }
    if (g_dump_left) {
        g_dump_left--;
        std::printf("[gx-dump] %s args %08x %08x %08x %08x\n", g_call, g_enter_args[0], g_enter_args[1],
                    g_enter_args[2], g_enter_args[3]);
        dump_bytes("game", g_game.data(), g_game.size());
        dump_bytes("aurora", aurora::gx::fifo::get_buffer_data(), aurora::gx::fifo::get_buffer_size());
    }
    gx_shadow::ParseResult gr, ar;
    const gx_shadow::ResolveFn resolve = shadow_resolve;
    gx_shadow::parse(g_game.data(), g_game.size(), g_game_file, g_call, true, resolve, nullptr, &gr);
    gx_shadow::parse(aurora::gx::fifo::get_buffer_data(), aurora::gx::fifo::get_buffer_size(), g_aurora_file, g_call,
                     true, resolve, host_to_phys, &ar);
    if (g_begin_check_pending) {
        g_begin_check_pending = false;
        g_begin_size_checked++;
        const u32 game = static_cast<u32>(g_begin_count) * g_game_file.vertex_size(g_begin_fmt);
        if (game != g_begin_bytes && g_begin_size_mismatch++ < 4)
            std::printf("[gx] vertex bytes differ at compare %" PRIu64 ": format %u, %u vertices, Aurora %u, game %u\n",
                        g_draws + 1, g_begin_fmt, g_begin_count, g_begin_bytes, game);
    }
    note_vertex_format_writes(gr, 0);
    g_unknown_game += gr.unknown;
    g_unknown_aurora += ar.unknown;
    g_truncated_game += gr.truncated;
    g_truncated_aurora += ar.truncated;
    if (gr.draw != ar.draw || gr.draw_cmd != ar.draw_cmd || gr.draw_count != ar.draw_count) {
        if (g_draw_header_mismatch < 4)
            std::printf("[gx] draw header mismatch in %s at compare %" PRIu64 ", frame %" PRIu64
                        ": game %d/%02x/%u, aurora %d/%02x/%u\n",
                        g_call, g_draws + 1, g_frame, gr.draw, gr.draw_cmd, gr.draw_count, ar.draw, ar.draw_cmd,
                        ar.draw_count);
        g_draw_header_mismatch++;
    }
    if (g_call_compare && (!gr.copy_list.empty() || !ar.copy_list.empty()))
        g_cmp.compare_copies(gr.copy_list, ar.copy_list, g_draws + 1);
    if (g_call_compare && (gr.draw || ar.draw || gr.display_lists || ar.display_lists)) {
        g_draws++;
        const u64 clean_before = g_cmp.clean();
        g_cmp.compare(g_game_file, g_aurora_file, g_draws);
        if (g_dump_left && g_cmp.clean() == clean_before)
            std::printf("[gx-dump] compare %" PRIu64 " differs (after %s)\n", g_draws, g_call);
    }
    parse_after_draw(gr, ar);
    g_game.clear();
    g_game_stores.clear();
    aurora::gx::fifo::clear_buffer();
}

/**
 * Starts a GX call and returns whether the handler passes it to Aurora's API. Shadow mode: a call made from inside the
 * GX library runs unchanged and is not passed on, except inside GXInit, where it is mirrored. Check mode: only replaced
 * names are passed on, from anywhere except inside another replaced call; every other call keeps the game's bytes in
 * both streams. By-name mode: every call is passed on, after an open GXBegin is closed; every hooked name but GXInit
 * is replaced.
 */
bool enter(CPUState* c, const char* name, bool compare) {
    if (g_mode == Mode::ByName) {
        g_cpu = c;
        close_begin();
        g_call = name;
        g_frame = timers_retraces();
        g_calls[name]++;
        return true;
    }
    const bool replaced = is_replaced(name);
    if (replaced && g_replaced_depth)
        return false;
    if (c->lr >= g_layout.lib_lo && c->lr < g_layout.lib_hi) {
        if (g_mode == Mode::Check) {
            if (!replaced)
                return false;
            g_cpu = c;
            g_inner_replaced++;
            begin_replaced(c);
            return true;
        }
        if (!g_in_init)
            return false;
        return true;
    }
    g_in_init = false;
    g_cpu = c;
    close_begin();
    finish_call();
    for (u32 i = 0; i < 4; i++)
        g_enter_args[i] = c->gpr[3 + i];
    g_call = name;
    g_call_compare = compare;
    g_calls[name]++;
    if (g_mode == Mode::Check) {
        if (!replaced)
            return false;
        begin_replaced(c);
    }
    return true;
}

/** Ends a hooked call: in by-name mode it returns to its caller, in the other modes the game's function runs. */
bool leave() {
    if (g_mode != Mode::ByName)
        return false;
    g_cpu->pc = g_cpu->lr;
    return true;
}

/** Returns the guest GX state block. */
u32 state_block() {
    return mem_read32(g_cpu, g_cpu->gpr[2] + static_cast<u32>(g_layout.state_pointer_r2));
}

/**
 * By-name mode: counts the guest dirty-state word or dirty-VAT byte found set where the game's code would send the
 * dirty state (the first four with the place, caller and last call). With every function that sets them replaced, they
 * stay zero.
 */
void tripwire(CPUState* c, const char* where) {
    if (g_mode != Mode::ByName || !g_layout.has_dirty_state)
        return;
    g_cpu = c;
    const u32 block = state_block();
    if (!block)
        return;
    const u32 state = mem_read32(c, block + g_layout.dirty_state);
    const u32 vat = g_layout.has_dirty_vat ? mem_read8(c, block + g_layout.dirty_vat) : 0u;
    if (!state && !vat)
        return;
    if (g_trip_hits++ < 4)
        std::printf("[gx] tripwire: guest dirty flags %08x %02x at %s (caller %08x, retrace %" PRIu64
                    ", last call %s)\n",
                    state, vat, where, c->lr, timers_retraces(), g_call);
}

/** Compares the seven words the game's GXGetProjectionv wrote with Aurora's projection. */
void projection_returned(CPUState* c, void*) {
    g_proj_checked++;
    for (u32 i = 0; i < 7; i++) {
        const u32 game = mem_read32(c, g_proj_out + 4 * i);
        if (game != g_proj_expect[i]) {
            if (g_proj_mismatch++ < 4)
                std::printf("[gx] projection read %" PRIu64 " differs at word %u: game %08x, Aurora %08x\n",
                            g_proj_checked, i, game, g_proj_expect[i]);
            return;
        }
    }
}

/** Applies the stored viewport and z scale and offset through Aurora's viewport, matching the Wii depth range. */
void apply_viewport() {
    if (!g_vp_valid)
        return;
    if (!g_z_valid) {
        g_zoffset = read_f32(state_block() + g_layout.z_offset_word);
        g_zscale = read_f32(state_block() + g_layout.z_scale_word);
        g_z_valid = true;
    }
    const float near_z = g_vp[4];
    const float far_z = g_vp[5];
    const float far_a = (g_zscale * far_z + g_zoffset) / kZMax;
    const float near_a = far_a - g_zscale * (far_z - near_z) / kZMax;
    GXSetViewport(g_vp[0], g_vp[1], g_vp[2], g_vp[3], near_a, far_a);
}

/**
 * Returns a stable Aurora texture identity for a guest texture, or 0 for a copy in force there. The contents are
 * hashed at the first load of each displayed frame and the hash is stored in *version, so a texture rewritten in place
 * is uploaded again. After a texture cache invalidation within the frame, a sampled fingerprint (gx_copies) is compared
 * first and the contents are hashed again only when it changed.
 */
u32 texture_identity(u32 phys, u32 image0, u32 format, u32 size, const u8* data, u32* version) {
    *version = 0;
    if (g_copies.holds(phys))
        return 0;
    const TexKey key{phys, image0 & 0xFFFFFFu, format, size};
    auto it = g_tex_ids.find(key);
    if (it == g_tex_ids.end())
        it = g_tex_ids.emplace(key, static_cast<u32>(g_tex_ids.size() + 1)).first;
    TexVersion& v = g_tex_versions[it->second];
    const bool new_frame = v.frame != g_frame;
    bool sampled = false;
    u64 sample = 0;
    if (!new_frame && v.invalidation != g_tex_invalidations) {
        sample = gx_copies::fingerprint(data, size);
        sampled = true;
        if (sample == v.sample) {
            v.invalidation = g_tex_invalidations;
            g_tex_rechecks++;
        }
    }
    if (new_frame || v.invalidation != g_tex_invalidations) {
        const u64 h = XXH3_64bits(data, size);
        v.sample = size <= gx_copies::kWholeLimit ? h : sampled ? sample : gx_copies::fingerprint(data, size);
        const u32 stamp = static_cast<u32>(h ^ (h >> 32)) | 1u;
        if (v.version && v.version != stamp)
            g_tex_rewrites++;
        v.version = stamp;
        v.frame = g_frame;
        v.invalidation = g_tex_invalidations;
        g_tex_hashes++;
    }
    *version = v.version;
    return it->second;
}

/**
 * Drops the copy to phys from the copies in force, here and in Aurora, when the guest memory it covers was written
 * after the copy, so a texture there is read from that memory as the hardware would.
 */
void drop_rewritten_copy(u32 phys) {
    if (!g_copies.holds(phys))
        return;
    const u32 covered = g_copies.covered(phys);
    const u8* now = covered && avail_at(phys) >= covered ? host_at(phys, covered) : nullptr;
    if (g_copies.drop_if_rewritten(phys, now)) {
        GXDestroyCopyTex(host_at(phys, 1));
        if (g_copies_dropped++ < 8 || gx_aurora_capturing())
            std::printf("[gx] copy at %08x dropped at retrace %" PRIu64 ": its memory was written after the copy\n",
                        phys, timers_retraces());
    }
}

/** Returns the bytes between tile rows of the copy to phys from its recorded layout, 0 when unknown. */
u32 recorded_row_stride(u32 phys) {
    const gx_copies::Layout* layout = g_copies.layout(phys);
    if (!layout || layout->stride == 0)
        return 0;
    return gx_copies::byte_size(layout->stride, layout->stride, 1, layout->format);
}

/** Writes one BP register write into Aurora's command buffer. */
void write_bp(u32 reg, u32 value) {
    const u8 bytes[5] = {0x61, static_cast<u8>(reg), static_cast<u8>(value >> 16), static_cast<u8>(value >> 8),
                         static_cast<u8>(value)};
    aurora::gx::fifo::write_data(bytes, sizeof bytes);
}

/** Returns the BP register that selects the palette of texture map id. */
u32 palette_register(u32 id) {
    return ((id & 4u) ? 0xB8u : 0x98u) + (id & 3u);
}

static_assert(sizeof(void*) == 8, "a palette load is carried in a pointer as object and name");

/**
 * Records the register value the returning GXLoadTlut left in the palette object, under the palette name; context holds
 * the object's address in its high word and the name in its low word.
 */
void palette_loaded(CPUState* c, void* context) {
    const u64 load = reinterpret_cast<u64>(context);
    const u32 object = static_cast<u32>(load >> 32);
    g_palettes[static_cast<u32>(load)] = mem_read32(c, object + g_layout.tlutobj_register) & 0xFFFFFFu;
}

/**
 * At a GXLoadTlut call: asks for its return to record the palette. When the return cannot be trapped, the record of the
 * name is dropped, since it no longer describes the palette loaded.
 */
void expect_palette(CPUState* c) {
    if (!g_layout.has_tlutobj_register)
        return;
    const u32 name = arg(c, 1);
    const u64 load = static_cast<u64>(arg(c, 0)) << 32 | name;
    if (hooks_after(c, palette_loaded, reinterpret_cast<void*>(load)))
        return;
    g_trap_failures++;
    if (g_tlut_untrapped++ < 8)
        std::fprintf(stderr, "[gx] the return of GXLoadTlut could not be trapped; palette %u not recorded\n", name);
    g_palettes.erase(name);
}

/** The game's film grain: the part of its strength to draw, whether it is being drawn, and how often it was. */
struct FilmGrain {
    float strength = 1.f;
    bool drawing = false;
    u64 draws = 0;
} g_film_grain;

/**
 * Repacks a guest GXTexObj into Aurora's and loads it into texture map id. A colour-index texture whose palette name is
 * recorded gets the recorded register after Aurora's own registers; otherwise Aurora sends its register. A map id past
 * the last map is counted and nothing is sent. A blank picture of a texture pack does not stand in for the
 * film grain, so that the grain setting has a grain to scale.
 */
void load_texobj(u32 obj, u32 id) {
    if (id >= GX_MAX_TEXMAP) {
        if (g_tex_bad_maps++ < 8)
            std::printf("[gx] texture obj %08x loaded into map %u, which does not exist; not sent\n", obj, id);
        return;
    }
    GXTexObj_ t{};
    t.mode0 = mem_read32(g_cpu, obj + g_layout.texobj_mode0);
    t.mode1 = mem_read32(g_cpu, obj + g_layout.texobj_mode1);
    t.image0 = mem_read32(g_cpu, obj + g_layout.texobj_image0);
    t.image3 = mem_read32(g_cpu, obj + g_layout.texobj_image3);
    t.mFormat = mem_read32(g_cpu, obj + g_layout.texobj_format);
    t.tlut = static_cast<GXTlut>(mem_read32(g_cpu, obj + g_layout.texobj_tlut));
    t.flags = mem_read8(g_cpu, obj + g_layout.texobj_flags) & 3u;
    const bool indexed = (t.flags & 2u) == 0;
    const auto palette = indexed ? g_palettes.find(t.tlut) : g_palettes.end();
    const bool recorded = palette != g_palettes.end();
    if (recorded)
        t.flags |= 2u;
    else if (indexed && g_tlut_unresolved++ < 8)
        std::printf(
            "[gx] colour-index texture obj %08x: no palette recorded under name %u; Aurora's TLUT register sent\n", obj,
            static_cast<u32>(t.tlut));
    const u32 phys = (t.image3 & 0x00FFFFFFu) << 5;
    const u32 size = aurora::gx::recomp::texture_byte_size(t);
    const u8* data = size && avail_at(phys) >= size ? host_at(phys, size) : nullptr;
    g_tex_loads++;
    if (!data) {
        if (g_tex_unresolved++ < 8)
            std::printf("[gx] unresolved texture obj %08x image0 %08x image3 %08x format %u size %u\n", obj, t.image0,
                        t.image3, t.mFormat, size);
    } else {
        drop_rewritten_copy(phys);
        g_textures.loaded(phys, (t.image0 & 0x3FFu) + 1u, (t.image0 >> 10 & 0x3FFu) + 1u, t.image0 >> 20 & 0xFu,
                          g_display_copies);
        t.data = data;
        t.texObjId = texture_identity(phys, t.image0, t.mFormat, size, data, &t.texDataVersion);
        if (!t.texObjId)
            t.set_no_cache(true);
        if (g_film_grain.drawing) {
            t.set_refuses_blank(true);
            if (t.texObjId)
                t.texObjId |= kRefusesBlank;
        }
    }
    GXLoadTexObj(reinterpret_cast<GXTexObj*>(&t), static_cast<GXTexMapID>(id));
    if (recorded) {
        write_bp(palette_register(id), palette->second);
        g_tlut_sent++;
    }
}

#define H(name) static bool h_##name(CPUState* c)
#define ENTER(name, cmp)                                                                                               \
    if (!enter(c, #name, cmp))                                                                                         \
    return false
#define A(n) arg(c, n)
#define F(n) farg(c, n)

/** Returns whether a hooked function was called from outside the GX library. */
bool from_outside(CPUState* c) {
    return c->lr < g_layout.lib_lo || c->lr >= g_layout.lib_hi;
}

H(GXInit) {
    g_palettes.clear();
    const bool pass = enter(c, "GXInit", false);
    if (pass || (g_mode == Mode::Check && from_outside(c)))
        GXInit(g_aurora_fifo, sizeof g_aurora_fifo);
    if (from_outside(c))
        g_in_init = true;
    return false;
}

H(GXBegin) {
    ENTER(GXBegin, true);
    tripwire(c, "GXBegin");
    if (g_mode == Mode::ByName)
        decode_sent();
    const u16 count = static_cast<u16>(A(2));
    GXBegin(static_cast<GXPrimitive>(A(0) & 0xFF), static_cast<GXVtxFmt>(A(1) & 0xFF), count);
    g_in_begin = true;
    if (g_mode != Mode::Shadow)
        open_vertices(A(1) & 0xFF, count);
    return leave();
}

H(GXClearVtxDesc) {
    ENTER(GXClearVtxDesc, false);
    GXClearVtxDesc();
    return leave();
}

H(GXSetVtxDesc) {
    ENTER(GXSetVtxDesc, false);
    GXSetVtxDesc(static_cast<GXAttr>(A(0)), static_cast<GXAttrType>(A(1)));
    return leave();
}

H(GXSetVtxAttrFmt) {
    ENTER(GXSetVtxAttrFmt, false);
    GXSetVtxAttrFmt(static_cast<GXVtxFmt>(A(0)), static_cast<GXAttr>(A(1)), static_cast<GXCompCnt>(A(2)),
                    static_cast<GXCompType>(A(3)), static_cast<u8>(A(4)));
    return leave();
}

H(GXSetVtxAttrFmtv) {
    ENTER(GXSetVtxAttrFmtv, false);
    GXVtxAttrFmtList list[33];
    u32 n = 0;
    for (u32 p = A(1); n < 33; p += 16) {
        const u32 attr = mem_read32(c, p);
        list[n++] = {static_cast<GXAttr>(attr), static_cast<GXCompCnt>(mem_read32(c, p + 4)),
                     static_cast<GXCompType>(mem_read32(c, p + 8)), mem_read8(c, p + 12)};
        if (attr == GX_VA_NULL)
            break;
    }
    list[n - 1].attr = GX_VA_NULL;
    GXSetVtxAttrFmtv(static_cast<GXVtxFmt>(A(0)), list);
    return leave();
}

H(GXSetArray) {
    ENTER(GXSetArray, false);
    const u32 base = A(1);
    GXSetArray(static_cast<GXAttr>(A(0)), host_at(base, 1), avail_at(base), static_cast<u8>(A(2)), false);
    return leave();
}

H(GXInvalidateVtxCache) {
    ENTER(GXInvalidateVtxCache, false);
    GXInvalidateVtxCache();
    return leave();
}

H(GXSetTexCoordGen2) {
    ENTER(GXSetTexCoordGen2, false);
    GXSetTexCoordGen2(static_cast<GXTexCoordID>(A(0)), static_cast<GXTexGenType>(A(1)), static_cast<GXTexGenSrc>(A(2)),
                      A(3), static_cast<GXBool>(A(4)), A(5));
    return leave();
}

H(GXSetNumTexGens) {
    ENTER(GXSetNumTexGens, false);
    GXSetNumTexGens(static_cast<u8>(A(0)));
    return leave();
}

H(GXEnableTexOffsets) {
    ENTER(GXEnableTexOffsets, false);
    GXEnableTexOffsets(static_cast<GXTexCoordID>(A(0)), static_cast<GXBool>(A(1)), static_cast<GXBool>(A(2)));
    return leave();
}

H(GXSetLineWidth) {
    ENTER(GXSetLineWidth, false);
    GXSetLineWidth(static_cast<u8>(A(0)), static_cast<GXTexOffset>(A(1)));
    return leave();
}

H(GXSetPointSize) {
    ENTER(GXSetPointSize, false);
    GXSetPointSize(static_cast<u8>(A(0)), static_cast<GXTexOffset>(A(1)));
    return leave();
}

H(GXSetCullMode) {
    ENTER(GXSetCullMode, false);
    GXSetCullMode(static_cast<GXCullMode>(A(0)));
    return leave();
}

H(GXSetCoPlanar) {
    ENTER(GXSetCoPlanar, false);
    GXSetCoPlanar(static_cast<GXBool>(A(0)));
    return leave();
}

H(GXSetMisc) {
    ENTER(GXSetMisc, false);
    return leave();
}

H(GXFlush) {
    ENTER(GXFlush, false);
    tripwire(c, "GXFlush");
    GXFlush();
    gx_sync_flush();
    return leave();
}

H(GXPixModeSync) {
    ENTER(GXPixModeSync, false);
    GXPixModeSync();
    return leave();
}

H(GXSetDispCopySrc) {
    ENTER(GXSetDispCopySrc, false);
    GXSetDispCopySrc(static_cast<u16>(A(0)), static_cast<u16>(A(1)), static_cast<u16>(A(2)), static_cast<u16>(A(3)));
    return leave();
}

H(GXSetTexCopySrc) {
    ENTER(GXSetTexCopySrc, false);
    g_copy_src_width = static_cast<u16>(A(2));
    g_copy_src_height = static_cast<u16>(A(3));
    g_copy_src_valid = true;
    GXSetTexCopySrc(static_cast<u16>(A(0)), static_cast<u16>(A(1)), static_cast<u16>(A(2)), static_cast<u16>(A(3)));
    return leave();
}

H(GXSetDispCopyDst) {
    ENTER(GXSetDispCopyDst, false);
    GXSetDispCopyDst(static_cast<u16>(A(0)), static_cast<u16>(A(1)));
    return leave();
}

H(GXSetTexCopyDst) {
    ENTER(GXSetTexCopyDst, false);
    g_copy_dst_width = static_cast<u16>(A(0));
    g_copy_format = A(2);
    g_copy_box = A(3) != 0;
    g_copy_dst_valid = true;
    GXSetTexCopyDst(static_cast<u16>(A(0)), static_cast<u16>(A(1)), static_cast<GXTexFmt>(A(2)),
                    static_cast<GXBool>(A(3)));
    return leave();
}

H(GXSetDispCopyFrame2Field) {
    ENTER(GXSetDispCopyFrame2Field, false);
    return leave();
}

H(GXSetCopyClamp) {
    ENTER(GXSetCopyClamp, false);
    return leave();
}

H(GXSetDispCopyYScale) {
    ENTER(GXSetDispCopyYScale, false);
    GXSetDispCopyYScale(F(0));
    return leave();
}

H(GXSetCopyClear) {
    ENTER(GXSetCopyClear, false);
    GXSetCopyClear(read_color(A(0)), A(1));
    return leave();
}

H(GXSetDispCopyGamma) {
    ENTER(GXSetDispCopyGamma, false);
    GXSetDispCopyGamma(static_cast<GXGamma>(A(0)));
    return leave();
}

H(GXCopyDisp) {
    const bool pass = enter(c, "GXCopyDisp", true);
    if (from_outside(c)) {
        g_frame++;
        g_display_copies++;
    }
    if (!pass)
        return false;
    GXCopyDisp(host_at(A(0), 1), static_cast<GXBool>(A(1)));
    if (g_mode == Mode::ByName)
        gx_aurora_display_copied();
    return leave();
}

/** Returns the width and height a texture copy writes: the copy source, halved and rounded up with the box filter. */
void copy_written_size(u32* width, u32* height) {
    *width = g_copy_box ? (g_copy_src_width + 1u) / 2u : g_copy_src_width;
    *height = g_copy_box ? (g_copy_src_height + 1u) / 2u : g_copy_src_height;
}

/**
 * Sends Aurora a copy destination of the size the copy writes, as Aurora's raw command decoder derives it. The
 * hardware has no destination height and takes only the row stride from the destination width, so a destination
 * declared larger than the source would otherwise give Aurora a texture larger than the
 * one the copy fills. Counts copies whose declared width differs from the written width.
 */
void size_copy_destination() {
    if (!g_copy_src_valid || !g_copy_dst_valid)
        return;
    u32 width = 0;
    u32 height = 0;
    copy_written_size(&width, &height);
    if (width != g_copy_dst_width)
        g_copy_width_differs++;
    GXSetTexCopyDst(static_cast<u16>(width), static_cast<u16>(height), static_cast<GXTexFmt>(g_copy_format),
                    g_copy_box ? GX_TRUE : GX_FALSE);
    g_copy_resized++;
}

/**
 * Records a texture copy to phys with a fingerprint of the guest memory it covers: the written width and height, rows
 * the declared stride apart. Without a known source, destination or format, the copy is
 * recorded without one and stays in force until the next copy there. A copy that fits inside the copy in force there
 * with the same row stride lands in its top-left corner, as Aurora composes it, and the fingerprint covers the larger
 * copy; one that would fit but lies another stride apart drops Aurora's copy first, so Aurora replaces it as the
 * memory does. By name, a copy that lands inside a texture the game loaded is sent as a part of that texture and
 * recorded as a copy of the whole texture. During a frame capture the copy is logged. Returns the address Aurora's copy
 * goes to: phys, or that of the texture the copy is a part of.
 */
u32 record_copy(u32 phys) {
    u32 bytes = 0;
    gx_copies::Layout layout;
    if (g_copy_src_valid && g_copy_dst_valid) {
        copy_written_size(&layout.width, &layout.height);
        layout.stride = g_copy_dst_width;
        layout.format = g_copy_format;
        bytes = gx_copies::byte_size(g_copy_dst_width, layout.width, layout.height, g_copy_format);
    }
    if (const auto part = g_mode == Mode::ByName ? g_textures.part_of(phys, layout, g_display_copies) : std::nullopt) {
        if (g_copies.forget(phys))
            GXDestroyCopyTex(host_at(phys, 1));
        GXSetTexCopyDstPart(static_cast<u16>(part->left), static_cast<u16>(part->top), static_cast<u16>(part->width),
                            static_cast<u16>(part->height));
        g_copies_placed++;
        if (gx_aurora_capturing())
            std::fprintf(stderr, "[drawlog] by-name copy to %08x is a part of the %ux%u texture at %08x, at %u,%u\n",
                         phys, part->width, part->height, part->base, part->left, part->top);
        phys = part->base;
        layout.width = part->width;
        layout.height = part->height;
        bytes = gx_copies::byte_size(layout.stride, layout.width, layout.height, layout.format);
        const gx_copies::Layout* there = g_copies.layout(phys);
        if (there && (there->width > layout.width || there->height > layout.height)) {
            g_copies.forget(phys);
            GXDestroyCopyTex(host_at(phys, 1));
        }
    }
    const gx_copies::Fit fit = g_copies.fit(phys, layout);
    if (fit == gx_copies::Fit::inside_other_stride) {
        GXDestroyCopyTex(host_at(phys, 1));
        g_copies_restrided++;
    } else if (fit == gx_copies::Fit::inside) {
        bytes = std::max(bytes, g_copies.covered(phys));
        g_copies_composed++;
    }
    const u8* data = bytes && avail_at(phys) >= bytes ? host_at(phys, bytes) : nullptr;
    g_copies.copied(phys, bytes, data, layout);
    if (gx_aurora_capturing())
        std::fprintf(stderr, "[drawlog] by-name copy to %08x source %ux%u stride %u format %u box %u covers %u bytes\n",
                     phys, g_copy_src_width, g_copy_src_height, g_copy_dst_width, g_copy_format, g_copy_box ? 1u : 0u,
                     bytes);
    return phys;
}

H(GXCopyTex) {
    ENTER(GXCopyTex, true);
    const u32 dest = record_copy(to_physical(A(0)));
    size_copy_destination();
    GXCopyTex(host_at(dest, 1), static_cast<GXBool>(A(1)));
    return leave();
}

H(GXClearBoundingBox) {
    ENTER(GXClearBoundingBox, false);
    return leave();
}

H(GXSetChanAmbColor) {
    ENTER(GXSetChanAmbColor, false);
    GXSetChanAmbColor(static_cast<GXChannelID>(A(0)), read_color(A(1)));
    return leave();
}

H(GXSetChanMatColor) {
    ENTER(GXSetChanMatColor, false);
    GXSetChanMatColor(static_cast<GXChannelID>(A(0)), read_color(A(1)));
    return leave();
}

H(GXSetNumChans) {
    ENTER(GXSetNumChans, false);
    GXSetNumChans(static_cast<u8>(A(0)));
    return leave();
}

H(GXSetChanCtrl) {
    ENTER(GXSetChanCtrl, false);
    GXSetChanCtrl(static_cast<GXChannelID>(A(0)), static_cast<GXBool>(A(1)), static_cast<GXColorSrc>(A(2)),
                  static_cast<GXColorSrc>(A(3)), A(4), static_cast<GXDiffuseFn>(A(5)), static_cast<GXAttnFn>(A(6)));
    return leave();
}

H(GXLoadTexObj) {
    ENTER(GXLoadTexObj, false);
    load_texobj(A(0), A(1));
    return leave();
}

H(GXLoadTexObjPreLoaded) {
    ENTER(GXLoadTexObjPreLoaded, false);
    load_texobj(A(0), A(2));
    return leave();
}

/** Records the palette in every mode; the game's function always runs. */
H(GXLoadTlut) {
    if (g_mode != Mode::ByName)
        enter(c, "GXLoadTlut", false);
    expect_palette(c);
    return false;
}

H(GXSetTexCoordScaleManually) {
    ENTER(GXSetTexCoordScaleManually, false);
    GXSetTexCoordScaleManually(static_cast<GXTexCoordID>(A(0)), static_cast<GXBool>(A(1)), static_cast<u16>(A(2)),
                               static_cast<u16>(A(3)));
    return leave();
}

H(GXSetTexCoordBias) {
    ENTER(GXSetTexCoordBias, false);
    GXSetTexCoordBias(static_cast<GXTexCoordID>(A(0)), static_cast<GXBool>(A(1)), static_cast<GXBool>(A(2)));
    return leave();
}

H(GXSetCopyFilter) {
    ENTER(GXSetCopyFilter, false);
    u8 pattern[12][2] = {};
    u8 vfilter[7] = {};
    if (A(1))
        for (u32 i = 0; i < 24; i++)
            pattern[i / 2][i % 2] = mem_read8(c, A(1) + i);
    if (A(3))
        for (u32 i = 0; i < 7; i++)
            vfilter[i] = mem_read8(c, A(3) + i);
    GXSetCopyFilter(static_cast<GXBool>(A(0)), pattern, static_cast<GXBool>(A(2)), vfilter);
    return leave();
}

H(GXSetFogRangeAdj) {
    ENTER(GXSetFogRangeAdj, false);
    GXFogAdjTable table{};
    if (A(2))
        for (u32 i = 0; i < 10; i++)
            table.r[i] = mem_read16(c, A(2) + 2 * i);
    GXSetFogRangeAdj(static_cast<GXBool>(A(0)), static_cast<u16>(A(1)), &table);
    return leave();
}

H(GXInvalidateTexAll) {
    ENTER(GXInvalidateTexAll, false);
    GXInvalidateTexAll();
    return leave();
}

H(GXSetTevIndirect) {
    ENTER(GXSetTevIndirect, false);
    GXSetTevIndirect(static_cast<GXTevStageID>(A(0)), static_cast<GXIndTexStageID>(A(1)),
                     static_cast<GXIndTexFormat>(A(2)), static_cast<GXIndTexBiasSel>(A(3)),
                     static_cast<GXIndTexMtxID>(A(4)), static_cast<GXIndTexWrap>(A(5)), static_cast<GXIndTexWrap>(A(6)),
                     static_cast<GXBool>(A(7)), static_cast<GXBool>(A(8)), static_cast<GXIndTexAlphaSel>(A(9)));
    return leave();
}

H(GXSetIndTexCoordScale) {
    ENTER(GXSetIndTexCoordScale, false);
    GXSetIndTexCoordScale(static_cast<GXIndTexStageID>(A(0)), static_cast<GXIndTexScale>(A(1)),
                          static_cast<GXIndTexScale>(A(2)));
    return leave();
}

H(GXSetNumIndStages) {
    ENTER(GXSetNumIndStages, false);
    GXSetNumIndStages(static_cast<u8>(A(0)));
    return leave();
}

H(GXSetTevDirect) {
    ENTER(GXSetTevDirect, false);
    GXSetTevDirect(static_cast<GXTevStageID>(A(0)));
    return leave();
}

H(GXSetTevOp) {
    ENTER(GXSetTevOp, false);
    GXSetTevOp(static_cast<GXTevStageID>(A(0)), static_cast<GXTevMode>(A(1)));
    return leave();
}

H(GXSetTevColorIn) {
    ENTER(GXSetTevColorIn, false);
    GXSetTevColorIn(static_cast<GXTevStageID>(A(0)), static_cast<GXTevColorArg>(A(1)), static_cast<GXTevColorArg>(A(2)),
                    static_cast<GXTevColorArg>(A(3)), static_cast<GXTevColorArg>(A(4)));
    return leave();
}

H(GXSetTevAlphaIn) {
    ENTER(GXSetTevAlphaIn, false);
    GXSetTevAlphaIn(static_cast<GXTevStageID>(A(0)), static_cast<GXTevAlphaArg>(A(1)), static_cast<GXTevAlphaArg>(A(2)),
                    static_cast<GXTevAlphaArg>(A(3)), static_cast<GXTevAlphaArg>(A(4)));
    return leave();
}

H(GXSetTevColorOp) {
    ENTER(GXSetTevColorOp, false);
    GXSetTevColorOp(static_cast<GXTevStageID>(A(0)), static_cast<GXTevOp>(A(1)), static_cast<GXTevBias>(A(2)),
                    static_cast<GXTevScale>(A(3)), static_cast<GXBool>(A(4)), static_cast<GXTevRegID>(A(5)));
    return leave();
}

H(GXSetTevAlphaOp) {
    ENTER(GXSetTevAlphaOp, false);
    GXSetTevAlphaOp(static_cast<GXTevStageID>(A(0)), static_cast<GXTevOp>(A(1)), static_cast<GXTevBias>(A(2)),
                    static_cast<GXTevScale>(A(3)), static_cast<GXBool>(A(4)), static_cast<GXTevRegID>(A(5)));
    return leave();
}

/** Ends the film grain drawing that hook_film_grain saw begin. */
void film_grain_drawn(CPUState*, void*) {
    g_film_grain.drawing = false;
}

/** Filter on the game's film_grain_draw, which gives the grain's strength as the alpha of its TEV colours. */
bool hook_film_grain(CPUState* c) {
    g_film_grain.draws++;
    g_film_grain.drawing = hooks_after(c, film_grain_drawn, nullptr);
    return false;
}

H(GXSetTevColor) {
    ENTER(GXSetTevColor, false);
    GXColor color = read_color(A(1));
    if (g_film_grain.drawing)
        color.a = static_cast<u8>(std::lround(static_cast<float>(color.a) * g_film_grain.strength));
    GXSetTevColor(static_cast<GXTevRegID>(A(0)), color);
    return leave();
}

H(GXSetTevColorS10) {
    ENTER(GXSetTevColorS10, false);
    const u32 p = A(1);
    const GXColorS10 color{static_cast<s16>(mem_read16(c, p)), static_cast<s16>(mem_read16(c, p + 2)),
                           static_cast<s16>(mem_read16(c, p + 4)), static_cast<s16>(mem_read16(c, p + 6))};
    GXSetTevColorS10(static_cast<GXTevRegID>(A(0)), color);
    return leave();
}

H(GXSetTevKColor) {
    ENTER(GXSetTevKColor, false);
    GXSetTevKColor(static_cast<GXTevKColorID>(A(0)), read_color(A(1)));
    return leave();
}

H(GXSetTevKColorSel) {
    ENTER(GXSetTevKColorSel, false);
    GXSetTevKColorSel(static_cast<GXTevStageID>(A(0)), static_cast<GXTevKColorSel>(A(1)));
    return leave();
}

H(GXSetTevKAlphaSel) {
    ENTER(GXSetTevKAlphaSel, false);
    GXSetTevKAlphaSel(static_cast<GXTevStageID>(A(0)), static_cast<GXTevKAlphaSel>(A(1)));
    return leave();
}

H(GXSetTevSwapMode) {
    ENTER(GXSetTevSwapMode, false);
    GXSetTevSwapMode(static_cast<GXTevStageID>(A(0)), static_cast<GXTevSwapSel>(A(1)), static_cast<GXTevSwapSel>(A(2)));
    return leave();
}

H(GXSetTevSwapModeTable) {
    ENTER(GXSetTevSwapModeTable, false);
    GXSetTevSwapModeTable(static_cast<GXTevSwapSel>(A(0)), static_cast<GXTevColorChan>(A(1)),
                          static_cast<GXTevColorChan>(A(2)), static_cast<GXTevColorChan>(A(3)),
                          static_cast<GXTevColorChan>(A(4)));
    return leave();
}

H(GXSetAlphaCompare) {
    ENTER(GXSetAlphaCompare, false);
    GXSetAlphaCompare(static_cast<GXCompare>(A(0)), static_cast<u8>(A(1)), static_cast<GXAlphaOp>(A(2)),
                      static_cast<GXCompare>(A(3)), static_cast<u8>(A(4)));
    return leave();
}

H(GXSetZTexture) {
    ENTER(GXSetZTexture, false);
    GXSetZTexture(static_cast<GXZTexOp>(A(0)), static_cast<GXTexFmt>(A(1)), A(2));
    return leave();
}

H(GXSetTevOrder) {
    ENTER(GXSetTevOrder, false);
    GXSetTevOrder(static_cast<GXTevStageID>(A(0)), static_cast<GXTexCoordID>(A(1)), static_cast<GXTexMapID>(A(2)),
                  static_cast<GXChannelID>(A(3)));
    return leave();
}

H(GXSetNumTevStages) {
    ENTER(GXSetNumTevStages, false);
    GXSetNumTevStages(static_cast<u8>(A(0)));
    return leave();
}

H(GXSetFog) {
    ENTER(GXSetFog, false);
    GXSetFog(static_cast<GXFogType>(A(0)), F(0), F(1), F(2), F(3), read_color(A(1)));
    return leave();
}

H(GXSetBlendMode) {
    ENTER(GXSetBlendMode, false);
    GXSetBlendMode(static_cast<GXBlendMode>(A(0)), static_cast<GXBlendFactor>(A(1)), static_cast<GXBlendFactor>(A(2)),
                   static_cast<GXLogicOp>(A(3)));
    return leave();
}

H(GXSetColorUpdate) {
    ENTER(GXSetColorUpdate, false);
    GXSetColorUpdate(static_cast<GXBool>(A(0)));
    return leave();
}

H(GXSetAlphaUpdate) {
    ENTER(GXSetAlphaUpdate, false);
    GXSetAlphaUpdate(static_cast<GXBool>(A(0)));
    return leave();
}

H(GXSetZMode) {
    ENTER(GXSetZMode, false);
    GXSetZMode(static_cast<GXBool>(A(0)), static_cast<GXCompare>(A(1)), static_cast<GXBool>(A(2)));
    return leave();
}

H(GXSetZCompLoc) {
    ENTER(GXSetZCompLoc, false);
    GXSetZCompLoc(static_cast<GXBool>(A(0)));
    return leave();
}

H(GXSetPixelFmt) {
    ENTER(GXSetPixelFmt, false);
    GXSetPixelFmt(static_cast<GXPixelFmt>(A(0)), static_cast<GXZFmt16>(A(1)));
    return leave();
}

H(GXSetDither) {
    ENTER(GXSetDither, false);
    GXSetDither(static_cast<GXBool>(A(0)));
    return leave();
}

H(GXSetDstAlpha) {
    ENTER(GXSetDstAlpha, false);
    GXSetDstAlpha(static_cast<GXBool>(A(0)), static_cast<u8>(A(1)));
    return leave();
}

H(GXSetFieldMask) {
    ENTER(GXSetFieldMask, false);
    GXSetFieldMask(static_cast<GXBool>(A(0)), static_cast<GXBool>(A(1)));
    return leave();
}

H(GXSetFieldMode) {
    ENTER(GXSetFieldMode, false);
    GXSetFieldMode(static_cast<GXBool>(A(0)), static_cast<GXBool>(A(1)));
    return leave();
}

H(GXSetProjection) {
    ENTER(GXSetProjection, false);
    float m[4][4];
    read_floats(A(0), &m[0][0], 16);
    GXSetProjection(m, static_cast<GXProjectionType>(A(1)));
    return leave();
}

H(GXSetProjectionv) {
    ENTER(GXSetProjectionv, false);
    float p[7];
    read_floats(A(0), p, 7);
    GXSetProjectionv(p);
    return leave();
}

H(GXLoadPosMtxImm) {
    ENTER(GXLoadPosMtxImm, false);
    float m[3][4];
    read_floats(A(0), &m[0][0], 12);
    GXLoadPosMtxImm(m, A(1));
    return leave();
}

H(GXLoadNrmMtxImm) {
    ENTER(GXLoadNrmMtxImm, false);
    float m[3][4];
    read_floats(A(0), &m[0][0], 12);
    GXLoadNrmMtxImm(m, A(1));
    return leave();
}

H(GXSetCurrentMtx) {
    ENTER(GXSetCurrentMtx, false);
    GXSetCurrentMtx(A(0));
    return leave();
}

H(GXLoadTexMtxImm) {
    ENTER(GXLoadTexMtxImm, false);
    const GXTexMtxType type = static_cast<GXTexMtxType>(A(2));
    float m[3][4] = {};
    read_floats(A(0), &m[0][0], type == GX_MTX3x4 ? 12 : 8);
    GXLoadTexMtxImm(m, A(1), type);
    return leave();
}

H(GXSetViewport) {
    ENTER(GXSetViewport, false);
    for (u32 i = 0; i < 6; i++)
        g_vp[i] = F(i);
    g_vp_valid = true;
    apply_viewport();
    return leave();
}

H(GXSetIndTexOrder) {
    ENTER(GXSetIndTexOrder, false);
    const u32 coord = A(1) == 0xFF ? 0 : A(1) & 7;
    const u32 map = A(2) == 0xFF ? 0 : A(2) & 7;
    GXSetIndTexOrder(static_cast<GXIndTexStageID>(A(0)), static_cast<GXTexCoordID>(coord),
                     static_cast<GXTexMapID>(map));
    return leave();
}

H(GXSetIndTexMtx) {
    ENTER(GXSetIndTexMtx, false);
    const u32 id = A(0);
    const u32 index = id >= 1 && id <= 3 ? id - 1 : id >= 5 && id <= 7 ? id - 5 : id >= 9 && id <= 11 ? id - 9 : 0;
    float m[2][3];
    read_floats(A(1), &m[0][0], 6);
    GXSetIndTexMtx(static_cast<GXIndTexMtxID>(GX_ITM_0 + index), m, static_cast<s8>(A(2)));
    return leave();
}

H(GXLoadLightObjImm) {
    ENTER(GXLoadLightObjImm, false);
    const u32 obj = A(0);
    const u32 rgba = mem_read32(c, obj + g_layout.light_color);
    float f[12];
    for (u32 i = 0; i < 12; i++) {
        const u32 bits = mem_read32(c, obj + g_layout.light_params + 4 * i);
        std::memcpy(&f[i], &bits, sizeof bits);
    }
    GXLightObj light{};
    GXInitLightColor(&light, GXColor{static_cast<u8>(rgba >> 24), static_cast<u8>(rgba >> 16),
                                     static_cast<u8>(rgba >> 8), static_cast<u8>(rgba)});
    GXInitLightAttn(&light, f[0], f[1], f[2], f[3], f[4], f[5]);
    GXInitLightPos(&light, f[6], f[7], f[8]);
    GXInitLightDir(&light, -f[9], -f[10], -f[11]);
    GXLoadLightObjImm(&light, static_cast<GXLightID>(A(1)));
    return leave();
}

H(GXCallDisplayList) {
    ENTER(GXCallDisplayList, true);
    tripwire(c, "GXCallDisplayList");
    const u32 size = A(1);
    const u8* list = size && avail_at(A(0)) >= size ? host_at(A(0), size) : nullptr;
    if (list)
        GXCallDisplayList(list, size);
    else
        g_list_skipped++;
    return leave();
}

H(GXSetViewportJitter) {
    ENTER(GXSetViewportJitter, false);
    for (u32 i = 0; i < 6; i++)
        g_vp[i] = F(i);
    if (A(0) == 0)
        g_vp[1] -= 0.5f;
    g_vp_valid = true;
    apply_viewport();
    return leave();
}

/**
 * Answers GXGetProjectionv from Aurora's projection in by-name mode. The other modes let the game's function run,
 * compare the seven words it writes with Aurora's and count the call as enter does.
 */
H(GXGetProjectionv) {
    g_cpu = c;
    float p[7];
    GXGetProjectionv(p);
    std::memcpy(g_proj_expect, p, sizeof g_proj_expect);
    const u32 out = A(0);
    if (g_mode == Mode::ByName) {
        g_calls["GXGetProjectionv"]++;
        for (u32 i = 0; i < 7; i++)
            mem_write32(c, out + 4 * i, g_proj_expect[i]);
        c->pc = c->lr;
        return true;
    }
    if (from_outside(c) && !(is_replaced("GXGetProjectionv") && g_replaced_depth))
        g_calls["GXGetProjectionv"]++;
    g_proj_out = out;
    if (!hooks_after(c, projection_returned, nullptr))
        g_trap_failures++;
    return false;
}

H(GXSetScissor) {
    ENTER(GXSetScissor, false);
    GXSetScissor(A(0), A(1), A(2), A(3));
    return leave();
}

H(GXSetScissorBoxOffset) {
    ENTER(GXSetScissorBoxOffset, false);
    return leave();
}

H(GXSetClipMode) {
    ENTER(GXSetClipMode, false);
    GXSetClipMode(static_cast<GXClipMode>(A(0)));
    return leave();
}

static_assert(gx_shadow::kAuroraLoadViewportRender == GX_AURORA_LOAD_VIEWPORT_RENDER);
static_assert(gx_shadow::kAuroraLoadScissorRender == GX_AURORA_LOAD_SCISSOR_RENDER);
static_assert(gx_shadow::kAuroraLoadProjectionFull == GX_AURORA_LOAD_PROJECTION_FULL);
static_assert(gx_shadow::kAuroraSetPolygonOffset == GX2_SET_POLYGON_OFFSET);
static_assert(gx_shadow::kAuroraLoadArrayBase == GX_AURORA_LOAD_ARRAYBASE);
static_assert(gx_shadow::kAuroraDebugGroupPush == GX_AURORA_DEBUG_GROUP_PUSH);
static_assert(gx_shadow::kAuroraDebugGroupPop == GX_AURORA_DEBUG_GROUP_POP);
static_assert(gx_shadow::kAuroraDebugMarkerInsert == GX_AURORA_DEBUG_MARKER_INSERT);
static_assert(gx_shadow::kAuroraLoadTexObj == GX_AURORA_LOAD_TEXOBJ);
static_assert(gx_shadow::kAuroraLoadTlut == GX_AURORA_LOAD_TLUT);
static_assert(gx_shadow::kAuroraDestroyTexObj == GX_AURORA_DESTROY_TEXOBJ);
static_assert(gx_shadow::kAuroraDestroyTlut == GX_AURORA_DESTROY_TLUT);
static_assert(gx_shadow::kAuroraDestroyCopyTex == GX_AURORA_DESTROY_COPY_TEX);
static_assert(gx_shadow::kAuroraLoadCopySrc == GX_AURORA_LOAD_COPY_SRC);
static_assert(gx_shadow::kAuroraLoadCopyDst == GX_AURORA_LOAD_COPY_DST);
static_assert(gx_shadow::kAuroraLoadCopyDest == GX_AURORA_LOAD_COPY_DEST);
static_assert(gx_shadow::kAuroraSetTexImgPtr == GX_AURORA_SET_TEX_IMG_PTR);
static_assert(gx_shadow::kAuroraBeginOffscreen == GX_AURORA_BEGIN_OFFSCREEN);
static_assert(gx_shadow::kAuroraEndOffscreen == GX_AURORA_END_OFFSCREEN);
static_assert(gx_shadow::kAuroraLoadDispCopySrc == GX_AURORA_LOAD_DISP_COPY_SRC);
static_assert(gx_shadow::kAuroraDrawSized == GX_AURORA_DRAW_SIZED);
static_assert(gx_shadow::kAuroraDrawIndexed == GX_AURORA_DRAW_INDEXED);
static_assert(gx_shadow::kAuroraSetDrawsBlocking == GX_AURORA_SET_DRAWS_BLOCKING);
static_assert(gx_shadow::kAuroraReadbackCapturePeeks == GX_AURORA_READBACK_CAPTURE_PEEKS);
static_assert(gx_shadow::kAuroraReadbackCaptureCopies == GX_AURORA_READBACK_CAPTURE_COPIES);
static_assert(gx_shadow::kAuroraClear == GX_AURORA_CLEAR);
static_assert(gx_shadow::kAuroraLoadCopyPart == GX_AURORA_LOAD_COPY_PART);

constexpr const char* kInitHook = "GXInit";

/**
 * Names the by-name modes never replace: GXInit starts the library and its FIFO (Aurora's GXInit runs first instead);
 * GXSetMisc, GXLoadTlut, GXClearBoundingBox and GXSetZTexture have no Aurora counterpart that sends their registers;
 * the game's GXSetScissorBoxOffset sends its one register itself.
 */
const char* const kNeverReplaced[] = {
    "GXInit", "GXSetMisc", "GXLoadTlut", "GXClearBoundingBox", "GXSetScissorBoxOffset", "GXSetZTexture"};

/**
 * Reads an unsigned number setting. An empty value, leading space, a sign, trailing text or an overflow is reported and
 * gives fallback; a value above max is reported and gives max.
 */
u64 parse_setting(const char* name, u64 fallback, u64 max) {
    const char* text = std::getenv(name);
    if (!text)
        return fallback;
    char* end = nullptr;
    errno = 0;
    const u64 value = std::strtoull(text, &end, 0);
    if (!*text || !(*text >= '0' && *text <= '9') || *end || errno) {
        std::fprintf(stderr, "[gx] %s=%s is not a number; using %" PRIu64 "\n", name, text, fallback);
        return fallback;
    }
    if (value > max) {
        std::fprintf(stderr, "[gx] %s=%s is above %" PRIu64 "; using %" PRIu64 "\n", name, text, max, max);
        return max;
    }
    return value;
}

struct HookDef {
    const char* name;
    HookFilterFn fn;
};

#define DEF(name) {#name, h_##name}

const HookDef kHooks[] = {
    DEF(GXInit),
    DEF(GXBegin),
    DEF(GXClearVtxDesc),
    DEF(GXSetVtxDesc),
    DEF(GXSetVtxAttrFmt),
    DEF(GXSetVtxAttrFmtv),
    DEF(GXSetArray),
    DEF(GXInvalidateVtxCache),
    DEF(GXSetTexCoordGen2),
    DEF(GXSetNumTexGens),
    DEF(GXEnableTexOffsets),
    DEF(GXSetLineWidth),
    DEF(GXSetPointSize),
    DEF(GXSetCullMode),
    DEF(GXSetCoPlanar),
    DEF(GXSetMisc),
    DEF(GXFlush),
    DEF(GXPixModeSync),
    DEF(GXSetDispCopySrc),
    DEF(GXSetTexCopySrc),
    DEF(GXSetDispCopyDst),
    DEF(GXSetTexCopyDst),
    DEF(GXSetDispCopyFrame2Field),
    DEF(GXSetCopyClamp),
    DEF(GXSetDispCopyYScale),
    DEF(GXSetCopyClear),
    DEF(GXSetDispCopyGamma),
    DEF(GXCopyDisp),
    DEF(GXCopyTex),
    DEF(GXClearBoundingBox),
    DEF(GXSetChanAmbColor),
    DEF(GXSetChanMatColor),
    DEF(GXSetNumChans),
    DEF(GXSetChanCtrl),
    DEF(GXLoadTexObj),
    DEF(GXLoadTexObjPreLoaded),
    DEF(GXLoadTlut),
    DEF(GXSetTexCoordScaleManually),
    DEF(GXSetTexCoordBias),
    DEF(GXSetCopyFilter),
    DEF(GXSetFogRangeAdj),
    DEF(GXInvalidateTexAll),
    DEF(GXSetTevIndirect),
    DEF(GXSetIndTexCoordScale),
    DEF(GXSetNumIndStages),
    DEF(GXSetTevDirect),
    DEF(GXSetTevOp),
    DEF(GXSetTevColorIn),
    DEF(GXSetTevAlphaIn),
    DEF(GXSetTevColorOp),
    DEF(GXSetTevAlphaOp),
    DEF(GXSetTevColor),
    DEF(GXSetTevColorS10),
    DEF(GXSetTevKColor),
    DEF(GXSetTevKColorSel),
    DEF(GXSetTevKAlphaSel),
    DEF(GXSetTevSwapMode),
    DEF(GXSetTevSwapModeTable),
    DEF(GXSetAlphaCompare),
    DEF(GXSetZTexture),
    DEF(GXSetTevOrder),
    DEF(GXSetNumTevStages),
    DEF(GXSetFog),
    DEF(GXSetBlendMode),
    DEF(GXSetColorUpdate),
    DEF(GXSetAlphaUpdate),
    DEF(GXSetZMode),
    DEF(GXSetZCompLoc),
    DEF(GXSetPixelFmt),
    DEF(GXSetDither),
    DEF(GXSetDstAlpha),
    DEF(GXSetFieldMask),
    DEF(GXSetFieldMode),
    DEF(GXSetProjection),
    DEF(GXSetProjectionv),
    DEF(GXLoadPosMtxImm),
    DEF(GXLoadNrmMtxImm),
    DEF(GXSetCurrentMtx),
    DEF(GXLoadTexMtxImm),
    DEF(GXSetViewport),
    DEF(GXSetViewportJitter),
    DEF(GXSetIndTexOrder),
    DEF(GXSetIndTexMtx),
    DEF(GXLoadLightObjImm),
    DEF(GXCallDisplayList),
    DEF(GXGetProjectionv),
    DEF(GXSetScissor),
    DEF(GXSetScissorBoxOffset),
    DEF(GXSetClipMode),
};

/** Sums counters keyed by name pointers into one entry per name, ordered by name. */
std::map<std::string, u64> by_name(const std::unordered_map<const char*, u64>& counts) {
    std::map<std::string, u64> out;
    for (const auto& [name, n] : counts)
        out[name] += n;
    return out;
}

/**
 * Drops replace-list entries that are not hooks or that the by-name modes never replace, reporting each. Returns the
 * number of entries left.
 */
size_t check_replace_list() {
    for (auto it = g_layout.replace.begin(); it != g_layout.replace.end();) {
        bool hook = false;
        for (const HookDef& def : kHooks)
            hook = hook || *it == def.name;
        bool never = false;
        for (const char* name : kNeverReplaced)
            never = never || *it == name;
        if (!hook || never) {
            std::fprintf(stderr, "[gx] byname_replace names %s, which %s; not replaced\n", it->c_str(),
                         hook ? "the by-name modes never replace" : "is not a hook");
            it = g_layout.replace.erase(it);
        } else {
            ++it;
        }
    }
    return g_layout.replace.size();
}

/** Loads the layout and the verified map. Returns false after reporting the problem. */
bool load_files(const char* verified_map_path, const char* layout_path, std::map<std::string, uint32_t>* verified) {
    std::string error;
    if (!gx_layout::load(layout_path, &g_layout, &error)) {
        std::fprintf(stderr, "[gx] %s\n", error.c_str());
        return false;
    }
    if (!gx_layout::load_addresses(verified_map_path, verified)) {
        std::fprintf(stderr, "[gx] cannot read the verified map %s\n", verified_map_path);
        return false;
    }
    g_palettes.clear();
    if (!g_layout.has_tlutobj_register)
        std::fprintf(stderr,
                     "[gx] the layout has no tlutobj_register; colour-index textures get Aurora's TLUT register\n");
    return true;
}

/** Registers one hook, sorting it into the refused, missing or clashing lists when it cannot be. */
bool register_hook(const SymMap* map, const std::map<std::string, uint32_t>& verified, const HookDef& hook) {
    const auto known = verified.find(hook.name);
    const u32 address = sym_map_address_of(map, hook.name);
    if (known == verified.end() || (address && address != known->second))
        g_refused.emplace_back(hook.name);
    else if (!address)
        g_missing.emplace_back(hook.name);
    else if (hooks_has_handler(address))
        g_clashes.emplace_back(hook.name);
    else if (hooks_filter(map, hook.name, hook.fn)) {
        g_hooked++;
        g_hooked_names.emplace(hook.name);
        return true;
    } else
        g_missing.emplace_back(hook.name);
    return false;
}

/** Records the start address of every replaced name in the symbol map, for the pipe-store origin count. */
void note_replaced_starts(const SymMap* map) {
    g_map = map;
    g_replaced_starts.clear();
    for (const HookDef& def : kHooks)
        if (g_layout.replace.count(def.name))
            if (const u32 address = sym_map_address_of(map, def.name))
                g_replaced_starts.emplace(address, def.name);
}

/**
 * Runs at each native GXSetDrawSync and GXDrawDone, whose game code would send the dirty state when a dirty-flag word
 * is set, and GXAbortFrame, whose game code clears it.
 */
void sync_entered(CPUState* c, const char* name) {
    tripwire(c, name);
}

/**
 * Registers the native synchronisation and FIFO replacements through the verified map. Returns false, after reporting
 * the problem, when the layout has no FIFO object keys, when GXBegin or GXCallDisplayList is not replaced (their game
 * code reads state that the replaced functions no longer keep), or unless every name could be hooked.
 */
bool register_sync_hooks(const SymMap* map, const std::map<std::string, uint32_t>& verified) {
    if (!g_layout.has_fifo) {
        std::fprintf(stderr, "[gx] the layout has no FIFO object keys; the by-name mode needs them\n");
        return false;
    }
    for (const char* name : {"GXBegin", "GXCallDisplayList"})
        if (!g_layout.replace.count(name)) {
            std::fprintf(stderr,
                         "[gx] %s is not replaced; its game code reads state that the replaced functions do not "
                         "keep\n",
                         name);
            return false;
        }
    const GxSyncFifoLayout fifo = {g_layout.fifo_object_size, g_layout.fifo_base,  g_layout.fifo_size,
                                   g_layout.fifo_read,        g_layout.fifo_write, g_layout.fifo_count};
    if (!gx_sync_init(map, &fifo))
        return false;
    u32 count = 0;
    const GxSyncHook* hooks = gx_sync_hooks(&count);
    bool all = true;
    for (u32 i = 0; i < count; i++) {
        const auto known = verified.find(hooks[i].name);
        const u32 address = sym_map_address_of(map, hooks[i].name);
        const char* problem = nullptr;
        if (known == verified.end() || (address && address != known->second))
            problem = "is not in the verified map at the address of the symbol map";
        else if (!address)
            problem = "is not in the symbol map";
        else if (hooks_has_handler(address))
            problem = "already has a handler";
        else if (!hooks_filter(map, hooks[i].name, hooks[i].fn))
            problem = "could not be hooked";
        if (problem) {
            std::fprintf(stderr, "[gx] %s %s; the by-name mode needs it\n", hooks[i].name, problem);
            all = false;
        }
    }
    gx_sync_set_check(sync_entered);
    return all;
}

/** Counts a texture cache invalidation, after which every texture is hashed again at its next load. */
void texture_cache_invalidated(CPUState*) {
    g_tex_invalidations++;
}

/**
 * Observes GXInvalidateTexAll when it is in the verified map at the symbol map's address and has no other handler;
 * otherwise reports that rewritten textures are found once per frame only.
 */
void observe_texture_invalidation(const SymMap* map, const std::map<std::string, uint32_t>& verified) {
    const char* name = "GXInvalidateTexAll";
    const auto known = verified.find(name);
    const u32 address = sym_map_address_of(map, name);
    if (known == verified.end() || !address || address != known->second || hooks_has_handler(address) ||
        !hooks_observe(map, name, texture_cache_invalidated))
        std::fprintf(stderr, "[gx] %s is not observed; a texture rewritten within a frame is found at the next frame\n",
                     name);
}

/**
 * By-name mode: hooks the game's GXLoadTlut, which still runs, to record each palette it loads. Does nothing without
 * the layout key; a hook that cannot be set is listed with the other unhooked names.
 */
void observe_palette_loads(const SymMap* map, const std::map<std::string, uint32_t>& verified) {
    if (g_layout.has_tlutobj_register)
        register_hook(map, verified, {"GXLoadTlut", h_GXLoadTlut});
}

/** Prints the names that could not be hooked. */
void report_unhooked() {
    for (const std::string& name : g_refused)
        std::fprintf(stderr, "[gx] %s is not in the verified map at the address of the symbol map; not hooked\n",
                     name.c_str());
    for (const std::string& name : g_clashes)
        std::fprintf(stderr, "[gx] %s already has a handler; not hooked\n", name.c_str());
    for (const std::string& name : g_missing)
        std::fprintf(stderr, "[gx] %s is not in the symbol map; not hooked\n", name.c_str());
}

/** Hooks film_grain_draw when it is in the verified map at the symbol map's address and has no other handler. */
void scale_film_grain(const SymMap* map, const std::map<std::string, uint32_t>& verified) {
    const char* name = "film_grain_draw";
    const auto known = verified.find(name);
    const u32 address = sym_map_address_of(map, name);
    if (known == verified.end() || address != known->second || hooks_has_handler(address) ||
        !hooks_filter(map, name, hook_film_grain))
        std::fprintf(stderr,
                     "[gx] %s is not in the verified map or cannot be hooked; the film grain keeps its "
                     "strength\n",
                     name);
}

} // namespace

bool gx_byname_pipe(const u8* data, u32 size) {
    if (g_mode != Mode::ByName)
        return false;
    if (g_store_origin_byname)
        note_store_origin();
    to_aurora(data, size);
    return true;
}

void gx_byname_buffer_consumed(void) {
    if (g_mode != Mode::ByName)
        return;
    if (g_vtx_open) {
        g_sent_held = true;
        g_sent_holds++;
    } else {
        decode_sent();
    }
    g_sent_cursor = 0;
}

int gx_hooks_copy_read_back(CPUState* cpu, const void* dest, const u8* tiles, u32 row_bytes, u32 rows, u32 stride_bytes,
                            u32 packed_bytes) {
    g_cpu = cpu;
    const u32 phys = host_to_phys(dest);
    if (phys == 0xFFFFFFFFu)
        return GX_READ_BACK_REFUSED;
    const u32 recorded = recorded_row_stride(phys);
    const u32 stride = gx_copies::read_back_stride(stride_bytes, recorded, packed_bytes ? packed_bytes : row_bytes);
    const u64 need = gx_copies::read_back_span(rows, row_bytes, stride);
    if (need == 0 || need > avail_at(phys))
        return GX_READ_BACK_REFUSED;
    const u32 covered = g_copies.covered(phys);
    const bool fingerprinted = covered && avail_at(phys) >= covered;
    if (fingerprinted && g_copies.rewritten(phys, host_at(phys, covered))) {
        return GX_READ_BACK_REWRITTEN;
    }
    u8* out = host_at(phys, static_cast<u32>(need));
    for (u32 row = 0; row < rows; row++)
        std::memcpy(out + static_cast<size_t>(row) * stride, tiles + static_cast<size_t>(row) * row_bytes, row_bytes);
    if (fingerprinted && recorded == stride && need <= covered)
        g_copies.written_back(phys, host_at(phys, covered));
    return GX_READ_BACK_WRITTEN;
}

bool gx_byname_draw_open(void) {
    return g_mode == Mode::ByName && g_vtx_open;
}

bool gx_layout_render_mode(const char* layout_path, u32* tv_mode, u32* fb_width, u32* efb_height) {
    uint32_t tv = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::string error;
    if (!gx_layout::load_render_mode(layout_path, &tv, &width, &height, &error)) {
        std::fprintf(stderr, "[vi] %s\n", error.c_str());
        return false;
    }
    *tv_mode = tv;
    *fb_width = width;
    *efb_height = height;
    return true;
}

bool gx_byname_requested(bool fallback) {
    const char* text = std::getenv("THAWMERE_GX_BYNAME");
    if (!text || !*text)
        return fallback;
    if (std::strcmp(text, "0") == 0)
        return false;
    if (std::strcmp(text, "1") == 0)
        return true;
    std::fprintf(stderr, "[gx] THAWMERE_GX_BYNAME=%s is not 0 or 1; the by-name mode is %s\n", text,
                 fallback ? "on" : "off");
    return fallback;
}

bool gx_byname_active(void) {
    return g_mode == Mode::ByName;
}

bool gx_byname_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path) {
    g_cpu = cpu;
    std::map<std::string, uint32_t> verified;
    if (!load_files(verified_map_path, layout_path, &verified))
        return false;
    g_mode = Mode::ByName;
    g_store_origin_byname = parse_setting("THAWMERE_GX_STORE_ORIGIN", 0, 1) == 1;
    check_replace_list();
    if (g_layout.replace.count("GXBegin") && !g_layout.has_dirty_state) {
        std::fprintf(stderr, "[gx] byname_replace lists GXBegin, which needs the layout key dirty_state\n");
        return false;
    }
    u32 replaced = 0;
    bool init_hooked = false;
    for (const HookDef& hook : kHooks) {
        const bool init = std::strcmp(hook.name, kInitHook) == 0;
        const bool listed = g_layout.replace.count(hook.name) != 0;
        if (!listed && !init)
            continue;
        g_table_size += listed ? 1u : 0u;
        const bool hooked = register_hook(map, verified, hook);
        if (hooked && listed)
            replaced++;
        init_hooked = init_hooked || (hooked && init);
    }
    if (!init_hooked) {
        std::fprintf(stderr,
                     "[gx] %s cannot be hooked (not in the verified map at the mapped address, missing or already "
                     "hooked); the by-name mode needs it to start Aurora's state\n",
                     kInitHook);
        return false;
    }
    for (const std::vector<std::string>* unhooked : {&g_refused, &g_missing, &g_clashes})
        for (const std::string& name : *unhooked)
            g_layout.replace.erase(name);
    note_replaced_starts(map);
    if (!register_sync_hooks(map, verified))
        return false;
    observe_texture_invalidation(map, verified);
    observe_palette_loads(map, verified);
    scale_film_grain(map, verified);
    gxfifo_sink_only();
    std::printf("[gx] by-name mode, %u of %u listed GX functions replaced, GXInit hooked to start Aurora's GX state\n",
                replaced, g_table_size);
    report_unhooked();
    return true;
}

namespace {

/**
 * Check mode: keeps the bytes of a synchronisation function, which hold the game's own dirty state, out of Aurora's
 * stream, as the by-name mode does.
 */
void keep_sync_out(CPUState* c) {
    if (from_outside(c) && !g_replaced_depth)
        begin_replaced(c);
}

/** keep_sync_out as a filter that lets the game's function run. */
bool abort_frame_kept_out(CPUState* c) {
    keep_sync_out(c);
    return false;
}

/**
 * Has the check mode keep out GXSetDrawSync and GXAbortFrame; GXDrawDone sends nothing in this mode, which replaces it.
 * Returns false after reporting that GXAbortFrame cannot be hooked.
 */
bool register_check_sync(const SymMap* map, const std::map<std::string, uint32_t>& verified) {
    gx_hooks_on_draw_sync(keep_sync_out);
    const auto known = verified.find("GXAbortFrame");
    if (known != verified.end() && sym_map_address_of(map, "GXAbortFrame") == known->second &&
        hooks_filter(map, "GXAbortFrame", abort_frame_kept_out))
        return true;
    std::fprintf(stderr, "[gx] GXAbortFrame cannot be hooked; the by-name check needs it\n");
    return false;
}

/** Hooks every table entry for the shadow and check modes. Returns false when GXInit cannot be hooked. */
bool register_shadow_hooks(const SymMap* map, const std::map<std::string, uint32_t>& verified) {
    g_table_size = static_cast<u32>(sizeof kHooks / sizeof kHooks[0]);
    const std::set<std::string> omitted = gx_layout::split_names(std::getenv("THAWMERE_GX_OMIT"));
    for (const std::string& name : omitted) {
        bool known = false;
        for (const HookDef& hook : kHooks)
            known = known || name == hook.name;
        if (!known)
            std::fprintf(stderr, "[gx] THAWMERE_GX_OMIT names %s, which is not a hook; ignored\n", name.c_str());
    }
    bool init_hooked = false;
    for (const HookDef& hook : kHooks) {
        if (omitted.count(hook.name))
            g_omitted.emplace_back(hook.name);
        else if (register_hook(map, verified, hook))
            init_hooked = init_hooked || std::strcmp(hook.name, kInitHook) == 0;
        if (std::strcmp(hook.name, kInitHook) == 0 && !init_hooked) {
            std::fprintf(stderr,
                         "[gx] %s cannot be hooked (left out, not in the verified map at the mapped address, "
                         "missing or already hooked); shadow mode needs it to start Aurora's state\n",
                         kInitHook);
            return false;
        }
    }
    return true;
}

} // namespace

bool gx_shadow_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path) {
    g_cpu = cpu;
    std::map<std::string, uint32_t> verified;
    if (!load_files(verified_map_path, layout_path, &verified))
        return false;
    if (gx_byname_requested(false)) {
        g_mode = Mode::Check;
        check_replace_list();
        aurora::gx::fifo::init();
    }
    if (!register_shadow_hooks(map, verified))
        return false;
    for (const std::vector<std::string>* unhooked : {&g_omitted, &g_refused, &g_missing, &g_clashes})
        for (const std::string& name : *unhooked)
            g_layout.replace.erase(name);
    if (g_mode == Mode::Check) {
        note_replaced_starts(map);
        if (!register_check_sync(map, verified))
            return false;
    }
    g_dump_at = parse_setting("THAWMERE_GX_DUMP_AT", 0, UINT64_MAX);
    g_dump_count = static_cast<u32>(parse_setting("THAWMERE_GX_DUMP_COUNT", 60, 1000000));
    gxfifo_enable(on_pipe, nullptr);
    std::printf("[gx] %s mode, %u of %u GX functions hooked", g_mode == Mode::Check ? "by-name check" : "shadow",
                g_hooked, g_table_size);
    if (!g_refused.empty() || !g_clashes.empty() || !g_missing.empty() || !g_omitted.empty())
        std::printf(" (%zu not in the verified map at the mapped address, %zu already hooked elsewhere, %zu not in the "
                    "symbol map, %zu left "
                    "out by THAWMERE_GX_OMIT)",
                    g_refused.size(), g_clashes.size(), g_missing.size(), g_omitted.size());
    if (g_mode == Mode::Check)
        std::printf(", %zu replaced by name", g_layout.replace.size());
    std::printf("\n");
    report_unhooked();
    return true;
}

namespace {

/** Prints the vertex-count, origin and projection counters of the by-name modes. */
void report_byname_checks() {
    std::printf("vertices      : %" PRIu64 " Aurora GXBegin closed at the vertex byte count, %" PRIu64
                " with no vertex bytes, %" PRIu64 " still open at the next call, %" PRIu64
                " of 65535 vertices (sent as sized draws); %" PRIu64
                " sized from the CP registers sent to Aurora, %" PRIu64 " where Aurora's API state differs, %" PRIu64
                " from the API state (decode held or stopped; %" PRIu64
                " buffer drains inside a draw, after which the API state sizes every draw, %" PRIu64
                " decodes stopped at an unknown command, %" PRIu64 " at a cut-off command)",
                g_begin_closed, g_begin_empty, g_begin_short, g_begin_auto, g_begin_decoded, g_begin_api_differs,
                g_begin_decode_stalled, g_sent_holds, g_sent_unknown, g_sent_truncated);
    if (g_mode == Mode::Check)
        std::printf("; %" PRIu64 " sizes compared with the game's vertex registers, %" PRIu64 " differ",
                    g_begin_size_checked, g_begin_size_mismatch);
    if (g_mode == Mode::ByName && !g_store_origin_byname) {
        std::printf("\nstore origin  : not counted (THAWMERE_GX_STORE_ORIGIN=1 counts it)\n");
        return;
    }
    std::printf("\nstore origin  : %" PRIu64 " pipe stores checked, from inside replaced functions:", g_stores_checked);
    u64 inside = 0;
    for (const auto& [name, n] : g_stores_in_replaced) {
        std::printf(" %s=%" PRIu64, name.c_str(), n);
        inside += n;
    }
    std::printf(" (%" PRIu64 " in all)\n", inside);
}

/** Prints the palette registers sent and the palette and texture loads that could not be followed. */
void report_palettes() {
    std::printf("TLUT registers: %" PRIu64 " sent from recorded palettes, %" PRIu64
                " colour-index loads without one, %" PRIu64 " palette loads whose return could not be trapped, %" PRIu64
                " texture loads into a map that does not exist\n",
                g_tlut_sent, g_tlut_unresolved, g_tlut_untrapped, g_tex_bad_maps);
}

} // namespace

void gx_shadow_report(void) {
    if (!g_hooked)
        return;
    if (g_mode == Mode::ByName) {
        std::printf("\nGX (by name)  :");
        for (const auto& [name, n] : by_name(g_calls))
            if (name != kInitHook)
                std::printf(" %s=%" PRIu64, name.c_str(), n);
        std::printf("\n");
        report_byname_checks();
        gx_sync_report();
        report_palettes();
        std::printf("copies        : %" PRIu64 " texture copies sized from their source, %" PRIu64
                    " with a declared width other than the written one; %zu in force, %" PRIu64
                    " dropped after their memory was rewritten, %" PRIu64
                    " written into a larger copy at their address, %" PRIu64
                    " written into their place in a texture loaded before, %" PRIu64
                    " replacing one of another row stride\n",
                    g_copy_resized, g_copy_width_differs, g_copies.size(), g_copies_dropped, g_copies_composed,
                    g_copies_placed, g_copies_restrided);
        std::printf("textures      : %" PRIu64 " loads, %zu identities, %" PRIu64 " hashes, %" PRIu64
                    " rewritten, %" PRIu64 " unresolved, %" PRIu64 " texture cache invalidations (%" PRIu64
                    " loads after one found the sampled texels unchanged)\n",
                    g_tex_loads, g_tex_ids.size(), g_tex_hashes, g_tex_rewrites, g_tex_unresolved, g_tex_invalidations,
                    g_tex_rechecks);
        std::printf("film grain    : drawn %" PRIu64 " times, strength %.0f%%\n", g_film_grain.draws,
                    static_cast<double>(g_film_grain.strength) * 100.0);
        std::printf("tripwire      : %" PRIu64 " times a guest dirty flag was found set (%s)\n", g_trip_hits,
                    g_layout.has_dirty_state
                        ? "checked at GXBegin, GXFlush, GXCallDisplayList, GXSetDrawSync, GXDrawDone, GXAbortFrame"
                        : "off: no dirty_state in the layout");
        return;
    }
    finish_call();
    if (g_mode == Mode::Check) {
        std::printf("\nGX (check)    : replaced by name:");
        for (const std::string& name : g_layout.replace)
            std::printf(" %s", name.c_str());
        std::printf("; %" PRIu64 " replaced calls from inside the GX library, %" PRIu64
                    " calls whose return could not be trapped\n",
                    g_inner_replaced, g_trap_failures);
        report_byname_checks();
    }
    const std::map<std::string, u64> calls_by_name = by_name(g_calls);
    u64 calls = 0;
    for (const auto& [name, n] : calls_by_name)
        calls += n;
    std::printf("\nGX (shadow)   : %" PRIu64 " top-level calls to %zu functions, %" PRIu64 " display copies\n", calls,
                calls_by_name.size(), g_frame);
    std::printf("calls         :");
    for (const auto& [name, n] : calls_by_name)
        std::printf(" %s=%" PRIu64, name.c_str(), n);
    std::printf("\nhooked, not called from outside the GX library:");
    for (const HookDef& def : kHooks)
        if (g_hooked_names.count(def.name) && !calls_by_name.count(def.name))
            std::printf(" %s", def.name);
    std::printf("\n");
    std::printf("parse         : %" PRIu64 " draw header mismatches, %" PRIu64 " unknown game commands, %" PRIu64
                " unknown Aurora commands, %" PRIu64 "/%" PRIu64 " truncated game/Aurora\n",
                g_draw_header_mismatch, g_unknown_game, g_unknown_aurora, g_truncated_game, g_truncated_aurora);
    std::printf("textures      : %" PRIu64 " loads, %zu identities, %" PRIu64 " hashes, %" PRIu64 " rewritten, %" PRIu64
                " unresolved, %zu copies in force (%" PRIu64 " dropped after their memory was rewritten), %" PRIu64
                " copies sized from their source (%" PRIu64 " with a declared width other than the written one)\n",
                g_tex_loads, g_tex_ids.size(), g_tex_hashes, g_tex_rewrites, g_tex_unresolved, g_copies.size(),
                g_copies_dropped, g_copy_resized, g_copy_width_differs);
    std::printf("skipped       : %" PRIu64 " display-list calls (no host memory)\n", g_list_skipped);
    report_palettes();
    std::printf("projection    : %" PRIu64 " GXGetProjectionv results compared with Aurora's, %" PRIu64 " differ\n",
                g_proj_checked, g_proj_mismatch);
    std::printf("vertex format : %" PRIu64
                " CP vertex descriptor/VAT writes stored from inside the GX library, %" PRIu64
                " from outside it, %" PRIu64 " inside display lists; %" PRIu64
                " game bytes parsed after a call's first draw header, %" PRIu64 " copies there not compared",
                g_vtxfmt_library, g_vtxfmt_outside, g_vtxfmt_lists, g_after_draw_bytes, g_after_draw_copies_unchecked);
    for (const u32 pc : g_vtxfmt_outside_pcs)
        std::printf(" %08x", pc);
    std::printf("\n");
    if (g_mode == Mode::Shadow)
        std::printf("returns       : %" PRIu64 " calls whose return could not be trapped\n", g_trap_failures);
    std::printf("pipe bytes    :");
    for (const auto& [name, n] : by_name(g_pipe_bytes))
        std::printf(" %s=%" PRIu64, name.c_str(), n);
    std::printf("\n");
    g_cmp.report();
}

namespace {

/** Moves one block of a state for Aurora; user is the StateIo. */
void state_value(void* user, void* data, std::size_t size) {
    state_bytes(static_cast<StateIo*>(user), data, size);
}

/** Returns the guest address of a host pointer for Aurora; one outside guest memory has none. */
std::uint32_t state_to_guest(void*, const void* host) {
    return host_to_phys(host);
}

/** Returns the host pointer of a guest address of a state, or nullptr and a failed load for one outside RAM. */
const void* state_to_host(void* user, std::uint32_t address) {
    const u8* host = avail_at(address) ? host_at(address, 1) : nullptr;
    if (!host)
        state_fail(static_cast<StateIo*>(user));
    return host;
}

/** Moves the palettes recorded by name. */
void palettes_state(StateIo* io) {
    u32 count = static_cast<u32>(g_palettes.size());
    STATE_VALUE(io, count);
    if (!state_loading(io)) {
        for (auto [name, value] : std::map<u32, u32>(g_palettes.begin(), g_palettes.end())) {
            u32 pair[2] = {name, value};
            STATE_VALUE(io, pair);
        }
        return;
    }
    g_palettes.clear();
    for (u32 i = 0; i < count && state_ok(io); i++) {
        u32 pair[2] = {};
        STATE_VALUE(io, pair);
        g_palettes[pair[0]] = pair[1];
    }
}

/** Moves the valid flags of a register file as bytes. */
template <std::size_t N> void valid_state(StateIo* io, std::bitset<N>& valid) {
    std::array<u8, N> flags{};
    for (std::size_t i = 0; i < N; i++)
        flags[i] = valid[i];
    STATE_VALUE(io, flags);
    for (std::size_t i = 0; i < N; i++)
        valid[i] = flags[i] != 0;
}

/** Moves the registers decoded from the commands sent to Aurora. */
void sent_file_state(StateIo* io) {
    gx_shadow::RegFile& file = g_sent_file;
    STATE_VALUE(io, file.bp);
    STATE_VALUE(io, file.cp);
    STATE_VALUE(io, file.xf);
    valid_state(io, file.bp_valid);
    valid_state(io, file.cp_valid);
    valid_state(io, file.xf_valid);
    STATE_VALUE(io, file.bp_mask);
    STATE_VALUE(io, file.ext_copy_dst);
    STATE_VALUE(io, file.ext_dst_width);
    STATE_VALUE(io, file.ext_dst_height);
    STATE_VALUE(io, file.ext_dst_format);
    STATE_VALUE(io, file.ext_copy_dest);
    STATE_VALUE(io, file.ext_dest);
}

} // namespace

void gx_hooks_set_film_grain(float strength) {
    g_film_grain.strength = std::clamp(strength, 0.f, 1.f);
}

bool gx_hooks_busy(void) {
    return g_mode != Mode::ByName || g_vtx_open || g_in_begin || g_sent_held || aurora::gx::fifo::command_open();
}

void gx_hooks_state(CPUState* cpu, StateIo* io) {
    g_cpu = cpu;
    state_begin(io, "gx-names", 1);
    palettes_state(io);
    STATE_VALUE(io, g_copy_src_width);
    STATE_VALUE(io, g_copy_src_height);
    STATE_VALUE(io, g_copy_src_valid);
    STATE_VALUE(io, g_copy_format);
    STATE_VALUE(io, g_copy_box);
    STATE_VALUE(io, g_copy_dst_valid);
    STATE_VALUE(io, g_copy_dst_width);
    STATE_VALUE(io, g_vp);
    STATE_VALUE(io, g_vp_valid);
    STATE_VALUE(io, g_zscale);
    STATE_VALUE(io, g_zoffset);
    STATE_VALUE(io, g_z_valid);
    sent_file_state(io);
    state_end(io);
    state_begin(io, "aurora-gx", aurora::gx::recomp::StateVersion);
    if (state_ok(io) &&
        !aurora::gx::recomp::transfer_state({state_loading(io), io, state_value, state_to_guest, state_to_host}))
        state_fail(io);
    state_end(io);
    if (state_loading(io) && state_ok(io)) {
        g_copies = {};
        g_textures = {};
        g_tex_versions.clear();
        g_sent_cursor = 0;
    }
}
