// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <unordered_map>

namespace gx_copies {

/**
 * Returns the bytes a texture copy covers in memory: written texels per row and height rows, rows stride texels apart,
 * in the tiled layout of copy format format (8x8 texels per 32-byte tile at 4 bits, 8x4 at 8 bits, 4x4 at 16 bits, 4x4
 * in 64 bytes at 32 bits). That is every tile row but the last at the stride, then the last at the written width, so a
 * stride narrower than the written width gives overlapping rows. Returns 0 for a format it does not know.
 */
uint32_t byte_size(uint32_t stride, uint32_t written, uint32_t height, uint32_t format);

/**
 * Returns the bytes between the tile rows of a copy read back: given, the stride of the copy's own registers, else
 * recorded, the stride of the copy recorded at its address, else packed, the whole copy's tile row. 0 means unknown.
 */
uint32_t read_back_stride(uint32_t given, uint32_t recorded, uint32_t packed);

/** Returns the bytes rows tile rows of row_bytes, stride bytes apart, span in memory; 0 without rows or bytes. */
uint64_t read_back_span(uint32_t rows, uint32_t row_bytes, uint32_t stride);

/** The size up to which fingerprint hashes the whole range, equal to XXH3_64bits of it. */
constexpr uint32_t kWholeLimit = 2048;

/**
 * Returns a fingerprint of size bytes at data: the whole range up to kWholeLimit (XXH3_64bits), above that 32 slices of
 * 64 bytes spread evenly from the first byte to the last.
 */
uint64_t fingerprint(const uint8_t* data, uint32_t size);

/** The memory layout of a texture copy: row stride in texels, copy format, written width and height; stride 0 is
 * unknown. */
struct Layout {
    uint32_t stride = 0;
    uint32_t format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

/** How a new copy relates to the copy in force at its address. */
enum class Fit {
    none,
    same,
    inside,
    inside_other_stride,
    replaces,
};

/**
 * Keeps, per guest address, the last texture copy made to it and a fingerprint of the guest memory the copy covers at
 * the time of the copy. Copies stay on the host, so the guest memory still holds what was there before; once it no
 * longer matches the fingerprint, the game or a disc read wrote there after the copy and a texture at that address
 * is the new memory, not the copy.
 */
class Tracker {
  public:
    /**
     * Returns how a copy of layout to phys relates to the copy in force there: none without one; same for the same
     * layout; inside when it is no larger in both sides and smaller in one, of the same format and stride, so it lands
     * in the top-left corner of the same memory;
     * inside_other_stride when it is no larger and of the same format but its rows lie another stride apart (or a
     * stride is unknown); replaces otherwise.
     */
    Fit fit(uint32_t phys, const Layout& layout) const;

    /**
     * Records a copy of layout to phys covering size bytes at data; size 0 or no data records it without a
     * fingerprint. A copy that fits inside the one in force keeps that copy's layout, and size should then cover the
     * larger of the two (Aurora may still replace it when the scaled size does not fit its texture; the check then
     * covers more memory than the copy, which only makes a drop more likely).
     */
    void copied(uint32_t phys, uint32_t size, const uint8_t* data, const Layout& layout = {});

    /** Returns whether the last copy to phys is still in force. */
    bool holds(uint32_t phys) const;

    /** Returns the bytes the copy to phys covers, 0 when there is none or its size is unknown. */
    uint32_t covered(uint32_t phys) const;

    /** Returns the layout of the copy to phys, or nullptr when there is none. */
    const Layout* layout(uint32_t phys) const;

    /**
     * Takes a new fingerprint of the copy to phys from data, the guest memory at phys over covered(phys) bytes, after
     * the copy's own texels were written there, so they do not count as a rewrite. Does nothing without a copy,
     * coverage or data.
     */
    void written_back(uint32_t phys, const uint8_t* data);

    /**
     * Forgets the copy to phys and returns true when data, the guest memory at phys over covered(phys) bytes, no
     * longer matches the fingerprint taken at the copy; returns false and keeps it otherwise or without a fingerprint.
     */
    bool drop_if_rewritten(uint32_t phys, const uint8_t* data);

    /** Forgets the copy to phys; returns whether there was one. */
    bool forget(uint32_t phys);

    /**
     * Returns whether data, the guest memory at phys over covered(phys) bytes, no longer matches the fingerprint of the
     * copy to phys; false without a copy, a fingerprint or data.
     */
    bool rewritten(uint32_t phys, const uint8_t* data) const;

    /** Returns the number of addresses with a copy in force. */
    size_t size() const { return entries_.size(); }

  private:
    struct Entry {
        uint32_t size = 0;
        uint64_t print = 0;
        Layout layout;
    };
    std::unordered_map<uint32_t, Entry> entries_;
};

/** The place of a copy inside a larger texture: the texture's address and size, and the copy's first texel in it. */
struct Part {
    uint32_t base = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t left = 0;
    uint32_t top = 0;
};

/** Remembers the last texture loaded from each guest address, to find the texture a copy lands inside. */
class Textures {
  public:
    /** Records a load of the texture at phys in frame frame: size in texels and texture format. */
    void loaded(uint32_t phys, uint32_t width, uint32_t height, uint32_t format, uint64_t frame);

    /**
     * Returns the place of a colour copy of layout to phys in the most recently loaded texture of the same format and
     * row stride that holds the whole copy, starts before it and was loaded in frame frame or the one before, or
     * nothing: also when the texture that starts at phys itself was loaded later than that one, or when the copy does
     * not start on a tile of it.
     */
    std::optional<Part> part_of(uint32_t phys, const Layout& layout, uint64_t frame) const;

  private:
    struct Entry {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        uint64_t order = 0;
        uint64_t frame = 0;
    };
    std::map<uint32_t, Entry> entries_;
    uint64_t loads_ = 0;
};

} // namespace gx_copies
