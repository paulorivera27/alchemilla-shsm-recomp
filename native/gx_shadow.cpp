// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_shadow.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gx_shadow {
namespace {

constexpr uint8_t kNop = 0x00;
constexpr uint8_t kLoadCp = 0x08;
constexpr uint8_t kLoadXf = 0x10;
constexpr uint8_t kCallDl = 0x40;
constexpr uint8_t kInvalidateVtx = 0x48;
constexpr uint8_t kAurora = 0x50;
constexpr uint8_t kLoadBp = 0x61;
constexpr uint32_t kMaxListDepth = 16;

/** Reads a big-endian u16. */
uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}

/** Reads a big-endian u32. */
uint32_t be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 |
           p[3];
}

/** Reads a big-endian u64. */
uint64_t be64(const uint8_t* p) {
    return static_cast<uint64_t>(be32(p)) << 32 | be32(p + 4);
}

/** Returns the bit field of reg at shift with size bits. */
uint32_t bits(uint32_t reg, uint32_t shift, uint32_t size) {
    return (reg >> shift) & ((1u << size) - 1u);
}

/** Returns the byte size of one component of a vertex attribute format. */
uint32_t comp_size(uint32_t format) {
    static const uint32_t sizes[8] = {1, 1, 2, 2, 4, 0, 0, 0};
    return sizes[format & 7u];
}

/** Returns the byte size of an index or direct attribute, given its direct size. */
uint32_t attr_size(uint32_t type, uint32_t direct) {
    switch (type) {
    case 1:
        return direct;
    case 2:
        return 1;
    case 3:
        return 2;
    default:
        return 0;
    }
}

/** Returns the byte size of the payload following an Aurora extension subcommand, or -1 if unknown or cut off. */
long aurora_payload(uint16_t sub, const uint8_t* p, size_t avail) {
    if (sub >= kAuroraLoadArrayBase && sub <= kAuroraLoadArrayBase + 0xF)
        return 13;
    switch (sub) {
    case kAuroraDebugGroupPop:
    case kAuroraEndOffscreen:
        return 0;
    case kAuroraSetDrawsBlocking:
        return 1;
    case kAuroraDestroyTexObj:
    case kAuroraDestroyTlut:
        return 4;
    case kAuroraDestroyCopyTex:
    case kAuroraLoadCopyDest:
    case kAuroraBeginOffscreen:
        return 8;
    case kAuroraSetTexImgPtr:
        return 9;
    case kAuroraLoadCopyDst:
        return 13;
    case kAuroraLoadScissorRender:
    case kAuroraLoadCopySrc:
    case kAuroraLoadDispCopySrc:
    case kAuroraLoadCopyPart:
        return 16;
    case kAuroraSetPolygonOffset:
        return 20;
    case kAuroraLoadTlut:
        return 23;
    case kAuroraLoadViewportRender:
        return 24;
    case kAuroraClear:
        return 25;
    case kAuroraLoadTexObj:
        return 34;
    case kAuroraLoadProjectionFull:
        return 64;
    case kAuroraDebugGroupPush:
    case kAuroraDebugMarkerInsert:
        return avail >= 2 ? 2 + be16(p) : -1;
    case kAuroraReadbackCapturePeeks:
        return avail >= 20 ? 21 + 13 * static_cast<long>(be32(p + 16)) : -1;
    case kAuroraReadbackCaptureCopies:
        return avail >= 20 ? 20 + 16 * static_cast<long>(be32(p + 16)) : -1;
    default:
        return -1;
    }
}

/**
 * True for BP registers that are commands, copy set-up, cache masks or texture TMEM placement rather than draw state.
 * The copy set-up (BP 49/4A source, 4B destination, 4D stride, 4E display y scale, 52 trigger) is compared as copies
 * by compare_copies. The stride (BP 4D) comes from the declared destination width, which Aurora does not use: its copy
 * texture takes the size the copy writes; the by-name hooks count declared widths that differ from it. The TLUT
 * registers (0x98-0x9B, 0xB8-0xBB) are compared: their TMEM offset picks the palette a load placed there.
 */
