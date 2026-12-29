// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_shadow.hpp"
#include "test_util.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

std::vector<uint8_t> g_list;
constexpr uint32_t kListAddress = 0x00200000u;

/** Appends a big-endian u32. */
void put32(std::vector<uint8_t>& s, uint32_t v) {
    s.push_back(static_cast<uint8_t>(v >> 24));
    s.push_back(static_cast<uint8_t>(v >> 16));
    s.push_back(static_cast<uint8_t>(v >> 8));
    s.push_back(static_cast<uint8_t>(v));
}

/** Appends a BP register write. */
void bp(std::vector<uint8_t>& s, uint32_t raw) {
    s.push_back(0x61);
    put32(s, raw);
}

/** Appends a CP register write. */
void cp(std::vector<uint8_t>& s, uint8_t reg, uint32_t v) {
    s.push_back(0x08);
    s.push_back(reg);
    put32(s, v);
}

/** Appends an XF block write of the given words. */
void xf(std::vector<uint8_t>& s, uint16_t addr, const std::vector<uint32_t>& words) {
    s.push_back(0x10);
    put32(s, static_cast<uint32_t>(words.size() - 1) << 16 | addr);
    for (uint32_t w : words)
        put32(s, w);
}

/** Resolves the one display list the tests call. */
const uint8_t* resolve(uint32_t physical, uint32_t size) {
    return physical == kListAddress && size <= g_list.size() ? g_list.data() : nullptr;
}

/** Masked BP writes merge with the previous value; the mask applies to one write only. */
void test_bp_mask() {
    std::vector<uint8_t> s;
    bp(s, 0x41123456u);
    bp(s, 0xFE0000FFu);
    bp(s, 0x41ABCDEFu);
    bp(s, 0x42000001u);
    gx_shadow::RegFile f;
    const size_t used = gx_shadow::parse(s.data(), s.size(), f, "t", false, nullptr, nullptr, nullptr);
    check(used == s.size(), "bp: whole stream parsed");
    check(f.bp[0x41] == 0x1234EFu, "bp: masked write merges");
    check(f.bp[0x42] == 0x000001u, "bp: mask cleared after one write");
    check(!f.bp_valid[0xFE], "bp: mask register is not state");
}

/** Vertex data after a draw header is skipped by the size the VCD and VAT give. */
void test_draw_skip() {
    std::vector<uint8_t> s;
    cp(s, 0x50, 1u << 9);
    cp(s, 0x70, 1u | 4u << 1);
    s.push_back(0x90);
    s.push_back(0x00);
    s.push_back(0x02);
    for (int i = 0; i < 24; i++)
        s.push_back(0x61);
    bp(s, 0x43000007u);
    gx_shadow::RegFile f;
    check(f.vertex_size(0) == 0, "draw: empty VCD has no vertex bytes");
    gx_shadow::ParseResult r;
    size_t used = gx_shadow::parse(s.data(), s.size(), f, "t", false, nullptr, nullptr, &r);
    check(f.vertex_size(0) == 12, "draw: f32 xyz position is 12 bytes");
    check(used == s.size() && f.bp[0x43] == 7u, "draw: vertex data skipped, later write parsed");
    gx_shadow::RegFile g;
    gx_shadow::ParseResult stop;
    used = gx_shadow::parse(s.data(), s.size(), g, "t", true, nullptr, nullptr, &stop);
    check(stop.draw && stop.draw_cmd == 0x90 && stop.draw_count == 2, "draw: stop_at_draw reports the header");
    check(used == 12 + 3 && !g.bp_valid[0x43], "draw: stop_at_draw ends after the header");
}

