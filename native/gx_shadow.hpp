// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

namespace gx_shadow {

/** Returns guest memory for a physical range, or nullptr. */
using ResolveFn = const uint8_t* (*)(uint32_t physical, uint32_t size);

/** Converts a host pointer into guest memory back to a physical address, or 0xFFFFFFFF. */
using HostToPhysFn = uint32_t (*)(const void* host);

/** The BP, CP and XF register state one command stream has produced, with the writer of each. */
struct RegFile {
    std::array<uint32_t, 256> bp{};
    std::array<uint32_t, 256> cp{};
    std::array<uint32_t, 0x1100> xf{};
    std::bitset<256> bp_valid;
    std::bitset<256> cp_valid;
    std::bitset<0x1100> xf_valid;
    std::array<const char*, 256> bp_by{};
    std::array<const char*, 256> cp_by{};
    std::array<const char*, 0x1100> xf_by{};
    uint32_t bp_mask = 0xFFFFFF;

    /** Applies a BP write, honouring a pending mask from register 0xFE. */
    void bp_write(uint32_t raw, const char* who);
    /** Applies a CP register write. */
    void cp_write(uint8_t reg, uint32_t value, const char* who);
    /** Applies an XF memory or register write. */
    void xf_write(uint32_t addr, uint32_t value, const char* who);
    /** Returns the vertex size of vertex format fmt under the current VCD and VAT. */
    uint32_t vertex_size(uint8_t fmt) const;
};

/** What one parse saw besides register writes. */
struct ParseResult {
    bool draw = false;
    uint8_t draw_cmd = 0;
    uint16_t draw_count = 0;
    uint32_t display_lists = 0;
    uint32_t copies = 0;
    uint32_t unknown = 0;
    uint8_t unknown_opcode = 0;
    uint16_t unknown_sub = 0;
    uint32_t truncated = 0;
    uint8_t truncated_opcode = 0;
    uint32_t lists_too_deep = 0;
};

/**
 * Parses a command stream into file and returns the bytes used. Display lists are followed through resolve up to 16
 * levels deep; their writes carry the caller's who, their counts add to out, and vertex data inside them is skipped.
 * With stop_at_draw the top-level stream ends at its first draw header. Aurora extension commands are mapped back to
 * retail registers through to_phys. A command cut off by the end of the stream, or naming data past it, ends the parse
 * at its start and counts as truncated; a command that cannot be sized counts as unknown.
 * Aurora extension headers and host pointers are read big-endian; a stream written in host byte order would be
 * misread (unchecked against Aurora's host-order API).
 */
size_t parse(const uint8_t* data, size_t size, RegFile& file, const char* who, bool stop_at_draw, ResolveFn resolve,
             HostToPhysFn to_phys, ParseResult* out);

/** One register that differed between the game and Aurora at a draw. */
struct Mismatch {
    uint64_t count = 0;
    uint32_t game_value = 0;
    uint32_t aurora_value = 0;
    bool game_valid = false;
    bool aurora_valid = false;
    std::string game_by;
    std::string aurora_by;
    uint64_t first_draw = 0;
};

/** Accumulates register differences across compare points. */
class Comparator {
  public:
    /** Compares the two files at a draw or copy and records every differing register. */
    void compare(const RegFile& game, const RegFile& aurora, uint64_t draw_index);
    /** Prints the comparison summary. */
    void report() const;
    /** Returns the number of compare points. */
    uint64_t compares() const { return compares_; }
    /** Returns the compare points where every register both sides wrote was identical. */
    uint64_t clean() const { return clean_; }

  private:
    void note(const std::string& key, uint32_t gv, bool gvalid, const char* gby, uint32_t av, bool avalid,
              const char* aby, uint64_t draw_index);
    std::map<std::string, Mismatch> mismatches_;
    uint64_t compares_ = 0;
    uint64_t clean_ = 0;
};

} // namespace gx_shadow