bool bp_ignored(uint32_t reg) {
    if (reg >= 0x8C && reg <= 0x93)
        return true;
    if (reg >= 0xAC && reg <= 0xB3)
        return true;
    switch (reg) {
    case 0x49:
    case 0x4A:
    case 0x45:
    case 0x46:
    case 0x47:
    case 0x48:
    case 0x4B:
    case 0x4D:
    case 0x4E:
    case 0x52:
    case 0x64:
    case 0x65:
    case 0x66:
    case 0xFE:
        return true;
    default:
        return false;
    }
}

/** True for the CP registers that hold draw state. */
bool cp_compared(uint32_t reg) {
    return reg == 0x30 || reg == 0x40 || reg == 0x50 || reg == 0x60 || (reg >= 0x70 && reg <= 0x77) ||
           (reg >= 0x80 && reg <= 0x87) || (reg >= 0x90 && reg <= 0x97) || (reg >= 0xA0 && reg <= 0xBF);
}

/** True for the CP registers that set the vertex size: the vertex descriptor (50, 60) and the VAT (70-77, 80-87,
 * 90-97). */
bool vertex_format_reg(uint32_t reg) {
    return reg == 0x50 || reg == 0x60 || (reg >= 0x70 && reg <= 0x77) || (reg >= 0x80 && reg <= 0x87) ||
           (reg >= 0x90 && reg <= 0x97);
}

/** Interprets the bits of v as a float. */
float as_float(uint32_t v) {
    float f;
    std::memcpy(&f, &v, sizeof f);
    return f;
}

/** True when two XF values are equal, allowing float rounding in the viewport origin and z. */
bool xf_equal(uint32_t addr, uint32_t a, uint32_t b) {
    if (a == b)
        return true;
    const float fa = as_float(a);
    const float fb = as_float(b);
    if (addr == 0x101D || addr == 0x101E)
        return std::fabs(fa - fb) <= std::fabs(fa) * 1e-6f;
    if (addr == 0x101C || addr == 0x101F)
        return std::fabs(fa - fb) <= std::max(1.0f, std::fabs(fa) * 1e-6f);
    return false;
}

/** Names the writer of a register for the report. */
const char* who_or(const char* who) {
    return who ? who : "(never)";
}

} // namespace

void RegFile::bp_write(uint32_t raw, const char* who) {
    const uint32_t reg = raw >> 24;
    const uint32_t value = raw & 0xFFFFFFu;
    if (reg == 0xFE) {
        bp_mask = value;
        return;
    }
    const uint32_t old = bp_valid[reg] ? bp[reg] : 0u;
    bp[reg] = (old & ~bp_mask) | (value & bp_mask);
    bp_valid[reg] = true;
    bp_by[reg] = who;
    bp_mask = 0xFFFFFF;
}

void RegFile::cp_write(uint8_t reg, uint32_t value, const char* who) {
    cp[reg] = value;
    cp_valid[reg] = true;
    cp_by[reg] = who;
}

void RegFile::xf_write(uint32_t addr, uint32_t value, const char* who) {
    if (addr >= xf.size())
        return;
    xf[addr] = value;
    xf_valid[addr] = true;
    xf_by[addr] = who;
}

uint32_t copy_format_of(uint32_t tex_format) {
    const bool depth = (tex_format & 0x10u) != 0;
    const uint32_t real = depth && (tex_format & 0xFu) == 3u ? 0xBu : tex_format & 0xFu;
    const bool intensity = (tex_format & 0x30u) == 0 && real <= 3u;
    return real | (intensity ? 0x10u : 0u) | (depth ? 0x20u : 0u);
}