/** XF blocks, display lists and unknown opcodes. */
void test_xf_list_unknown() {
    g_list.clear();
    bp(g_list, 0x44000009u);
    std::vector<uint8_t> s;
    xf(s, 0x1020, {0x3F800000u, 0x40000000u});
    s.push_back(0x40);
    put32(s, kListAddress);
    put32(s, static_cast<uint32_t>(g_list.size()));
    s.push_back(0x07);
    bp(s, 0x45000001u);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    const size_t used = gx_shadow::parse(s.data(), s.size(), f, "t", false, resolve, nullptr, &r);
    check(f.xf_valid[0x1020] && f.xf[0x1021] == 0x40000000u, "xf: block written");
    check(r.display_lists == 1 && f.bp[0x44] == 9u, "list: followed through resolve");
    check(r.unknown == 1 && r.unknown_opcode == 0x07 && used == s.size() - 6, "unknown: parse stops there");
}

/** The comparator counts clean points and records differences only where both sides wrote. */
void test_compare() {
    std::vector<uint8_t> a;
    bp(a, 0x41000001u);
    xf(a, 0x101D, {0x43AA0000u});
    std::vector<uint8_t> b = a;
    gx_shadow::RegFile fa, fb;
    gx_shadow::parse(a.data(), a.size(), fa, "game", false, nullptr, nullptr, nullptr);
    gx_shadow::parse(b.data(), b.size(), fb, "aurora", false, nullptr, nullptr, nullptr);
    gx_shadow::Comparator c;
    c.compare(fa, fb, 0);
    check(c.compares() == 1 && c.clean() == 1, "compare: identical streams are clean");
    std::vector<uint8_t> d;
    xf(d, 0x101D, {0x43AA0001u});
    gx_shadow::RegFile fd = fb;
    gx_shadow::parse(d.data(), d.size(), fd, "aurora", false, nullptr, nullptr, nullptr);
    c.compare(fa, fd, 1);
    check(c.clean() == 2, "compare: viewport origin within float rounding is equal");
    std::vector<uint8_t> e;
    bp(e, 0x41000002u);
    gx_shadow::RegFile fe = fb;
    gx_shadow::parse(e.data(), e.size(), fe, "aurora", false, nullptr, nullptr, nullptr);
    c.compare(fa, fe, 2);
    check(c.clean() == 2, "compare: a differing register both sides wrote is not clean");
    std::vector<uint8_t> o;
    bp(o, 0x50000001u);
    gx_shadow::RegFile fone = fb;
    gx_shadow::parse(o.data(), o.size(), fone, "aurora", false, nullptr, nullptr, nullptr);
    c.compare(fa, fone, 3);
    check(c.clean() == 3, "compare: a register only one side wrote does not spoil the point");
    std::vector<uint8_t> g;
    xf(g, 0x101D, {0x43AB0000u});
    gx_shadow::RegFile fg = fb;
    gx_shadow::parse(g.data(), g.size(), fg, "aurora", false, nullptr, nullptr, nullptr);
    c.compare(fa, fg, 4);
    check(c.clean() == 3, "compare: a viewport origin two units apart is not clean");
}

/** Texture coordinate sizes are compared only for the coordinates an active stage samples with. */
void test_compare_coord_sizes() {
    std::vector<uint8_t> a;
    bp(a, 0x00010400u);
    bp(a, 0x27000000u | 5u << 3);
    bp(a, 0x28000000u | 1u << 3 | 0x40u | 2u << 15);
    std::vector<uint8_t> b = a;
    for (uint32_t coord = 0; coord < 8; coord++) {
        bp(a, (0x30u + 2 * coord) << 24 | 0x1Fu);
        bp(b, (0x30u + 2 * coord) << 24 | (coord == 1 || coord == 5 ? 0x1Fu : 0x3Fu));
    }
    gx_shadow::RegFile fa, fb;
    gx_shadow::parse(a.data(), a.size(), fa, "game", false, nullptr, nullptr, nullptr);
    gx_shadow::parse(b.data(), b.size(), fb, "aurora", false, nullptr, nullptr, nullptr);
    gx_shadow::Comparator c;
    c.compare(fa, fb, 0);
    check(c.clean() == 1,
          "coordinate sizes: unused coordinates, one of a stage without a texture included, leave the point clean");
    check(c.mismatches("BP 34 unused coordinate") == 1 && c.mismatches("BP 34") == 0 &&
              c.mismatches("BP 32 unused coordinate") == 0,
          "coordinate sizes: those of an unused coordinate are recorded under their own name");
    for (const uint32_t coord : {1u, 5u}) {
        gx_shadow::RegFile fd = fb;
        fd.bp_write((0x31u + 2 * coord) << 24, "aurora");
        gx_shadow::RegFile fe = fa;
        fe.bp_write((0x31u + 2 * coord) << 24 | 1u, "game");
        c.compare(fe, fd, 1);
    }
    check(c.compares() == 3 && c.clean() == 1, "coordinate sizes: those of a TEV or indirect stage are compared");
}

