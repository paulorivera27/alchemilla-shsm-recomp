// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx/primitive_indices.hpp"
#include "test_util.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

using aurora::gx::fits_16bit_indices;
using aurora::gx::primitive_index_count;
using aurora::gx::primitive_leftover_vertices;
using aurora::gx::primitive_min_vertices;
using aurora::gx::write_primitive_indices;

/** Expands a primitive and returns its indices; checks the count against primitive_index_count. */
std::vector<uint16_t> expand(GXPrimitive prim, uint32_t start, uint32_t count, const std::string& what) {
    const uint32_t expected = primitive_index_count(prim, count);
    std::vector<uint8_t> bytes(size_t{expected} * sizeof(uint16_t) + 1);
    const uint32_t written = write_primitive_indices(bytes.data() + 1, prim, start, count);
    check(written == expected, (what + ": written count matches primitive_index_count").c_str());
    std::vector<uint16_t> indices(written);
    if (written != 0)
        std::memcpy(indices.data(), bytes.data() + 1, size_t{written} * sizeof(uint16_t));
    return indices;
}

/** True when every index lies in [start, start + count). */
bool within(const std::vector<uint16_t>& indices, uint32_t start, uint32_t count) {
    for (const uint16_t idx : indices)
        if (idx < start || idx >= start + count)
            return false;
    return true;
}

/** Strips and fans under three vertices make nothing; three or more make one triangle per extra vertex. */
void test_strips_and_fans() {
    for (const GXPrimitive prim : {GX_TRIANGLESTRIP, GX_TRIANGLEFAN}) {
        for (uint32_t n = 0; n < 3; ++n)
            check(expand(prim, 10, n, "short").empty(), "strip or fan under 3 vertices has no indices");
        check(expand(prim, 10, 3, "three") == std::vector<uint16_t>{10, 11, 12}, "3 vertices make one triangle");
    }
    check(expand(GX_TRIANGLEFAN, 10, 5, "fan 5") == std::vector<uint16_t>{10, 11, 12, 10, 12, 13, 10, 13, 14},
          "fan of 5 shares its first vertex");
    check(expand(GX_TRIANGLESTRIP, 10, 5, "strip 5") == std::vector<uint16_t>{10, 11, 12, 12, 11, 13, 12, 13, 14},
          "strip of 5 alternates winding");
    const auto big = expand(GX_TRIANGLESTRIP, 0, 65535, "strip 65535");
    check(big.size() == 196599, "strip of 65535 vertices has 196599 indices");
    check(within(big, 0, 65535), "strip of 65535 vertices stays in range");
    check(big.back() == 65534, "strip of 65535 vertices ends at its last vertex");
}

/** Quads use whole quads only and end for every count. */
void test_quads() {
    for (uint32_t n = 0; n < 4; ++n)
        check(expand(GX_QUADS, 0, n, "short quads").empty(), "quads under 4 vertices have no indices");
    check(expand(GX_QUADS, 4, 5, "quads 5") == std::vector<uint16_t>{4, 5, 6, 6, 7, 4},
          "5 quad vertices make one quad and leave one");
    for (const uint32_t n : {65533u, 65534u, 65535u}) {
        const auto indices = expand(GX_QUADS, 0, n, "quads " + std::to_string(n));
        check(indices.size() == 16383u * 6, "quads near 65535 vertices end after 16383 quads");
        check(within(indices, 0, n - primitive_leftover_vertices(GX_QUADS, n)), "quad indices skip leftovers");
    }
}

/** Triangle lists use whole triangles only. */
void test_triangles() {
    check(expand(GX_TRIANGLES, 7, 4, "triangles 4") == std::vector<uint16_t>{7, 8, 9}, "4 vertices make 1 triangle");
    check(primitive_leftover_vertices(GX_TRIANGLES, 4) == 1, "4 triangle vertices leave 1");
    check(primitive_leftover_vertices(GX_TRIANGLES, 6) == 0, "6 triangle vertices leave none");
    check(primitive_leftover_vertices(GX_TRIANGLESTRIP, 4) == 0, "strips have no leftovers");
}

/** Lines and points keep the fixed six indices of their quad. */
void test_lines_and_points() {
    for (const GXPrimitive prim : {GX_LINES, GX_LINESTRIP, GX_POINTS})
        check(expand(prim, 100, 7, "lines") == std::vector<uint16_t>{0, 1, 3, 3, 2, 0}, "line quad indices");
    check(primitive_min_vertices(GX_LINESTRIP) == 2, "a line strip needs 2 vertices");
    check(primitive_min_vertices(GX_POINTS) == 1, "a point needs 1 vertex");
    check(primitive_min_vertices(GX_QUADS) == 4, "a quad needs 4 vertices");
}

/** Index range: a merge whose last vertex passes 65535 does not fit. */
void test_index_range() {
    check(fits_16bit_indices(0, 65536), "65536 vertices from 0 fit");
    check(!fits_16bit_indices(0, 65537), "65537 vertices do not fit");
    check(fits_16bit_indices(65000, 536), "65000 + 536 fit");
    check(!fits_16bit_indices(65000, 600), "65000 + 600 do not fit");
    check(!fits_16bit_indices(70000, 0), "a start past 65536 does not fit");
    const auto merged = expand(GX_TRIANGLEFAN, 65000, 536, "fan at the end");
    check(merged.back() == 65535, "a fan ending at 65535 names it");
}

} // namespace

int main() {
    test_strips_and_fans();
    test_quads();
    test_triangles();
    test_lines_and_points();
    test_index_range();
    return test_finish("primitive indices: all checks passed");
}