Copy RegFile::copy_at(uint32_t trigger) const {
    Copy c;
    c.display = bits(trigger, 14, 1) != 0;
    c.clear = bits(trigger, 11, 1) != 0;
    c.source = bp[0x49] & 0xFFFFFu;
    c.source_size = bp[0x4A] & 0xFFFFFu;
    c.dest = ext_copy_dest ? ext_dest : (bp[0x4B] & 0xFFFFFFu) << 5;
    if (ext_copy_dst) {
        c.format = copy_format_of(ext_dst_format);
        c.dest_size = ext_dst_height << 16 | ext_dst_width;
        return c;
    }
    const uint32_t target = bits(trigger, 3, 4);
    const uint32_t real = target >> 1 | (target & 1u) << 3;
    const bool depth = bp_valid[0x43] && bits(bp[0x43], 0, 3) == 3u;
    c.format = real | bits(trigger, 15, 1) << 4 | (depth ? 0x20u : 0u);
    uint32_t width = bits(bp[0x4A], 0, 10) + 1u;
    uint32_t height = bits(bp[0x4A], 10, 10) + 1u;
    if (bits(trigger, 9, 1)) {
        width = (width + 1u) / 2u;
        height = (height + 1u) / 2u;
    }
    c.dest_size = height << 16 | width;
    return c;
}

uint32_t RegFile::vertex_size(uint8_t fmt) const {
    const uint32_t lo = cp[0x50];
    const uint32_t hi = cp[0x60];
    const uint32_t a = cp[0x70 + fmt];
    const uint32_t b = cp[0x80 + fmt];
    const uint32_t c = cp[0x90 + fmt];
    uint32_t size = 0;
    for (uint32_t i = 0; i < 9; i++)
        size += bits(lo, i, 1);
    size += attr_size(bits(lo, 9, 2), (bits(a, 0, 1) ? 3u : 2u) * comp_size(bits(a, 1, 3)));
    const uint32_t nrm_type = bits(lo, 11, 2);
    const bool nbt = bits(a, 9, 1) != 0;
    const bool nbt3 = nbt && bits(a, 31, 1) != 0;
    if (nrm_type == 1)
        size += (nbt ? 9u : 3u) * comp_size(bits(a, 10, 3));
    else if (nrm_type > 1)
        size += attr_size(nrm_type, 0) * (nbt3 ? 3u : 1u);
    static const uint32_t color_sizes[8] = {2, 3, 4, 2, 3, 4, 0, 0};
    size += attr_size(bits(lo, 13, 2), color_sizes[bits(a, 14, 3)]);
    size += attr_size(bits(lo, 15, 2), color_sizes[bits(a, 18, 3)]);
    const uint32_t tex[8][2] = {
        {bits(a, 21, 1), bits(a, 22, 3)}, {bits(b, 0, 1), bits(b, 1, 3)},   {bits(b, 9, 1), bits(b, 10, 3)},
        {bits(b, 18, 1), bits(b, 19, 3)}, {bits(b, 27, 1), bits(b, 28, 3)}, {bits(c, 5, 1), bits(c, 6, 3)},
        {bits(c, 14, 1), bits(c, 15, 3)}, {bits(c, 23, 1), bits(c, 24, 3)},
    };
    for (uint32_t i = 0; i < 8; i++)
        size += attr_size(bits(hi, i * 2, 2), (tex[i][0] ? 2u : 1u) * comp_size(tex[i][1]));
    return size;
}

namespace {

/** A command stream while it is parsed; the settings are those of parse. */
struct Stream {
    const uint8_t* data;
    size_t size;
    RegFile& file;
    const char* who;
    bool stop_at_draw;
    ResolveFn resolve;
    HostToPhysFn to_phys;
    ParseResult* out;
    uint32_t depth;
    size_t pos = 0;