/** A display list that calls itself stops at the nesting limit instead of recursing without end. */
void test_list_depth() {
    g_list.clear();
    bp(g_list, 0x46000001u);
    g_list.push_back(0x40);
    put32(g_list, kListAddress);
    put32(g_list, 14);
    std::vector<uint8_t> s;
    s.push_back(0x40);
    put32(s, kListAddress);
    put32(s, 14);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    const size_t used = gx_shadow::parse(s.data(), s.size(), f, "game", false, resolve, nullptr, &r);
    check(used == s.size(), "depth: whole stream parsed");
    check(r.lists_too_deep == 1 && r.display_lists == 17, "depth: sixteen nested lists followed, the next counted");
    check(f.bp[0x46] == 1u && std::strcmp(f.bp_by[0x46], "game") == 0, "depth: list writes carry the caller's name");
}

/** Commands that run past the end of the stream end the parse at their start and count as truncated. */
void test_truncated() {
    std::vector<uint8_t> s;
    bp(s, 0x41000001u);
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x40);
    s.push_back(0x00);
    put32(s, 0xFFFFFF00u);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    size_t used = gx_shadow::parse(s.data(), s.size(), f, "t", false, nullptr, nullptr, &r);
    check(used == 5 && r.truncated == 1 && r.truncated_opcode == 0x50, "truncated: sized draw past the end");
    std::vector<uint8_t> d;
    cp(d, 0x50, 1u << 9);
    cp(d, 0x70, 1u | 4u << 1);
    d.push_back(0x90);
    d.push_back(0xFF);
    d.push_back(0xFF);
    gx_shadow::ParseResult rd;
    used = gx_shadow::parse(d.data(), d.size(), f, "t", false, nullptr, nullptr, &rd);
    check(used == 12 && rd.truncated == 1 && rd.truncated_opcode == 0x90, "truncated: vertex data past the end");
    std::vector<uint8_t> n = {0x50, 0x00, 0x41, 0x90, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    gx_shadow::RegFile fn;
    gx_shadow::parse(d.data(), 12, fn, "t", false, nullptr, nullptr, nullptr);
    gx_shadow::ParseResult rn;
    used = gx_shadow::parse(n.data(), n.size(), fn, "t", false, nullptr, nullptr, &rn);
    check(used == 0 && rn.truncated == 1, "truncated: indexed draw vertex data past the end");
    std::vector<uint8_t> x = {0x20, 0x00};
    gx_shadow::ParseResult rx;
    used = gx_shadow::parse(x.data(), x.size(), f, "t", false, nullptr, nullptr, &rx);
    check(used == 0 && rx.truncated == 1, "truncated: indexed load cut off");
}

