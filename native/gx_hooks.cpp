// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from native/gx_aurora.cpp of the chainbound project at 7736b91 (same author, GPL-3.0-or-later): the shadow
// path only, with the game-specific constants moved to a private layout file and the hook table limited to names
// in the verified map.
#include "gx_hooks.h"

#include "gx_layout.hpp"
#include "gx_shadow.hpp"

extern "C" {
#include "gxfifo.h"
#include "hooks.h"
#include "timers.h"
}

#include <dolphin/gx.h>

#include "gfx/texture.hpp"
#include "gx/fifo.hpp"
#include "gx/recomp.hpp"

#include <xxhash.h>

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

constexpr float kZMax = 16777215.0f;
constexpr int kKept = -2;

enum class Mode { Shadow, Check, ByName };

Mode g_mode = Mode::Shadow;
gx_layout::Layout g_layout;
std::unordered_map<const char*, int> g_replace_cache;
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
u32 g_table_size;

std::vector<u8> g_game;
gx_shadow::RegFile g_game_file;
gx_shadow::RegFile g_aurora_file;
gx_shadow::Comparator g_cmp;
u64 g_draw_header_mismatch;
u64 g_unknown_game;
u64 g_unknown_aurora;
u64 g_truncated_game;
u64 g_truncated_aurora;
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
    u32 version = 0;
};
std::map<TexKey, u32> g_tex_ids;
std::map<u32, TexVersion> g_tex_versions;
std::set<u32> g_copy_dests;
u64 g_tex_loads;
u64 g_tex_hashes;
u64 g_tex_rewrites;
u64 g_list_skipped;
u64 g_light_skipped;
u64 g_tex_unresolved;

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

/** Ends an open Aurora GXBegin. */
void close_begin() {
    if (g_in_begin) {
        GXEnd();
        g_in_begin = false;
    }
}

/**
 * Returns the value a replaced function's game code stores at the layout's bp_sent_not halfword (0 or 1, -1 for none),
 * or kKept when the by-name modes keep the game's function for this name.
 */
int replace_flag(const char* name) {
    if (g_mode == Mode::Shadow)
        return kKept;
    const auto cached = g_replace_cache.find(name);
    if (cached != g_replace_cache.end())
        return cached->second;
    const auto listed = g_layout.replace.find(name);
    const int flag = listed == g_layout.replace.end() ? kKept : listed->second;
    g_replace_cache.emplace(name, flag);
    return flag;
}

/**
 * Receives one write-gather pipe store of the game. In the check mode, bytes outside replaced calls also go to Aurora.
 */
void on_pipe(void*, const u8* data, u32 size) {
    g_game.insert(g_game.end(), data, data + size);
    g_pipe_bytes[g_call] += size;
    if (g_mode == Mode::Check && !g_replaced_depth)
        aurora::gx::fifo::write_data(data, size);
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

/** Parses the previous top-level call's game and Aurora streams and compares them at draws and display-list calls. */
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
    if (g_call_compare && (gr.draw || ar.draw || gr.display_lists || ar.display_lists)) {
        g_draws++;
        const u64 clean_before = g_cmp.clean();
        g_cmp.compare(g_game_file, g_aurora_file, g_draws);
        if (g_dump_left && g_cmp.clean() == clean_before)
            std::printf("[gx-dump] compare %" PRIu64 " differs (after %s)\n", g_draws, g_call);
    }
    g_game.clear();
    aurora::gx::fifo::clear_buffer();
}

/**
 * Starts a GX call and returns whether the handler passes it to Aurora's API. Shadow mode: a call made from inside the
 * GX library runs unchanged and is not passed on, except inside GXInit, where it is mirrored. Check mode: only replaced
 * names are passed on, from anywhere except inside another replaced call; every other call keeps the game's bytes in
 * both streams. By-name mode: every hooked name is replaced, so every call is passed on.
 */