    /** The command at the position. */
    uint8_t cmd() const { return data[pos]; }
    /** Bytes from the position to the end. */
    size_t left() const { return size - pos; }
};

/** Records a command that is cut off by the end of the stream or names data past it. Returns false. */
bool truncated(const Stream& s) {
    if (s.out) {
        s.out->truncated++;
        s.out->truncated_opcode = s.cmd();
    }
    return false;
}

/** Records a command the parser cannot size. Returns false. */
bool unknown(const Stream& s, uint16_t sub) {
    if (s.out) {
        s.out->unknown++;
        s.out->unknown_opcode = s.cmd();
        s.out->unknown_sub = sub;
    }
    return false;
}

size_t parse_stream(Stream s);

/** Each parse function below handles the command at the position and moves past it; false ends the parse there. */
bool parse_cp(Stream& s) {
    if (s.left() < 6)
        return truncated(s);
    s.file.cp_write(s.data[s.pos + 1], be32(s.data + s.pos + 2), s.who);
    if (s.out && vertex_format_reg(s.data[s.pos + 1])) {
        if (s.depth)
            s.out->vertex_format_in_lists++;
        else
            s.out->vertex_format_at.push_back(s.pos);
    }
    s.pos += 6;
    return true;
}

bool parse_xf(Stream& s) {
    if (s.left() < 5)
        return truncated(s);
    const uint32_t header = be32(s.data + s.pos + 1);
    const size_t count = (header >> 16) + 1u;
    const uint32_t addr = header & 0xFFFFu;
    if (s.left() - 5 < count * 4)
        return truncated(s);
    for (size_t i = 0; i < count; i++)
        s.file.xf_write(addr + static_cast<uint32_t>(i), be32(s.data + s.pos + 5 + i * 4), s.who);
    s.pos += 5 + count * 4;
    return true;
}

bool parse_bp(Stream& s) {
    if (s.left() < 5)
        return truncated(s);
    const uint32_t raw = be32(s.data + s.pos + 1);
    s.file.bp_write(raw, s.who);
    if ((raw >> 24) == 0x52 && s.out) {
        s.out->copies++;
        s.out->copy_list.push_back(s.file.copy_at(s.file.bp[0x52]));
    }
    s.pos += 5;
    return true;
}

/** A display list is parsed in place; calls past kMaxListDepth are counted and not followed. */
bool parse_list_call(Stream& s) {
    if (s.left() < 9)
        return truncated(s);
    const uint32_t addr = be32(s.data + s.pos + 1);
    const uint32_t len = be32(s.data + s.pos + 5);
    s.pos += 9;
    if (s.out)
        s.out->display_lists++;
    if (s.depth >= kMaxListDepth) {
        if (s.out)
            s.out->lists_too_deep++;
        return true;
    }
    const uint8_t* dl = s.resolve ? s.resolve(addr, len) : nullptr;
    if (dl)
        parse_stream({dl, len, s.file, s.who, false, s.resolve, s.to_phys, s.out, s.depth + 1});
    return true;
}

bool parse_draw(Stream& s) {
    if (s.left() < 3)
        return truncated(s);
    const uint16_t count = be16(s.data + s.pos + 1);
    if (s.stop_at_draw) {
        if (s.out) {
            s.out->draw = true;
            s.out->draw_cmd = s.cmd();
            s.out->draw_count = count;
            s.out->draw_at = s.pos;
        }
        s.pos += 3;
        return false;
    }
    const size_t vertices = static_cast<size_t>(count) * s.file.vertex_size(s.cmd() & 7u);
    if (s.left() - 3 < vertices)
        return truncated(s);
    s.pos += 3 + vertices;
    return true;
}

/** Aurora's draw with a byte count; p and avail are the bytes after its sub-command. */
bool parse_sized_draw(Stream& s, const uint8_t* p, size_t avail) {
    if (avail < 5)
        return truncated(s);
    if (s.stop_at_draw) {
        if (s.out) {
            s.out->draw = true;
            s.out->draw_cmd = p[0];
            s.out->draw_count = 0xFFFF;
            s.out->draw_at = s.pos;
        }
        s.pos += 8;
        return false;
    }
    if (avail - 5 < be32(p + 1))
        return truncated(s);
    s.pos += 3 + 5 + be32(p + 1);
    return true;
}

/** Aurora's draw with indices; p and avail are the bytes after its sub-command. */
bool parse_indexed_draw(Stream& s, const uint8_t* p, size_t avail) {
    if (avail < 7)
        return truncated(s);
    const size_t vertices = static_cast<size_t>(be16(p + 1)) * s.file.vertex_size(p[0] & 7u);
    const size_t indices = static_cast<size_t>(be32(p + 3)) * 2u;
    if (avail - 7 < indices || avail - 7 - indices < vertices)
        return truncated(s);
    s.pos += 3 + 7 + indices + vertices;
    return true;
}

/** Records what Aurora's state command sub with the payload p sets in the registers. */
void apply_aurora(Stream& s, uint16_t sub, const uint8_t* p) {
    if (sub >= kAuroraLoadArrayBase && sub <= kAuroraLoadArrayBase + 0xF && s.to_phys) {
        const void* host = reinterpret_cast<const void*>(static_cast<uintptr_t>(be64(p)));
        s.file.cp_write(static_cast<uint8_t>(0xA0 | (sub & 0xF)), s.to_phys(host), s.who);
    } else if (sub == kAuroraLoadCopyDst) {
        s.file.ext_copy_dst = true;
        s.file.ext_dst_width = be32(p);
        s.file.ext_dst_height = be32(p + 4);
        s.file.ext_dst_format = be32(p + 8);
    } else if (sub == kAuroraLoadCopyDest && s.to_phys) {
        s.file.ext_copy_dest = true;
        s.file.ext_dest = s.to_phys(reinterpret_cast<const void*>(static_cast<uintptr_t>(be64(p))));
    } else if (sub == kAuroraLoadCopySrc) {
        const uint32_t left_px = be32(p), top = be32(p + 4), wd = be32(p + 8), ht = be32(p + 12);
        s.file.bp_write(0x49u << 24 | (top & 0x3FF) << 10 | (left_px & 0x3FF), s.who);
        s.file.bp_write(0x4Au << 24 | ((ht - 1) & 0x3FF) << 10 | ((wd - 1) & 0x3FF), s.who);
    }
}

bool parse_aurora(Stream& s) {
    if (s.left() < 3)
        return truncated(s);
    const uint16_t sub = be16(s.data + s.pos + 1);
    const uint8_t* p = s.data + s.pos + 3;
    const size_t avail = s.left() - 3;
    if (sub == kAuroraDrawSized)
        return parse_sized_draw(s, p, avail);
    if (sub == kAuroraDrawIndexed)
        return parse_indexed_draw(s, p, avail);
    const long payload = aurora_payload(sub, p, avail);
    if (payload < 0)
        return unknown(s, sub);
    if (static_cast<size_t>(payload) > avail)
        return truncated(s);
    apply_aurora(s, sub, p);
    s.pos += 3 + static_cast<size_t>(payload);
    return true;
}

bool parse_command(Stream& s) {
    const uint8_t cmd = s.cmd();
    switch (cmd) {
    case kNop:
    case kInvalidateVtx:
        s.pos++;
        return true;
    case kLoadCp:
        return parse_cp(s);
    case kLoadXf:
        return parse_xf(s);
    case 0x20:
    case 0x28:
    case 0x30:
    case 0x38:
        if (s.left() < 5)
            return truncated(s);
        s.pos += 5;
        return true;
    case kLoadBp:
        return parse_bp(s);
    case kCallDl:
        return parse_list_call(s);
    case kAurora:
        return parse_aurora(s);
    default:
        return cmd >= 0x80 ? parse_draw(s) : unknown(s, 0);
    }
}

/** Parses s to its end or to the command that ends the parse. Returns the position reached. */
size_t parse_stream(Stream s) {
    while (s.pos < s.size && parse_command(s)) {}
    return s.pos;
}

} // namespace