/** Aurora extension commands: sizes, the copy source and array mapping, and unknown sub-commands. */
void test_aurora() {
    std::vector<uint8_t> s;
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x10);
    for (int i = 0; i < 13; i++)
        s.push_back(0x00);
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x35);
    put32(s, 8);
    put32(s, 4);
    put32(s, 640);
    put32(s, 480);
    s.push_back(0x50);
    s.push_back(0x10);
    s.push_back(0x00);
    for (int i = 0; i < 20; i++)
        s.push_back(0x00);
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x41);
    s.push_back(0x90);
    s.push_back(0x00);
    s.push_back(0x00);
    put32(s, 2);
    s.push_back(0x00);
    s.push_back(0x00);
    s.push_back(0x00);
    s.push_back(0x00);
    bp(s, 0x48000003u);
    s.push_back(0x50);
    s.push_back(0x0F);
    s.push_back(0xEE);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    const size_t used = gx_shadow::parse(
        s.data(), s.size(), f, "aurora", false, nullptr, [](const void*) -> uint32_t { return 0x00123400u; }, &r);
    check(f.cp_valid[0xA0] && f.cp[0xA0] == 0x00123400u, "aurora: array base mapped to CP A0");
    check(f.bp[0x49] == (4u << 10 | 8u) && f.bp[0x4A] == (479u << 10 | 639u), "aurora: copy source to BP 49/4A");
    check(f.bp[0x48] == 3u, "aurora: polygon offset and indexed draw sized, later write parsed");
    check(r.unknown == 1 && r.unknown_opcode == 0x50 && r.unknown_sub == 0x0FEE && used == s.size() - 3,
          "aurora: unknown sub-command recorded");
}

/** A sized draw and the variable-length debug commands are skipped by their own lengths. */
void test_aurora_sized() {
    std::vector<uint8_t> s;
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x40);
    s.push_back(0x00);
    put32(s, 3);
    for (int i = 0; i < 3; i++)
        s.push_back(0xAA);
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x20);
    s.push_back(0x00);
    s.push_back(0x03);
    for (int i = 0; i < 3; i++)
        s.push_back(0xBB);
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x22);
    s.push_back(0x00);
    s.push_back(0x00);
    s.push_back(0x50);
    s.push_back(0x00);
    s.push_back(0x3B);
    for (uint32_t value : {40u, 20u, 512u, 256u})
        put32(s, value);
    const auto command = [&](uint16_t sub, size_t bytes) {
        s.insert(s.end(), {0x50, static_cast<uint8_t>(sub >> 8), static_cast<uint8_t>(sub)});
        s.insert(s.end(), bytes, 0xCC);
    };
    command(gx_shadow::kAuroraLoadCopyPart, 16);
    command(gx_shadow::kAuroraSetTexImgPtr, 9);
    command(gx_shadow::kAuroraSetDrawsBlocking, 1);
    command(gx_shadow::kAuroraClear, 25);
    command(gx_shadow::kAuroraLoadProjectionFull, 64);
    command(gx_shadow::kAuroraReadbackCapturePeeks, 16);
    put32(s, 2);
    s.insert(s.end(), 1 + 2 * 13, 0xCC);
    command(gx_shadow::kAuroraReadbackCaptureCopies, 16);
    put32(s, 2);
    s.insert(s.end(), 2 * 16, 0xCC);
    bp(s, 0x47000005u);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    const size_t used = gx_shadow::parse(s.data(), s.size(), f, "t", false, nullptr, nullptr, &r);
    check(used == s.size() && r.unknown == 0 && r.truncated == 0, "sized: whole stream parsed");
    check(f.bp[0x47] == 5u, "sized: the write after the skipped commands is parsed");
}

/** A command cut off inside a display list counts as truncated and the caller's stream carries on. */
void test_truncated_in_list() {
    g_list.clear();
    bp(g_list, 0x46000001u);
    g_list.push_back(0x50);
    g_list.push_back(0x00);
    g_list.push_back(0x40);
    g_list.push_back(0x00);
    put32(g_list, 0xFFFFFF00u);
    std::vector<uint8_t> s;
    s.push_back(0x40);
    put32(s, kListAddress);
    put32(s, static_cast<uint32_t>(g_list.size()));
    bp(s, 0x47000002u);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    const size_t used = gx_shadow::parse(s.data(), s.size(), f, "game", false, resolve, nullptr, &r);
    check(used == s.size() && r.display_lists == 1 && r.truncated == 1, "list truncation: counted, caller parsed on");
    check(f.bp[0x46] == 1u && f.bp[0x47] == 2u, "list truncation: writes before and after both land");
}

