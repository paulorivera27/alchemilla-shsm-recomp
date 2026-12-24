// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_copies.hpp"
#include "test_util.h"

#include <dolphin/gx/GXEnum.h>
#include <xxhash.h>

#include <algorithm>
#include <cstdint>
#include <vector>

/** Copies that land inside a texture loaded before are placed in it. */
static void test_parts() {
    constexpr uint32_t kBase = 0x100000;
    constexpr uint32_t kRow = 512 * 4 * 4;
    const gx_copies::Layout piece{512, GX_TF_RGBA8, 64, 128};
    const uint32_t at = kBase + 5 * kRow + 10 * 64;
    gx_copies::Textures textures;
    check(!textures.part_of(at, piece, 8), "without a texture a copy is no part");
    textures.loaded(kBase, 512, 256, GX_TF_RGBA8, 7);
    const auto part = textures.part_of(at, piece, 8);
    check(part && part->base == kBase && part->left == 40 && part->top == 20 && part->width == 512 &&
              part->height == 256,
          "a copy inside a texture gets its place from the tiled layout");
    check(!textures.part_of(kBase, piece, 8), "a copy at the texture's own address is no part");
    check(!textures.part_of(at + 32, piece, 8), "a copy that starts inside a tile is no part");
    check(!textures.part_of(at, {256, GX_TF_RGBA8, 64, 128}, 8), "another row stride is no part");
    check(!textures.part_of(at, {512, GX_TF_RGB565, 64, 128}, 8), "another format is no part");
    check(!textures.part_of(at, {512, GX_TF_RGBA8, 476, 128}, 8), "a copy past the right edge is no part");
    check(!textures.part_of(at, {512, GX_TF_RGBA8, 64, 240}, 8), "a copy past the bottom edge is no part");
    check(textures.part_of(at, {512, GX_TF_RGBA8, 472, 236}, 8).has_value(), "a copy that ends at the edges is a part");
    textures.loaded(at, 64, 128, GX_TF_RGBA8, 7);
    check(!textures.part_of(at, piece, 8), "a texture of its own loaded later makes the copy no part");
    textures.loaded(kBase, 512, 256, GX_TF_RGBA8, 7);
    check(textures.part_of(at, piece, 8).has_value(), "the larger texture loaded again takes the copy");
    textures.loaded(kBase - kRow, 512, 256, GX_TF_RGBA8, 7);
    check(textures.part_of(at, piece, 8)->base == kBase - kRow, "of two textures the last loaded one takes the copy");

    check(!textures.part_of(at, piece, 9), "a texture last loaded two frames ago is no longer looked at");

    gx_copies::Tracker tracker;
    tracker.copied(at, 0, nullptr, piece);
    check(tracker.forget(at) && !tracker.holds(at) && !tracker.forget(at), "a forgotten copy is no longer in force");
}