size_t parse(const uint8_t* data, size_t size, RegFile& file, const char* who, bool stop_at_draw, ResolveFn resolve,
             HostToPhysFn to_phys, ParseResult* out) {
    return parse_stream({data, size, file, who, stop_at_draw, resolve, to_phys, out, 0});
}

void Comparator::note(const std::string& key, uint32_t gv, bool gvalid, const char* gby, uint32_t av, bool avalid,
                      const char* aby, uint64_t draw_index) {
    Mismatch& m = mismatches_[key];
    if (m.count == 0) {
        m.game_value = gv;
        m.aurora_value = av;
        m.game_valid = gvalid;
        m.aurora_valid = avalid;
        m.game_by = who_or(gby);
        m.aurora_by = who_or(aby);
        m.first_draw = draw_index;
    }
    m.count++;
}

namespace {

/** Returns a mask of the texture coordinates the active TEV and indirect stages of file sample with. */
uint32_t sampled_coords(const RegFile& file) {
    uint32_t mask = 0;
    const uint32_t stages = (file.bp[0x00] >> 10 & 0xFu) + 1;
    const uint32_t indirect = file.bp[0x00] >> 16 & 7u;
    for (uint32_t i = 0; i < stages; i++) {
        const uint32_t order = file.bp[0x28 + i / 2] >> (i & 1u ? 12u : 0u);
        if (order & 0x40u)
            mask |= 1u << (order >> 3 & 7u);
    }
    for (uint32_t i = 0; i < indirect && i < 4; i++)
        mask |= 1u << (file.bp[0x27] >> (6 * i + 3) & 7u);
    return mask;
}

} // namespace