/** Command and copy registers and non-state CP registers are not compared. */
void test_ignored() {
    std::vector<uint8_t> a, b;
    bp(a, 0x52000001u);
    cp(a, 0x20, 1u);
    bp(b, 0x52000002u);
    cp(b, 0x20, 2u);
    gx_shadow::RegFile fa, fb;
    gx_shadow::parse(a.data(), a.size(), fa, "game", false, nullptr, nullptr, nullptr);
    gx_shadow::parse(b.data(), b.size(), fb, "aurora", false, nullptr, nullptr, nullptr);
    gx_shadow::Comparator c;
    c.compare(fa, fb, 0);
    check(c.clean() == 1, "ignored: copy trigger and CP 20 differences are not reported");
}

void test_tlut_compared() {
    std::vector<uint8_t> a, b;
    bp(a, 0x98000200u);
    bp(b, 0x98000000u);
    gx_shadow::RegFile fa, fb;
    gx_shadow::parse(a.data(), a.size(), fa, "game", false, nullptr, nullptr, nullptr);
    gx_shadow::parse(b.data(), b.size(), fb, "aurora", false, nullptr, nullptr, nullptr);
    gx_shadow::Comparator c;
    c.compare(fa, fb, 0);
    check(c.clean() == 0, "TLUT register: a different TMEM offset is reported");
}

/** Appends an Aurora extension command header. */
void ext(std::vector<uint8_t>& s, uint16_t sub) {
    s.push_back(0x50);
    s.push_back(static_cast<uint8_t>(sub >> 8));
    s.push_back(static_cast<uint8_t>(sub));
}

/** Appends a big-endian u64. */
void put64(std::vector<uint8_t>& s, uint64_t v) {
    put32(s, static_cast<uint32_t>(v >> 32));
    put32(s, static_cast<uint32_t>(v));
}

/** Returns a synthetic physical address for any host pointer. */
uint32_t fake_phys(const void*) {
    return 0x00345600u;
}

/**
 * Builds a register-level texture copy (source 16,8 size 64x48, destination 0x00345600, box filter, clear, target
 * format code target with the intensity flag) and Aurora's command-level form of it (format fmt, size 32x24).
 */
void copy_streams(std::vector<uint8_t>& game, std::vector<uint8_t>& aurora, uint32_t target, bool intensity,
                  uint32_t fmt, bool depth) {
    if (depth)
        bp(game, 0x43000003u);
    bp(game, 0x49000000u | 8u << 10 | 16u);
    bp(game, 0x4A000000u | 47u << 10 | 63u);
    bp(game, 0x4B000000u | 0x00345600u >> 5);
    bp(game, 0x52000000u | (intensity ? 1u << 15 : 0u) | 1u << 11 | 1u << 9 | target << 3);
    ext(aurora, 0x35);
    put32(aurora, 16);
    put32(aurora, 8);
    put32(aurora, 64);
    put32(aurora, 48);
    ext(aurora, 0x36);
    put32(aurora, 32);
    put32(aurora, 24);
    put32(aurora, fmt);
    aurora.push_back(1);
    ext(aurora, 0x37);
    put64(aurora, 0x7F0000001000ull);
    bp(aurora, 0x52000000u | 1u << 11);
}

