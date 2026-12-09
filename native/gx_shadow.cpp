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

/** Returns the byte size of the payload following an Aurora extension subcommand, or -1 if unknown. */
long aurora_payload(uint16_t sub, const uint8_t* p, size_t avail) {
    if (sub >= 0x10 && sub <= 0x1F)
        return 13;
    switch (sub) {
    case 0x01:
        return 24;
    case 0x02:
        return 16;
    case 0x20:
    case 0x22:
        return avail >= 2 ? 2 + be16(p) : -1;
    case 0x21:
        return 0;
    case 0x30:
        return 34;
    case 0x31:
        return 23;
    case 0x32:
    case 0x33:
        return 4;
    case 0x34:
        return 8;
    case 0x35:
        return 16;
    case 0x36:
        return 13;
    case 0x37:
        return 8;
    case 0x38:
        return 0;
    case 0x39:
        return 8;
    case 0x3A:
        return 0;
    case 0x1000:
        return 20;
    default:
        return -1;
    }
}

/**
 * True for BP registers that are commands, copy sources, cache masks or texture TMEM placement rather than draw state.
 * The TLUT registers (0x98-0x9B, 0xB8-0xBB) are compared: their TMEM offset picks the palette a load placed there.
 */
bool bp_ignored(uint32_t reg) {
    if (reg >= 0x8C && reg <= 0x93)
        return true;
    if (reg >= 0xAC && reg <= 0xB3)
        return true;
    switch (reg) {
    case 0x0F:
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
    case 0x67:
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

/** Records a command that is cut off by the end of the stream or names data past it, and returns its start. */
size_t truncated(size_t pos, uint8_t cmd, ParseResult* out) {
    if (out) {
        out->truncated++;
        out->truncated_opcode = cmd;
    }
    return pos;
}

/** Records a command the parser cannot size, and returns its start. */
size_t unknown(size_t pos, uint8_t cmd, uint16_t sub, ParseResult* out) {
    if (out) {
        out->unknown++;
        out->unknown_opcode = cmd;
        out->unknown_sub = sub;
    }
    return pos;
}

/** parse at a display-list nesting depth; calls past kMaxListDepth are counted and not followed. */
size_t parse_at(const uint8_t* data, size_t size, RegFile& file, const char* who, bool stop_at_draw, ResolveFn resolve,
                HostToPhysFn to_phys, ParseResult* out, uint32_t depth) {
    size_t pos = 0;
    while (pos < size) {
        const uint8_t cmd = data[pos];
        const size_t left = size - pos;
        if (cmd == kNop || cmd == kInvalidateVtx) {
            pos++;
            continue;
        }
        if (cmd == kLoadCp) {
            if (left < 6)
                return truncated(pos, cmd, out);
            file.cp_write(data[pos + 1], be32(data + pos + 2), who);
            pos += 6;
            continue;
        }
        if (cmd == kLoadXf) {
            if (left < 5)
                return truncated(pos, cmd, out);
            const uint32_t header = be32(data + pos + 1);
            const size_t count = (header >> 16) + 1u;
            const uint32_t addr = header & 0xFFFFu;
            if (left - 5 < count * 4)
                return truncated(pos, cmd, out);
            for (size_t i = 0; i < count; i++)
                file.xf_write(addr + static_cast<uint32_t>(i), be32(data + pos + 5 + i * 4), who);
            pos += 5 + count * 4;
            continue;
        }
        if (cmd == 0x20 || cmd == 0x28 || cmd == 0x30 || cmd == 0x38) {
            if (left < 5)
                return truncated(pos, cmd, out);
            pos += 5;
            continue;
        }
        if (cmd == kLoadBp) {
            if (left < 5)
                return truncated(pos, cmd, out);
            const uint32_t raw = be32(data + pos + 1);
            if ((raw >> 24) == 0x52 && out)
                out->copies++;
            file.bp_write(raw, who);
            pos += 5;
            continue;
        }
        if (cmd == kCallDl) {
            if (left < 9)
                return truncated(pos, cmd, out);
            const uint32_t addr = be32(data + pos + 1);
            const uint32_t len = be32(data + pos + 5);
            pos += 9;
            if (out)
                out->display_lists++;
            if (depth >= kMaxListDepth) {
                if (out)
                    out->lists_too_deep++;
                continue;
            }
            const uint8_t* dl = resolve ? resolve(addr, len) : nullptr;
            if (dl)
                parse_at(dl, len, file, who, false, resolve, to_phys, out, depth + 1);
            continue;
        }
        if (cmd == kAurora) {
            if (left < 3)
                return truncated(pos, cmd, out);
            const uint16_t sub = be16(data + pos + 1);
            const uint8_t* p = data + pos + 3;
            const size_t avail = left - 3;
            if (sub == 0x40) {
                if (avail < 5 || avail - 5 < be32(p + 1))
                    return truncated(pos, cmd, out);
                pos += 3 + 5 + be32(p + 1);
                continue;
            }
            if (sub == 0x41) {
                if (avail < 7)
                    return truncated(pos, cmd, out);
                const size_t vertices = static_cast<size_t>(be16(p + 1)) * file.vertex_size(p[0] & 7u);
                const size_t indices = static_cast<size_t>(be32(p + 3)) * 2u;
                if (avail - 7 < indices || avail - 7 - indices < vertices)
                    return truncated(pos, cmd, out);
                pos += 3 + 7 + indices + vertices;
                continue;
            }
            const long payload = aurora_payload(sub, p, avail);
            if (payload < 0)
                return unknown(pos, cmd, sub, out);
            if (static_cast<size_t>(payload) > avail)
                return truncated(pos, cmd, out);
            if (sub >= 0x10 && sub <= 0x1F && to_phys) {
                const void* host = reinterpret_cast<const void*>(static_cast<uintptr_t>(be64(p)));
                file.cp_write(static_cast<uint8_t>(0xA0 | (sub & 0xF)), to_phys(host), who);
            } else if (sub == 0x35) {
                const uint32_t left_px = be32(p), top = be32(p + 4), wd = be32(p + 8), ht = be32(p + 12);
                file.bp_write(0x49u << 24 | (top & 0x3FF) << 10 | (left_px & 0x3FF), who);
                file.bp_write(0x4Au << 24 | ((ht - 1) & 0x3FF) << 10 | ((wd - 1) & 0x3FF), who);
            }
            pos += 3 + static_cast<size_t>(payload);
            continue;
        }
        if (cmd >= 0x80) {
            if (left < 3)
                return truncated(pos, cmd, out);
            const uint16_t count = be16(data + pos + 1);
            if (stop_at_draw) {
                if (out) {
                    out->draw = true;
                    out->draw_cmd = cmd;
                    out->draw_count = count;
                }
                return pos + 3;
            }
            const size_t vertices = static_cast<size_t>(count) * file.vertex_size(cmd & 7u);
            if (left - 3 < vertices)
                return truncated(pos, cmd, out);
            pos += 3 + vertices;
            continue;
        }
        return unknown(pos, cmd, 0, out);
    }
    return pos;
}

} // namespace

size_t parse(const uint8_t* data, size_t size, RegFile& file, const char* who, bool stop_at_draw, ResolveFn resolve,
             HostToPhysFn to_phys, ParseResult* out) {
    return parse_at(data, size, file, who, stop_at_draw, resolve, to_phys, out, 0);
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

void Comparator::compare(const RegFile& game, const RegFile& aurora, uint64_t draw_index) {
    compares_++;
    bool same = true;
    char key[32];
    for (uint32_t r = 0; r < 256; r++) {
        if (bp_ignored(r) || (!game.bp_valid[r] && !aurora.bp_valid[r]))
            continue;
        if (game.bp_valid[r] == aurora.bp_valid[r] && game.bp[r] == aurora.bp[r])
            continue;
        const bool both = game.bp_valid[r] && aurora.bp_valid[r];
        same = same && !both;
        std::snprintf(key, sizeof key, both ? "BP %02X" : "BP %02X one side", r);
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

void Comparator::report() const {
    std::printf("GX shadow    : %llu compare points, %llu with every register both sides wrote identical, %zu "
                "registers differed\n",
                static_cast<unsigned long long>(compares_), static_cast<unsigned long long>(clean_),
                mismatches_.size());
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