bool enter(CPUState* c, const char* name, bool compare) {
    if (g_mode == Mode::ByName) {
        g_cpu = c;
        g_call = name;
        g_frame = timers_retraces();
        g_calls[name]++;
        return true;
    }
    const bool replaced = replace_flag(name) != kKept;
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

u32 state_block();

/**
 * Ends a hooked call. The game's function runs, except in by-name mode, where it is replaced: the halfword the game's
 * function would store at bp_sent_not is stored instead, so the game's later draws send the same bytes, and the call
 * returns to its caller.
 */
bool leave() {
    if (g_mode != Mode::ByName)
        return false;
    const int flag = replace_flag(g_call);
    if (flag >= 0)
        mem_write16(g_cpu, state_block() + g_layout.bp_sent_not, static_cast<u16>(flag));
    g_cpu->pc = g_cpu->lr;
    return true;
}

/** Returns the guest GX state block. */
u32 state_block() {
    return mem_read32(g_cpu, g_cpu->gpr[2] + static_cast<u32>(g_layout.state_pointer_r2));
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
 * Returns a stable Aurora texture identity for a guest texture, or 0 for EFB copy destinations. The contents are
 * hashed once per displayed frame and the hash is stored in *version, so a texture rewritten in place is uploaded
 * again.
 */
u32 texture_identity(u32 phys, u32 image0, u32 format, u32 size, const u8* data, u32* version) {
    *version = 0;
    if (g_copy_dests.count(phys))
        return 0;
    const TexKey key{phys, image0 & 0xFFFFFFu, format, size};
    auto it = g_tex_ids.find(key);
    if (it == g_tex_ids.end())
        it = g_tex_ids.emplace(key, static_cast<u32>(g_tex_ids.size() + 1)).first;
    TexVersion& v = g_tex_versions[it->second];
    if (v.frame != g_frame) {
        const u64 h = XXH3_64bits(data, size);
        const u32 version = static_cast<u32>(h ^ (h >> 32)) | 1u;
        if (v.version && v.version != version)
            g_tex_rewrites++;
        v.version = version;
        v.frame = g_frame;
        g_tex_hashes++;
    }
    *version = v.version;
    return it->second;
}

/** Repacks a guest GXTexObj into Aurora's and loads it into texture map id. */
void load_texobj(u32 obj, u32 id) {
    GXTexObj_ t{};
    t.mode0 = mem_read32(g_cpu, obj + g_layout.texobj_mode0);
    t.mode1 = mem_read32(g_cpu, obj + g_layout.texobj_mode1);
    t.image0 = mem_read32(g_cpu, obj + g_layout.texobj_image0);
    t.image3 = mem_read32(g_cpu, obj + g_layout.texobj_image3);
    t.mFormat = mem_read32(g_cpu, obj + g_layout.texobj_format);
    t.tlut = static_cast<GXTlut>(mem_read32(g_cpu, obj + g_layout.texobj_tlut));
    t.flags = mem_read8(g_cpu, obj + g_layout.texobj_flags) & 3u;
    const u32 phys = (t.image3 & 0x00FFFFFFu) << 5;
    const u32 size = aurora::gx::recomp::texture_byte_size(t);
    const u8* data = size && avail_at(phys) >= size ? host_at(phys, size) : nullptr;
    g_tex_loads++;
    if (!data) {
        if (g_tex_unresolved++ < 8)
            std::printf("[gx] unresolved texture obj %08x image0 %08x image3 %08x format %u size %u\n", obj, t.image0,
                        t.image3, t.mFormat, size);
    } else {
        t.data = data;
        t.texObjId = texture_identity(phys, t.image0, t.mFormat, size, data, &t.texDataVersion);
        if (!t.texObjId)
            t.set_no_cache(true);
    }
    GXLoadTexObj(reinterpret_cast<GXTexObj*>(&t), static_cast<GXTexMapID>(id));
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
    if (enter(c, "GXInit", false))
        GXInit(g_aurora_fifo, sizeof g_aurora_fifo);
    if (from_outside(c))
        g_in_init = true;
    return false;
}

H(GXBegin) {
    ENTER(GXBegin, true);
    GXBegin(static_cast<GXPrimitive>(A(0) & 0xFF), static_cast<GXVtxFmt>(A(1) & 0xFF), static_cast<u16>(A(2)));
    g_in_begin = true;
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
    GXFlush();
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
    if (from_outside(c))
        g_frame++;
    if (!pass)
        return false;
    GXCopyDisp(host_at(A(0), 1), static_cast<GXBool>(A(1)));
    return leave();
}

H(GXCopyTex) {
    ENTER(GXCopyTex, true);
    g_copy_dests.insert(to_physical(A(0)));
    GXCopyTex(host_at(A(0), 1), static_cast<GXBool>(A(1)));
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

H(GXLoadTlut) {
    ENTER(GXLoadTlut, false);
    return leave();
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

H(GXSetTevColor) {
    ENTER(GXSetTevColor, false);
    GXSetTevColor(static_cast<GXTevRegID>(A(0)), read_color(A(1)));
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
    const u32 id = A(1);
    if (!id) {
        g_light_skipped++;
        return leave();
    }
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
    GXLoadLightObjImm(&light, static_cast<GXLightID>(id));
    return leave();
}

H(GXCallDisplayList) {
    ENTER(GXCallDisplayList, true);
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

constexpr const char* kInitHook = "GXInit";

/**
 * Names the by-name modes never replace: GXInit starts the library and its FIFO; the pass-only handlers and
 * GXSetZTexture have no Aurora counterpart that sends their registers; GXBegin would need Aurora's GXEnd at the end of
 * the game's vertices; GXCopyDisp is where the Aurora window presents its frame.
 */
const char* const kNeverReplaced[] = {"GXInit",
                                      "GXSetMisc",
                                      "GXLoadTlut",
                                      "GXClearBoundingBox",
                                      "GXSetDispCopyFrame2Field",
                                      "GXSetCopyClamp",
                                      "GXSetScissorBoxOffset",
                                      "GXSetZTexture",
                                      "GXBegin",
                                      "GXCopyDisp"};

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
            hook = hook || it->first == def.name;
        bool never = false;
        for (const char* name : kNeverReplaced)
            never = never || it->first == name;
        if (!hook || never) {
            std::fprintf(stderr, "[gx] byname_replace names %s, which %s; not replaced\n", it->first.c_str(),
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
        return true;
    } else
        g_missing.emplace_back(hook.name);
    return false;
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

} // namespace

bool gx_byname_requested(void) {
    const char* text = std::getenv("THAWMERE_GX_BYNAME");
    if (!text || !*text || std::strcmp(text, "0") == 0)
        return false;
    if (std::strcmp(text, "1") == 0)
        return true;
    std::fprintf(stderr, "[gx] THAWMERE_GX_BYNAME=%s is not 0 or 1; the by-name mode stays off\n", text);
    return false;
}

bool gx_byname_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path) {
    g_cpu = cpu;
    std::map<std::string, uint32_t> verified;
    if (!load_files(verified_map_path, layout_path, &verified))
        return false;
    g_mode = Mode::ByName;
    check_replace_list();
    for (const HookDef& hook : kHooks)
        if (g_layout.replace.count(hook.name)) {
            g_table_size++;
            register_hook(map, verified, hook);
        }
    std::printf("[gx] by-name mode, %u of %u listed GX functions replaced\n", g_hooked, g_table_size);
    report_unhooked();
    return true;
}

namespace {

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
    if (gx_byname_requested()) {
        g_mode = Mode::Check;
        check_replace_list();
        aurora::gx::fifo::init();
    }
    if (!register_shadow_hooks(map, verified))
        return false;
    for (const std::vector<std::string>* unhooked : {&g_omitted, &g_refused, &g_missing, &g_clashes})
        for (const std::string& name : *unhooked)
            g_layout.replace.erase(name);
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

void gx_shadow_report(void) {
    if (!g_hooked)
        return;
    if (g_mode == Mode::ByName) {
        std::printf("\nGX (by name)  :");
        for (const auto& [name, n] : by_name(g_calls))
            std::printf(" %s=%" PRIu64, name.c_str(), n);
        std::printf("\n");
        return;
    }
    finish_call();
    if (g_mode == Mode::Check) {
        std::printf("\nGX (check)    : replaced by name:");
        for (const auto& [name, flag] : g_layout.replace)
            std::printf(" %s", name.c_str());
        std::printf("; %" PRIu64 " replaced calls from inside the GX library, %" PRIu64
                    " calls whose return could not be trapped\n",
                    g_inner_replaced, g_trap_failures);
    }
    const std::map<std::string, u64> calls_by_name = by_name(g_calls);
    u64 calls = 0;
    for (const auto& [name, n] : calls_by_name)
        calls += n;
    std::printf("\nGX (shadow)   : %" PRIu64 " top-level calls to %zu functions, %" PRIu64 " display copies\n", calls,
                calls_by_name.size(), g_frame);
    std::printf("parse         : %" PRIu64 " draw header mismatches, %" PRIu64 " unknown game commands, %" PRIu64
                " unknown Aurora commands, %" PRIu64 "/%" PRIu64 " truncated game/Aurora\n",
                g_draw_header_mismatch, g_unknown_game, g_unknown_aurora, g_truncated_game, g_truncated_aurora);
    std::printf("textures      : %" PRIu64 " loads, %zu identities, %" PRIu64 " hashes, %" PRIu64 " rewritten, %" PRIu64
                " unresolved, %zu copy destinations\n",
                g_tex_loads, g_tex_ids.size(), g_tex_hashes, g_tex_rewrites, g_tex_unresolved, g_copy_dests.size());
    std::printf("skipped       : %" PRIu64 " display-list calls (no host memory), %" PRIu64 " light loads (id 0)\n",
                g_list_skipped, g_light_skipped);
    std::printf("pipe bytes    :");
    for (const auto& [name, n] : by_name(g_pipe_bytes))
        std::printf(" %s=%" PRIu64, name.c_str(), n);
    std::printf("\n");
    g_cmp.report();
}
