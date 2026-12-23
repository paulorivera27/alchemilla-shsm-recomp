// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace gx_copies {

/**
 * Returns the bytes a texture copy covers in memory: written texels per row and height rows, rows stride texels apart,
 * in the tiled layout of copy format format (8x8 texels per 32-byte tile at 4 bits, 8x4 at 8 bits, 4x4 at 16 bits, 4x4
 * in 64 bytes at 32 bits). That is every tile row but the last at the stride, then the last at the written width, so a
 * stride narrower than the written width gives overlapping rows. Returns 0 for a format it does not know.
 */
uint32_t byte_size(uint32_t stride, uint32_t written, uint32_t height, uint32_t format);

/** The size up to which fingerprint hashes the whole range, equal to XXH3_64bits of it. */
constexpr uint32_t kWholeLimit = 2048;

/**
 * Returns a fingerprint of size bytes at data: the whole range up to kWholeLimit (XXH3_64bits), above that 32 slices of
 * 64 bytes spread evenly from the first byte to the last.
 */
uint64_t fingerprint(const uint8_t* data, uint32_t size);

/**
 * Keeps, per guest address, the last texture copy made to it and a fingerprint of the guest memory the copy covers at
 * the time of the copy. Copies stay on the host, so the guest memory still holds what was there before; once it no
 * longer matches the fingerprint, the game or a disc read wrote there after the copy and a texture at that address
 * is the new memory, not the copy.
 */
class Tracker {
  public:
    /** Records a copy to phys covering size bytes at data; size 0 or no data records it without a fingerprint. */
    void copied(uint32_t phys, uint32_t size, const uint8_t* data);

    /** Returns whether the last copy to phys is still in force. */
    bool holds(uint32_t phys) const;

    /** Returns the bytes the copy to phys covers, 0 when there is none or its size is unknown. */
    uint32_t covered(uint32_t phys) const;

    /**
     * Forgets the copy to phys and returns true when data, the guest memory at phys over covered(phys) bytes, no
     * longer matches the fingerprint taken at the copy; returns false and keeps it otherwise or without a fingerprint.
     */
    bool drop_if_rewritten(uint32_t phys, const uint8_t* data);

    /** Returns the number of addresses with a copy in force. */
    size_t size() const { return entries_.size(); }

  private:
    struct Entry {
        uint32_t size = 0;
        uint64_t print = 0;
    };
    std::unordered_map<uint32_t, Entry> entries_;
};

} // namespace gx_copies