void Comparator::compare(const RegFile& game, const RegFile& aurora, uint64_t draw_index) {
    compares_++;
    bool same = true;
    char key[32];
    const uint32_t coords = sampled_coords(game) | sampled_coords(aurora);
    for (uint32_t r = 0; r < 256; r++) {
        if (bp_ignored(r) || (!game.bp_valid[r] && !aurora.bp_valid[r]))
            continue;
        if (game.bp_valid[r] == aurora.bp_valid[r] && game.bp[r] == aurora.bp[r])
            continue;
        const bool both = game.bp_valid[r] && aurora.bp_valid[r];
        const bool unused = r >= 0x30 && r <= 0x3F && !(coords >> ((r - 0x30) / 2) & 1u);
        same = same && (!both || unused);
        std::snprintf(key, sizeof key,
                      !both    ? "BP %02X one side"
                      : unused ? "BP %02X unused coordinate"
                               : "BP %02X",
                      r);
        note(key, game.bp[r], game.bp_valid[r], game.bp_by[r], aurora.bp[r], aurora.bp_valid[r], aurora.bp_by[r],
             draw_index);
    }
    for (uint32_t r = 0; r < 256; r++) {
        if (!cp_compared(r) || (!game.cp_valid[r] && !aurora.cp_valid[r]))
            continue;
        if (game.cp_valid[r] == aurora.cp_valid[r] && game.cp[r] == aurora.cp[r])
            continue;
        const bool both = game.cp_valid[r] && aurora.cp_valid[r];
        same = same && !both;
        std::snprintf(key, sizeof key, both ? "CP %02X" : "CP %02X one side", r);
        note(key, game.cp[r], game.cp_valid[r], game.cp_by[r], aurora.cp[r], aurora.cp_valid[r], aurora.cp_by[r],
             draw_index);
    }
    for (uint32_t a = 0; a < game.xf.size(); a++) {
        if (!game.xf_valid[a] && !aurora.xf_valid[a])
            continue;
        if (game.xf_valid[a] == aurora.xf_valid[a] && xf_equal(a, game.xf[a], aurora.xf[a]))
            continue;
        const bool both = game.xf_valid[a] && aurora.xf_valid[a];
        same = same && !both;
        std::snprintf(key, sizeof key, both ? "XF %04X" : "XF %04X one side", a);
        note(key, game.xf[a], game.xf_valid[a], game.xf_by[a], aurora.xf[a], aurora.xf_valid[a], aurora.xf_by[a],
             draw_index);
    }
    if (same)
        clean_++;
}

