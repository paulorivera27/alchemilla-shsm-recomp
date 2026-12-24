// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_copies.hpp"

#include <dolphin/gx/GXEnum.h>
#include <xxhash.h>

namespace gx_copies {

namespace {

constexpr uint32_t kSlices = 32;
constexpr uint32_t kSlice = 64;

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

} // namespace

uint32_t byte_size(uint32_t stride, uint32_t written, uint32_t height, uint32_t format) {
    const uint32_t bits = bits_per_texel(format);
    if (bits == 0 || written == 0 || height == 0)
        return 0;
    const uint32_t tile_w = bits == 4 ? 8u : bits == 8 ? 8u : 4u;
    const uint32_t tile_h = bits == 4 ? 8u : 4u;
    const uint32_t tile_bytes = bits == 32 ? 64u : 32u;
    const uint64_t rows = (height + tile_h - 1) / tile_h;
    const uint64_t row_tiles = (stride + tile_w - 1) / tile_w;
    const uint64_t last_tiles = (written + tile_w - 1) / tile_w;
    const uint64_t bytes = ((rows - 1) * row_tiles + last_tiles) * tile_bytes;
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

} // namespace gx_copies