int main() {
    test_parts();
    check(gx_copies::byte_size(640, 640, 480, GX_TF_RGBA8) == 640u * 480u * 4u,
          "a 32-bit copy takes 4 bytes per texel");
    check(gx_copies::byte_size(320, 320, 240, GX_TF_RGB565) == 320u * 240u * 2u,
          "a 16-bit copy takes 2 bytes per texel");
    check(gx_copies::byte_size(64, 64, 64, GX_CTF_R8) == 64u * 64u, "an 8-bit copy takes 1 byte per texel");
    check(gx_copies::byte_size(64, 64, 64, GX_CTF_R4) == 64u * 64u / 2u, "a 4-bit copy takes half a byte per texel");
    check(gx_copies::byte_size(5, 5, 3, GX_TF_RGBA8) == 2u * 1u * 64u, "32-bit copies round up to whole 4x4 tiles");
    check(gx_copies::byte_size(9, 9, 5, GX_CTF_A8) == 2u * 2u * 32u, "8-bit copies round up to whole 8x4 tiles");
    check(gx_copies::byte_size(9, 9, 9, GX_TF_I4) == 2u * 2u * 32u, "4-bit copies round up to whole 8x8 tiles");
    check(gx_copies::byte_size(128, 64, 8, GX_TF_RGB565) == (32u + 16u) * 32u,
          "a stride wider than the copy ends at the written width of the last row");
    check(gx_copies::byte_size(32, 64, 8, GX_TF_RGB565) == (8u + 16u) * 32u,
          "a stride narrower than the copy gives overlapping rows");
    check(gx_copies::byte_size(64, 64, 64, GX_TF_CMPR) == 0, "a format no copy writes has no size");
    check(gx_copies::byte_size(64, 0, 64, GX_TF_RGBA8) == 0 && gx_copies::byte_size(64, 64, 0, GX_TF_RGBA8) == 0,
          "an empty copy has no size");

    std::vector<uint8_t> ram(640 * 480 * 4, 0x5A);
    const uint32_t big = static_cast<uint32_t>(ram.size());
    const uint64_t before = gx_copies::fingerprint(ram.data(), big);
    ram[0] ^= 1;
    check(gx_copies::fingerprint(ram.data(), big) != before, "a change in the first byte changes the fingerprint");
    ram[0] ^= 1;
    ram[big - 1] ^= 1;
    check(gx_copies::fingerprint(ram.data(), big) != before, "a change in the last byte changes the fingerprint");
    ram[big - 1] ^= 1;
    check(gx_copies::fingerprint(ram.data(), big) == before, "the same bytes give the same fingerprint");
    std::vector<uint8_t> small(100, 1);
    const uint64_t small_print = gx_copies::fingerprint(small.data(), 100);
    small[57] = 2;
    check(gx_copies::fingerprint(small.data(), 100) != small_print, "a small range is fingerprinted whole");
    check(gx_copies::fingerprint(small.data(), 100) == XXH3_64bits(small.data(), 100),
          "a range up to the whole limit is fingerprinted as its XXH3 hash");

    gx_copies::Tracker tracker;
    const uint32_t size = gx_copies::byte_size(640, 640, 480, GX_TF_RGBA8);
    check(!tracker.holds(0x1000) && tracker.covered(0x1000) == 0, "an address with no copy holds none");
    tracker.copied(0x1000, size, ram.data());
    check(tracker.holds(0x1000) && tracker.covered(0x1000) == size && tracker.size() == 1, "a copy is held");
    check(!tracker.drop_if_rewritten(0x1000, ram.data()) && tracker.holds(0x1000),
          "a copy whose memory is unchanged stays");
    check(!tracker.drop_if_rewritten(0x1000, nullptr) && tracker.holds(0x1000), "a copy without memory to read stays");
    for (uint8_t& byte : ram)
        byte = static_cast<uint8_t>(&byte - ram.data());
    check(tracker.drop_if_rewritten(0x1000, ram.data()) && !tracker.holds(0x1000) && tracker.size() == 0,
          "a copy whose memory was rewritten is dropped");
    check(!tracker.drop_if_rewritten(0x1000, ram.data()), "a dropped copy is not dropped twice");

    tracker.copied(0x2000, size, ram.data());
    ram[size / 2] ^= 0xFF;
    tracker.copied(0x2000, size, ram.data());
    check(!tracker.drop_if_rewritten(0x2000, ram.data()), "a new copy takes a new fingerprint");
    tracker.copied(0x3000, 0, ram.data());
    ram.assign(ram.size(), 0);
    check(!tracker.drop_if_rewritten(0x3000, ram.data()) && tracker.holds(0x3000),
          "a copy of unknown size stays until the next copy there");
    tracker.copied(0x4000, size, nullptr);
    check(tracker.covered(0x4000) == 0 && tracker.holds(0x4000), "a copy without readable memory has no fingerprint");

    gx_copies::Tracker layouts;
    const gx_copies::Layout outer{320, GX_TF_RGBA8, 320, 240};
    const uint32_t outer_size = gx_copies::byte_size(320, 320, 240, GX_TF_RGBA8);
    check(layouts.fit(0x5000, outer) == gx_copies::Fit::none, "an address with no copy has nothing to fit into");
    layouts.copied(0x5000, outer_size, ram.data(), outer);
    check(layouts.fit(0x5000, outer) == gx_copies::Fit::same, "a copy of the same layout is the same copy again");
    check(layouts.fit(0x5000, gx_copies::Layout{320, GX_TF_RGBA8, 320, 120}) == gx_copies::Fit::inside,
          "a copy smaller in one side lands inside");
    check(layouts.fit(0x5000, gx_copies::Layout{320, GX_TF_RGBA8, 160, 120}) == gx_copies::Fit::inside,
          "a smaller copy with the same stride lands inside");
    check(layouts.fit(0x5000, gx_copies::Layout{160, GX_TF_RGBA8, 160, 120}) == gx_copies::Fit::inside_other_stride,
          "a smaller copy packed at its own width lies another stride apart");
    check(layouts.fit(0x5000, gx_copies::Layout{0, GX_TF_RGBA8, 160, 120}) == gx_copies::Fit::inside_other_stride,
          "a smaller copy of unknown stride is not composed");
    check(layouts.fit(0x5000, gx_copies::Layout{640, GX_TF_RGBA8, 640, 36}) == gx_copies::Fit::replaces,
          "a wider copy replaces");
    check(layouts.fit(0x5000, gx_copies::Layout{320, GX_TF_RGB565, 160, 120}) == gx_copies::Fit::replaces,
          "a copy of another format replaces");
    const uint32_t inner_size = gx_copies::byte_size(320, 160, 120, GX_TF_RGBA8);
    layouts.copied(0x5000, std::max(inner_size, outer_size), ram.data(), gx_copies::Layout{320, GX_TF_RGBA8, 160, 120});
    check(layouts.covered(0x5000) == outer_size, "a composed copy keeps the larger coverage");
    check(layouts.fit(0x5000, outer) == gx_copies::Fit::same, "a composed copy keeps the outer layout");
    layouts.copied(0x5000, inner_size, ram.data(), gx_copies::Layout{640, GX_TF_RGBA8, 640, 36});
    check(layouts.fit(0x5000, outer) == gx_copies::Fit::replaces, "a replacing copy takes its own layout");

    gx_copies::Tracker back;
    const gx_copies::Layout depth{64, GX_TF_Z16, 64, 64};
    const uint32_t depth_size = gx_copies::byte_size(64, 64, 64, GX_TF_Z16);
    check(back.layout(0x6000) == nullptr, "an address with no copy has no layout");
    back.copied(0x6000, depth_size, ram.data(), depth);
    check(back.layout(0x6000) && back.layout(0x6000)->stride == 64 && back.layout(0x6000)->format == GX_TF_Z16,
          "a copy keeps its layout");
    check(!back.rewritten(0x6000, ram.data()), "untouched memory is not rewritten");
    ram[7] ^= 0xFF;
    check(back.rewritten(0x6000, ram.data()), "a write after the copy is seen without dropping it");
    check(back.layout(0x6000) != nullptr, "seeing a rewrite keeps the copy");
    back.written_back(0x6000, ram.data());
    check(!back.drop_if_rewritten(0x6000, ram.data()), "memory written back for a copy is not a rewrite");
    ram[7] ^= 0xFF;
    check(back.drop_if_rewritten(0x6000, ram.data()), "a later write after a write-back is a rewrite");
    back.written_back(0x6000, ram.data());
    check(back.layout(0x6000) == nullptr, "a write-back without a copy in force records nothing");

    check(gx_copies::read_back_stride(512, 256, 128) == 512, "a read-back takes its own stride first");
    check(gx_copies::read_back_stride(0, 256, 128) == 256,
          "a copy sent by name, with no register stride, takes its recorded stride over the packed row");
    check(gx_copies::read_back_stride(0, 0, 128) == 128, "else the rows are packed");
    check(gx_copies::read_back_span(4, 128, 512) == 3u * 512 + 128, "rows span to the end of the last one");
    check(gx_copies::read_back_span(0, 128, 512) == 0 && gx_copies::read_back_span(4, 0, 512) == 0,
          "no rows or bytes span nothing");

    return test_finish("gx copies tests passed");
}
