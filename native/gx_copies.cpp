// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_copies.hpp"

#include <dolphin/gx/GXEnum.h>
#include <xxhash.h>

namespace gx_copies {

namespace {

constexpr uint32_t kSlices = 32;
constexpr uint32_t kSlice = 64;
constexpr uint32_t kTextureSizeMax = 1024;

/** Returns the bits per texel of copy format format, 0 when unknown. */
uint32_t bits_per_texel(uint32_t format) {
    switch (format) {
    case GX_TF_I4:
    case GX_CTF_R4:
    case GX_CTF_Z4:
        return 4;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_Z8:
    case GX_CTF_RA4:
    case GX_CTF_A8:
    case GX_CTF_R8:
    case GX_CTF_G8:
    case GX_CTF_B8:
    case GX_CTF_Z8M:
    case GX_CTF_Z8L:
        return 8;
    case GX_TF_IA8:
    case GX_TF_RGB565:
    case GX_TF_RGB5A3:
    case GX_TF_Z16:
    case GX_CTF_RA8:
    case GX_CTF_RG8:
    case GX_CTF_GB8:
    case GX_CTF_Z16L:
        return 16;
    case GX_TF_RGBA8:
    case GX_TF_Z24X8:
    case GX_CTF_YUVA8:
        return 32;
    default:
        return 0;
    }
}

/** The tile of a copy format: width and height in texels and bytes; bytes 0 for an unknown format. */
struct Tile {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytes = 0;
};

/** Returns the tile of copy format format. */
Tile tile_of(uint32_t format) {
    switch (bits_per_texel(format)) {
    case 4:
        return {8, 8, 32};
    case 8:
        return {8, 4, 32};
    case 16:
        return {4, 4, 32};
    case 32:
        return {4, 4, 64};
    default:
        return {};
    }
}

} // namespace

uint32_t byte_size(uint32_t stride, uint32_t written, uint32_t height, uint32_t format) {
    const Tile tile = tile_of(format);
    if (tile.bytes == 0 || written == 0 || height == 0)
        return 0;
    const uint64_t rows = (height + tile.height - 1) / tile.height;
    const uint64_t row_tiles = (stride + tile.width - 1) / tile.width;
    const uint64_t last_tiles = (written + tile.width - 1) / tile.width;
    const uint64_t bytes = ((rows - 1) * row_tiles + last_tiles) * tile.bytes;
    return bytes > UINT32_MAX ? 0 : static_cast<uint32_t>(bytes);
}

uint32_t read_back_stride(uint32_t given, uint32_t recorded, uint32_t packed) {
    if (given != 0)
        return given;
    return recorded != 0 ? recorded : packed;
}

uint64_t read_back_span(uint32_t rows, uint32_t row_bytes, uint32_t stride) {
    if (rows == 0 || row_bytes == 0)
        return 0;
    return static_cast<uint64_t>(rows - 1) * stride + row_bytes;
}

uint64_t fingerprint(const uint8_t* data, uint32_t size) {
    if (size <= kWholeLimit)
        return XXH3_64bits(data, size);
    uint64_t print = size;
    const uint64_t span = size - kSlice;
    for (uint32_t i = 0; i < kSlices; i++)
        print = XXH3_64bits_withSeed(data + span * i / (kSlices - 1), kSlice, print);
    return print;
}

Fit Tracker::fit(uint32_t phys, const Layout& layout) const {
    const auto it = entries_.find(phys);
    if (it == entries_.end())
        return Fit::none;
    const Layout& outer = it->second.layout;
    if (layout.format != outer.format || layout.width > outer.width || layout.height > outer.height)
        return Fit::replaces;
    if (layout.stride == 0 || layout.stride != outer.stride)
        return Fit::inside_other_stride;
    return layout.width == outer.width && layout.height == outer.height ? Fit::same : Fit::inside;
}

void Tracker::copied(uint32_t phys, uint32_t size, const uint8_t* data, const Layout& layout) {
    const bool inside = fit(phys, layout) == Fit::inside;
    Entry& entry = entries_[phys];
    entry.size = data ? size : 0;
    entry.print = entry.size ? fingerprint(data, entry.size) : 0;
    if (!inside)
        entry.layout = layout;
}

bool Tracker::holds(uint32_t phys) const {
    return entries_.count(phys) != 0;
}

uint32_t Tracker::covered(uint32_t phys) const {
    const auto it = entries_.find(phys);
    return it == entries_.end() ? 0 : it->second.size;
}

const Layout* Tracker::layout(uint32_t phys) const {
    const auto it = entries_.find(phys);
    return it == entries_.end() ? nullptr : &it->second.layout;
}

void Tracker::written_back(uint32_t phys, const uint8_t* data) {
    const auto it = entries_.find(phys);
    if (it == entries_.end() || it->second.size == 0 || !data)
        return;
    it->second.print = fingerprint(data, it->second.size);
}

bool Tracker::rewritten(uint32_t phys, const uint8_t* data) const {
    const auto it = entries_.find(phys);
    if (it == entries_.end() || it->second.size == 0 || !data)
        return false;
    return fingerprint(data, it->second.size) != it->second.print;
}

bool Tracker::drop_if_rewritten(uint32_t phys, const uint8_t* data) {
    const auto it = entries_.find(phys);
    if (it == entries_.end() || it->second.size == 0 || !data)
        return false;
    if (fingerprint(data, it->second.size) == it->second.print)
        return false;
    entries_.erase(it);
    return true;
}

bool Tracker::forget(uint32_t phys) {
    return entries_.erase(phys) != 0;
}

void Textures::loaded(uint32_t phys, uint32_t width, uint32_t height, uint32_t format, uint64_t frame) {
    entries_[phys] = {width, height, format, ++loads_, frame};
}

std::optional<Part> Textures::part_of(uint32_t phys, const Layout& layout, uint64_t frame) const {
    const Tile tile = tile_of(layout.format);
    if (tile.bytes == 0 || layout.format >= GX_TF_Z8 || layout.stride == 0 || layout.width == 0 || layout.height == 0)
        return std::nullopt;
    const uint32_t row_tiles = (layout.stride + tile.width - 1) / tile.width;
    const uint32_t row_bytes = row_tiles * tile.bytes;
    const uint32_t reach = row_bytes * ((kTextureSizeMax + tile.height - 1) / tile.height);
    const auto own = entries_.find(phys);
    uint64_t newest = own == entries_.end() ? 0 : own->second.order;
    std::optional<Part> part;
    for (auto it = entries_.lower_bound(phys > reach ? phys - reach : 0); it != entries_.end() && it->first < phys;
         ++it) {
        const Entry& whole = it->second;
        const uint32_t offset = phys - it->first;
        if (whole.order <= newest || whole.frame + 1 < frame || whole.format != layout.format ||
            (whole.width + tile.width - 1) / tile.width != row_tiles || offset % row_bytes % tile.bytes != 0)
            continue;
        const uint32_t left = offset % row_bytes / tile.bytes * tile.width;
        const uint32_t top = offset / row_bytes * tile.height;
        if (left + layout.width > whole.width || top + layout.height > whole.height)
            continue;
        newest = whole.order;
        part = Part{it->first, whole.width, whole.height, left, top};
    }
    return part;
}

} // namespace gx_copies
