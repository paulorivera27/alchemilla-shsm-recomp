// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace gx_shadow {

/** The subcommands of Aurora's command stream that parse reads; gx_hooks.cpp checks them against Aurora's header. */
enum AuroraCommand : uint16_t {
    kAuroraLoadViewportRender = 0x01,
    kAuroraLoadScissorRender = 0x02,
    kAuroraLoadProjectionFull = 0x03,
    kAuroraLoadArrayBase = 0x10,
    kAuroraDebugGroupPush = 0x20,
    kAuroraDebugGroupPop = 0x21,
    kAuroraDebugMarkerInsert = 0x22,
    kAuroraLoadTexObj = 0x30,
    kAuroraLoadTlut = 0x31,
    kAuroraDestroyTexObj = 0x32,
    kAuroraDestroyTlut = 0x33,
    kAuroraDestroyCopyTex = 0x34,
    kAuroraLoadCopySrc = 0x35,
    kAuroraLoadCopyDst = 0x36,
    kAuroraLoadCopyDest = 0x37,
    kAuroraSetTexImgPtr = 0x38,
    kAuroraBeginOffscreen = 0x39,
    kAuroraEndOffscreen = 0x3A,
    kAuroraLoadDispCopySrc = 0x3B,
    kAuroraDrawSized = 0x40,
    kAuroraDrawIndexed = 0x41,
    kAuroraSetDrawsBlocking = 0x42,
    kAuroraReadbackCapturePeeks = 0x50,
    kAuroraReadbackCaptureCopies = 0x51,
    kAuroraClear = 0x52,
    kAuroraLoadCopyPart = 0x60,
    kAuroraSetPolygonOffset = 0x1000,
};

/** Returns guest memory for a physical range, or nullptr. */
using ResolveFn = const uint8_t* (*)(uint32_t physical, uint32_t size);

/** Converts a host pointer into guest memory back to a physical address, or 0xFFFFFFFF. */
using HostToPhysFn = uint32_t (*)(const void* host);

/**
 * One EFB copy as Aurora's command decoder performs it. The format is the hardware target format with the intensity
 * flag in bit 4 and the depth flag in bit 5; the trigger's automatic conversion bit is not kept (Aurora's decoder
 * ignores it). The destination size is the copy source, halved and rounded up with the box filter, as Aurora's raw
 * decoder derives it.
 */
struct Copy {
    bool display = false;
    bool clear = false;
    uint32_t source = 0;
    uint32_t source_size = 0;
    uint32_t dest = 0;
    uint32_t format = 0;
    uint32_t dest_size = 0;
};

/**
 * Returns the hardware copy format (target format, intensity bit 4, depth bit 5) of an API texture format. The 16-bit
 * depth format is 0xB as a copy target.
 */
uint32_t copy_format_of(uint32_t tex_format);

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
    bool ext_copy_dst = false;
    uint32_t ext_dst_width = 0;
    uint32_t ext_dst_height = 0;
    uint32_t ext_dst_format = 0;
    bool ext_copy_dest = false;
    uint32_t ext_dest = 0;

    /** Applies a BP write, honouring a pending mask from register 0xFE. */
    void bp_write(uint32_t raw, const char* who);
    /** Applies a CP register write. */
    void cp_write(uint8_t reg, uint32_t value, const char* who);
    /** Applies an XF memory or register write. */
    void xf_write(uint32_t addr, uint32_t value, const char* who);
    /** Returns the vertex size of vertex format fmt under the current VCD and VAT. */
    uint32_t vertex_size(uint8_t fmt) const;
    /**
     * Returns the copy that copy trigger value starts. Source rectangle from BP 49/4A. Destination address, format and
     * size from Aurora's copy commands once a stream has sent them (they then stay in use for the rest of the stream),
     * otherwise from BP 4B, the trigger (a depth copy when the pixel format in BP 43 is Z24) and the source size,
     * halved and rounded up when the trigger asks for the box filter.
     */
    Copy copy_at(uint32_t trigger) const;
};

/** What one parse saw besides register writes. */
struct ParseResult {
    bool draw = false;
    uint8_t draw_cmd = 0;
    uint16_t draw_count = 0;
    size_t draw_at = 0;
    uint32_t display_lists = 0;
    uint32_t copies = 0;
    uint32_t unknown = 0;
    uint8_t unknown_opcode = 0;
    uint16_t unknown_sub = 0;
    uint32_t truncated = 0;
    uint8_t truncated_opcode = 0;
    uint32_t lists_too_deep = 0;
    std::vector<Copy> copy_list;
    std::vector<size_t> vertex_format_at;
    uint32_t vertex_format_in_lists = 0;
};

/**
 * Parses a command stream into file and returns the bytes used. Display lists are followed through resolve up to 16
 * levels deep; their writes carry the caller's who, their counts add to out, and vertex data inside them is skipped.
 * With stop_at_draw the top-level stream ends after its first draw header (a draw command, or Aurora's sized draw
 * extension, whose count is then 0xFFFF), whose offset is kept in draw_at. Writes to the CP registers that set the
 * vertex size are recorded by the offset of their command in the top-level stream, or counted when inside a display
 * list. Aurora extension commands are mapped back to retail registers through to_phys. A command cut off by the end of
 * the stream, or naming data past it, ends the parse at its start and counts as truncated; a command that cannot be
 * sized counts as unknown. Aurora extension headers and host pointers are read big-endian; a stream written in host
 * byte order would be misread (unchecked against Aurora's host-order API).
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
    /**
     * Compares the two files at a draw or display-list call and records every differing register. The size registers of
     * a texture coordinate that no TEV stage with a texture and no indirect stage of either file samples with are
     * recorded as "BP xx unused coordinate" and leave the compare point clean.
     */
    void compare(const RegFile& game, const RegFile& aurora, uint64_t draw_index);
    /**
     * Compares the texture copies of one call field by field, in order. Display copies are only counted: Aurora's API
     * sends nothing for them and the frame is presented from Aurora's EFB.
     */
    void compare_copies(const std::vector<Copy>& game, const std::vector<Copy>& aurora, uint64_t draw_index);
    /** Prints the comparison summary. */
    void report() const;
    /** Returns the number of compare points. */
    uint64_t compares() const { return compares_; }
    /** Returns the compare points where every register both sides wrote was identical. */
    uint64_t clean() const { return clean_; }
    /** Returns the texture copies compared. */
    uint64_t copies() const { return copies_; }
    /** Returns the texture copies with every field identical. */
    uint64_t copies_clean() const { return copies_clean_; }
    /** Returns how often the difference named key (a register such as "BP 4A" or a copy field) was recorded. */
    uint64_t mismatches(const std::string& key) const {
        const auto it = mismatches_.find(key);
        return it == mismatches_.end() ? 0 : it->second.count;
    }

  private:
    void note(const std::string& key, uint32_t gv, bool gvalid, const char* gby, uint32_t av, bool avalid,
              const char* aby, uint64_t draw_index);
    std::map<std::string, Mismatch> mismatches_;
    uint64_t compares_ = 0;
    uint64_t clean_ = 0;
    uint64_t copies_ = 0;
    uint64_t copies_clean_ = 0;
    uint64_t display_copies_ = 0;
    uint64_t display_clears_ = 0;
};

} // namespace gx_shadow