/** Compares one copy pair and returns whether every field was identical. */
bool copies_equal(uint32_t target, bool intensity, uint32_t fmt, bool depth) {
    std::vector<uint8_t> a, b;
    copy_streams(a, b, target, intensity, fmt, depth);
    gx_shadow::RegFile fa, fb;
    gx_shadow::ParseResult ra, rb;
    gx_shadow::parse(a.data(), a.size(), fa, "game", false, nullptr, nullptr, &ra);
    gx_shadow::parse(b.data(), b.size(), fb, "aurora", false, nullptr, fake_phys, &rb);
    gx_shadow::Comparator c;
    c.compare_copies(ra.copy_list, rb.copy_list, 1);
    return ra.copy_list.size() == 1 && rb.copy_list.size() == 1 && c.copies() == 1 && c.copies_clean() == 1;
}

/**
 * Texture copies: the register form and Aurora's command form of the same copy agree (RGB565; RA8 as target code 6;
 * I8 with the intensity flag at target code 2; a Z24X8 and a Z16 depth copy); a different format, a missing box filter,
 * another destination or a different clear are reported; display copies are only counted.
 */
void test_copies() {
    check(copies_equal(8, false, 0x4, false), "copy: RGB565 equal");
    check(copies_equal(6, false, 0x23, false), "copy: RA8 equal");
    check(copies_equal(2, true, 0x1, false), "copy: I8 equal");
    check(copies_equal(12, false, 0x16, true), "copy: Z24X8 equal");
    check(copies_equal(7, false, 0x13, true), "copy: Z16 equal, 0xB as a target");
    check(!copies_equal(6, false, 0x13, true), "copy: Z16 against target 3 reported");
    check(!copies_equal(8, false, 0x5, false), "copy: RGB5A3 against RGB565 reported");
    check(!copies_equal(12, false, 0x16, false), "copy: colour copy against a depth format reported");
    check(!copies_equal(2, false, 0x1, false), "copy: missing intensity flag reported");
    std::vector<uint8_t> a, b;
    copy_streams(a, b, 8, false, 0x4, false);
    a[a.size() - 2] &= static_cast<uint8_t>(~0x02u);
    gx_shadow::RegFile fa, fb;
    gx_shadow::ParseResult ra, rb;
    gx_shadow::parse(a.data(), a.size(), fa, "game", false, nullptr, nullptr, &ra);
    gx_shadow::parse(b.data(), b.size(), fb, "aurora", false, nullptr, fake_phys, &rb);
    gx_shadow::Comparator c;
    c.compare_copies(ra.copy_list, rb.copy_list, 1);
    check(c.copies() == 1 && c.copies_clean() == 0, "copy: missing box filter reported as a destination size");
    gx_shadow::RegFile fd;
    gx_shadow::ParseResult rd;
    std::vector<uint8_t> d;
    bp(d, 0x52000000u | 1u << 14 | 1u << 11);
    gx_shadow::parse(d.data(), d.size(), fd, "game", false, nullptr, nullptr, &rd);
    gx_shadow::Comparator cd;
    cd.compare_copies(rd.copy_list, {}, 1);
    check(rd.copy_list.size() == 1 && rd.copy_list[0].display && cd.copies() == 0 && cd.clean() == 0,
          "copy: a display copy is counted, not compared");
    std::vector<uint8_t> e;
    bp(e, 0x52000000u);
    gx_shadow::RegFile fe;
    gx_shadow::ParseResult re;
    gx_shadow::parse(e.data(), e.size(), fe, "game", false, nullptr, nullptr, &re);
    gx_shadow::Comparator ce;
    ce.compare_copies(re.copy_list, {}, 1);
    check(ce.copies() == 0 && ce.mismatches("copy count") == 1,
          "copy: a texture copy with no counterpart is a count mismatch, not a field compare");
}