void Comparator::compare_copies(const std::vector<Copy>& game, const std::vector<Copy>& aurora, uint64_t draw_index) {
    std::vector<const Copy*> g, a;
    for (const Copy& c : game) {
        if (c.display) {
            display_copies_++;
            display_clears_ += c.clear ? 1u : 0u;
        } else {
            g.push_back(&c);
        }
    }
    for (const Copy& c : aurora)
        if (!c.display)
            a.push_back(&c);
    if (g.size() != a.size())
        note("copy count", static_cast<uint32_t>(g.size()), true, "the copy trigger", static_cast<uint32_t>(a.size()),
             true, "the copy trigger", draw_index);
    for (size_t i = 0; i < g.size() && i < a.size(); i++) {
        const Copy& x = *g[i];
        const Copy& y = *a[i];
        copies_++;
        const std::pair<const char*, std::pair<uint32_t, uint32_t>> fields[] = {
            {"copy source", {x.source, y.source}},
            {"copy source size", {x.source_size, y.source_size}},
            {"copy dest", {x.dest, y.dest}},
            {"copy format", {x.format, y.format}},
            {"copy dest size", {x.dest_size, y.dest_size}},
            {"copy clear", {x.clear, y.clear}},
        };
        bool same = true;
        for (const auto& [key, values] : fields) {
            if (values.first == values.second)
                continue;
            same = false;
            note(key, values.first, true, "the copy trigger", values.second, true, "the copy trigger", draw_index);
        }
        if (same)
            copies_clean_++;
    }
}

void Comparator::report() const {
    const auto unused = std::count_if(mismatches_.begin(), mismatches_.end(), [](const auto& entry) {
        return entry.first.find("unused coordinate") != std::string::npos;
    });
    std::printf("GX shadow    : %llu compare points, %llu with every register both sides wrote identical, %zu "
                "registers differed\n",
                static_cast<unsigned long long>(compares_), static_cast<unsigned long long>(clean_),
                mismatches_.size() - static_cast<size_t>(unused));
    std::printf("copies       : %llu texture copies compared, %llu with every field identical; %llu display copies "
                "(%llu clearing) only counted\n",
                static_cast<unsigned long long>(copies_), static_cast<unsigned long long>(copies_clean_),
                static_cast<unsigned long long>(display_copies_), static_cast<unsigned long long>(display_clears_));
    std::vector<std::pair<std::string, Mismatch>> rows(mismatches_.begin(), mismatches_.end());
    std::stable_sort(rows.begin(), rows.end(), [](const auto& x, const auto& y) {
        const bool xo = x.first.find("one side") != std::string::npos;
        const bool yo = y.first.find("one side") != std::string::npos;
        return xo != yo ? !xo : x.second.count > y.second.count;
    });
    for (const auto& [key, m] : rows) {
        char gv[16], av[16];
        std::snprintf(gv, sizeof gv, m.game_valid ? "%08X" : "-", m.game_value);
        std::snprintf(av, sizeof av, m.aurora_valid ? "%08X" : "-", m.aurora_value);
        std::printf("  %-17s x%-9llu first at compare %-8llu game %s by %s, aurora %s by %s\n", key.c_str(),
                    static_cast<unsigned long long>(m.count), static_cast<unsigned long long>(m.first_draw), gv,
                    m.game_by.c_str(), av, m.aurora_by.c_str());
    }
}

} // namespace gx_shadow