/** With stop_at_draw, a draw command and Aurora's sized draw both end the parse with their header offset recorded. */
void test_stop_at_draw() {
    std::vector<uint8_t> s;
    bp(s, 0x47000001u);
    s.push_back(0x90);
    s.push_back(0x00);
    s.push_back(0x02);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    size_t used = gx_shadow::parse(s.data(), s.size(), f, "t", true, nullptr, nullptr, &r);
    check(r.draw && r.draw_at == 5 && r.draw_count == 2 && used == s.size(), "stop: draw header offset");
    std::vector<uint8_t> a;
    bp(a, 0x47000001u);
    ext(a, 0x40);
    a.push_back(0x98);
    put32(a, 0);
    gx_shadow::ParseResult ra;
    used = gx_shadow::parse(a.data(), a.size(), f, "t", true, nullptr, nullptr, &ra);
    check(ra.draw && ra.draw_at == 5 && ra.draw_cmd == 0x98 && ra.draw_count == 0xFFFF && used == a.size(),
          "stop: Aurora sized draw is a draw");
}

/** Vertex descriptor and VAT writes are located at top level and counted inside display lists; others are not. */
void test_vertex_format_writes() {
    g_list.clear();
    cp(g_list, 0x70, 1u);
    std::vector<uint8_t> s;
    cp(s, 0x30, 1u);
    cp(s, 0x50, 1u);
    s.push_back(0x40);
    put32(s, kListAddress);
    put32(s, static_cast<uint32_t>(g_list.size()));
    cp(s, 0x97, 1u);
    cp(s, 0xA0, 1u);
    gx_shadow::RegFile f;
    gx_shadow::ParseResult r;
    gx_shadow::parse(s.data(), s.size(), f, "game", false, resolve, nullptr, &r);
    check(r.vertex_format_at.size() == 2 && r.vertex_format_at[0] == 6 && r.vertex_format_at[1] == 21 &&
              r.vertex_format_in_lists == 1,
          "vertex format: CP 50 and 97 located, CP 70 in the list counted, CP 30 and A0 not");
}

/** Reads a whole file, or returns false. */
bool read_file(const char* path, std::vector<uint8_t>& out) {
    FILE* file = std::fopen(path, "rb");
    if (!file)
        return false;
    uint8_t buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof buffer, file)) > 0)
        out.insert(out.end(), buffer, buffer + n);
    const bool ok = !std::ferror(file);
    std::fclose(file);
    return ok;
}

/** Parses two command dumps in full and prints how their final register files differ. */
int compare_dumps(const char* first, const char* second) {
    std::vector<uint8_t> a, b;
    if (!read_file(first, a) || !read_file(second, b)) {
        std::fprintf(stderr, "cannot read %s or %s\n", first, second);
        return 2;
    }
    gx_shadow::RegFile fa, fb;
    gx_shadow::ParseResult ra, rb;
    const size_t ua = gx_shadow::parse(a.data(), a.size(), fa, "first", false, nullptr, nullptr, &ra);
    const size_t ub = gx_shadow::parse(b.data(), b.size(), fb, "second", false, nullptr, nullptr, &rb);
    std::printf("first : %zu of %zu bytes, %u unknown, %u truncated, %u display lists, %u copies\n", ua, a.size(),
                ra.unknown, ra.truncated, ra.display_lists, ra.copies);
    std::printf("second: %zu of %zu bytes, %u unknown, %u truncated, %u display lists, %u copies\n", ub, b.size(),
                rb.unknown, rb.truncated, rb.display_lists, rb.copies);
    gx_shadow::Comparator c;
    c.compare(fa, fb, 0);
    c.report();
    return 0;
}

} // namespace

/** Runs the parser and comparator tests, or with two dump paths compares those dumps. */
int main(int argc, char** argv) {
    if (argc == 3)
        return compare_dumps(argv[1], argv[2]);
    test_bp_mask();
    test_draw_skip();
    test_xf_list_unknown();
    test_compare();
    test_compare_coord_sizes();
    test_list_depth();
    test_truncated();
    test_aurora();
    test_aurora_sized();
    test_truncated_in_list();
    test_ignored();
    test_copies();
    test_vertex_format_writes();
    test_stop_at_draw();
    test_tlut_compared();
    return test_finish("gx_shadow tests passed");
}
