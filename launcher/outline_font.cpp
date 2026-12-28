// SPDX-License-Identifier: GPL-3.0-or-later
#include "outline_font.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string_view>
#include <utility>

namespace launcher {

namespace {

constexpr int kUnitsPerEm = 2048;
/** The height of a capital in ems. */
constexpr double kCapitalEms = 0.714;
/** The room above and below the base line in ems. */
constexpr double kAscentEms = 1.0;
constexpr double kDescentEms = 0.3;
/** Samples per pixel at which a picture is traced. */
constexpr int kSamples = 8;
/** The empty border around a traced picture in pixels, wide enough for the smoothing. */
constexpr int kBorder = 2;
/** What the 16-bit fields of a TrueType font hold. */
constexpr int kMostUnits = 32767;
constexpr int kMostPoints = 65535;
constexpr int kMostContours = 32767;
/** How far a simplified outline may leave the traced one, in pixels. */
constexpr double kTolerance = 0.03;

struct Point {
    double x = 0;
    double y = 0;
};
using Contour = std::vector<Point>;

/** The weight of a pixel at this distance: the cubic B-spline. */
double weight(double distance) {
    const double d = std::abs(distance);
    if (d < 1)
        return 2.0 / 3 - d * d + d * d * d / 2;
    return d < 2 ? (2 - d) * (2 - d) * (2 - d) / 6 : 0;
}

/** A picture smoothed and sampled kSamples times per pixel, with an empty border. */
class Field {
  public:
    explicit Field(const LetterPicture& letter)
        : m_columns((letter.width + 2 * kBorder) * kSamples + 1), m_rows((letter.height + 2 * kBorder) * kSamples + 1),
          m_values(static_cast<std::size_t>(m_columns) * m_rows) {
        for (int row = 0; row < m_rows; row++)
            for (int column = 0; column < m_columns; column++)
                m_values[index(column, row)] = sample(letter, place(column) - 0.5, place(row) - 0.5);
    }

    int columns() const { return m_columns; }
    int rows() const { return m_rows; }
    double at(int column, int row) const { return m_values[index(column, row)]; }

    /** The pixel coordinate of a column or row. */
    static double place(double sample) { return sample / kSamples - kBorder; }

  private:
    std::size_t index(int column, int row) const { return static_cast<std::size_t>(row) * m_columns + column; }

    static double sample(const LetterPicture& letter, double x, double y) {
        double sum = 0;
        for (int row = std::max(0, static_cast<int>(y) - 2); row < std::min(letter.height, static_cast<int>(y) + 4);
             row++)
            for (int column = std::max(0, static_cast<int>(x) - 2);
                 column < std::min(letter.width, static_cast<int>(x) + 4); column++)
                sum += letter.pixels[static_cast<std::size_t>(row) * letter.width + column] * weight(x - column) *
                       weight(y - row);
        return sum;
    }

    int m_columns;
    int m_rows;
    std::vector<double> m_values;
};

/** An edge between two neighbouring samples: the first one's column and row, and whether it runs down. */
using Edge = std::array<int, 3>;

/** Where the outline crosses an edge. */
Point crossing(const Field& field, const Edge& edge) {
    const auto [column, row, down] = edge;
    const double first = field.at(column, row);
    const double second = field.at(column + 1 - down, row + down);
    const double part = (0.5 - first) / (second - first);
    return {Field::place(column + (down ? 0 : part)), Field::place(row + (down ? part : 0))};
}

/** Adds the pieces of the outline inside one cell of four samples to next: from edge to edge, the letter on one side.
 */
void trace_cell(const Field& field, int column, int row, std::map<Edge, Edge>& next) {
    const std::array<bool, 4> in = {field.at(column, row) >= 0.5, field.at(column + 1, row) >= 0.5,
                                    field.at(column + 1, row + 1) >= 0.5, field.at(column, row + 1) >= 0.5};
    const std::array<Edge, 4> edges = {
        {{column, row, 0}, {column + 1, row, 1}, {column, row + 1, 0}, {column, row, 1}}};
    const bool centre =
        field.at(column, row) + field.at(column + 1, row) + field.at(column + 1, row + 1) + field.at(column, row + 1) >=
        2;
    for (int side = 0; side < 4; side++) {
        if (!in[side] || in[(side + 1) % 4])
            continue;
        const bool saddle = in[(side + 2) % 4] && !in[(side + 3) % 4];
        int end = side;
        if (saddle)
            end = centre ? (side + 1) % 4 : (side + 3) % 4;
        else
            do
                end = (end + 3) % 4;
            while (in[end]);
        next[edges[side]] = edges[end];
    }
}

/** The outlines of a letter in pixels; holes run the other way round. */
std::vector<Contour> trace(const Field& field) {
    std::map<Edge, Edge> next;
    for (int row = 0; row + 1 < field.rows(); row++)
        for (int column = 0; column + 1 < field.columns(); column++)
            trace_cell(field, column, row, next);
    std::vector<Contour> contours;
    while (!next.empty()) {
        Contour contour;
        for (auto at = next.begin(); at != next.end();) {
            const Edge to = at->second;
            contour.push_back(crossing(field, at->first));
            next.erase(at);
            at = next.find(to);
        }
        contours.push_back(std::move(contour));
    }
    return contours;
}

/** Appends the points between first and last that the outline needs to stay within the tolerance. */
void simplify(const Contour& contour, std::size_t first, std::size_t last, Contour& kept) {
    const Point a = contour[first];
    const Point b = contour[last % contour.size()];
    const double length = std::hypot(b.x - a.x, b.y - a.y);
    double farthest = kTolerance;
    std::size_t split = 0;
    for (std::size_t i = first + 1; i < last; i++) {
        const Point p = contour[i];
        const double distance = length > 0 ? std::abs((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x)) / length
                                           : std::hypot(p.x - a.x, p.y - a.y);
        if (distance > farthest) {
            farthest = distance;
            split = i;
        }
    }
    if (split == 0)
        return;
    simplify(contour, first, split, kept);
    kept.push_back(contour[split]);
    simplify(contour, split, last, kept);
}

Contour simplify(const Contour& contour) {
    Contour kept = {contour.front()};
    simplify(contour, 0, contour.size(), kept);
    return kept;
}

/** Big-endian output. */
class Writer {
  public:
    void u8(int value) { m_bytes.push_back(static_cast<std::byte>(value)); }
    void u16(int value) {
        u8(value >> 8 & 0xff);
        u8(value & 0xff);
    }
    void u32(std::uint32_t value) {
        u16(static_cast<int>(value >> 16));
        u16(static_cast<int>(value & 0xffff));
    }
    void text(std::string_view text) {
        for (const char c : text)
            u8(static_cast<unsigned char>(c));
    }
    void append(const Writer& other) { m_bytes.insert(m_bytes.end(), other.m_bytes.begin(), other.m_bytes.end()); }
    void align() {
        while (m_bytes.size() % 4 != 0)
            u8(0);
    }
    std::size_t size() const { return m_bytes.size(); }
    std::vector<std::byte> take() { return std::move(m_bytes); }

  private:
    std::vector<std::byte> m_bytes;
};

/** The smallest box around whole numbers; empty at first. */
struct Box {
    int left = 32767;
    int bottom = 32767;
    int right = -32768;
    int top = -32768;

    void add(int x, int y) {
        left = std::min(left, x);
        bottom = std::min(bottom, y);
        right = std::max(right, x);
        top = std::max(top, y);
    }
    bool empty() const { return right < left; }
    void write(Writer& out) const {
        for (const int value : {left, bottom, right, top})
            out.u16(empty() ? 0 : value);
    }
};

/** The search fields of a table of entries of this size: the largest power of two and what is left. */
void write_search(Writer& out, int count, int size) {
    int power = 1;
    int log = 0;
    for (; power * 2 <= count; power *= 2)
        log++;
    out.u16(power * size);
    out.u16(log);
    out.u16((count - power) * size);
}

/** The tables of the font while its letters are added. */
class FontWriter {
  public:
    explicit FontWriter(double scale) : m_scale(scale) {
        m_loca.u32(0);
        m_loca.u32(0);
        m_hmtx.u16(kUnitsPerEm / 2);
        m_hmtx.u16(0);
    }

    void add(const LetterPicture& letter);
    std::vector<std::byte> finish(const std::vector<LetterPicture>& letters, const std::vector<LetterPair>& pairs);

  private:
    int units(double pixels) const { return static_cast<int>(std::lround(pixels * m_scale)); }
    Writer cmap(const std::vector<LetterPicture>& letters) const;
    Writer kern(const std::vector<LetterPicture>& letters, const std::vector<LetterPair>& pairs) const;
    Writer head() const;
    Writer hhea() const;
    Writer maxp() const;

    double m_scale;
    Writer m_glyf;
    Writer m_loca;
    Writer m_hmtx;
    Box m_box;
    /** The glyphs so far; the first one is the empty picture of a missing letter. */
    int m_glyphs = 1;
    int m_most_points = 0;
    int m_most_contours = 0;
    int m_widest = kUnitsPerEm / 2;
};

void FontWriter::add(const LetterPicture& letter) {
    Box box;
    std::vector<std::vector<std::pair<int, int>>> contours;
    int points = 0;
    for (const Contour& traced : trace(Field(letter))) {
        const Contour contour = simplify(traced);
        if (contour.size() < 3)
            continue;
        std::vector<std::pair<int, int>>& out = contours.emplace_back();
        for (const Point& point : contour) {
            out.emplace_back(units(point.x), units(-point.y - letter.top));
            box.add(out.back().first, out.back().second);
        }
        points += static_cast<int>(out.size());
    }
    if (!contours.empty()) {
        m_glyf.u16(static_cast<int>(contours.size()));
        box.write(m_glyf);
        int last = -1;
        for (const auto& contour : contours)
            m_glyf.u16(last += static_cast<int>(contour.size()));
        m_glyf.u16(0);
        for (int i = 0; i < points; i++)
            m_glyf.u8(1);
        for (const bool vertical : {false, true}) {
            int before = 0;
            for (const auto& contour : contours)
                for (const auto& [x, y] : contour) {
                    const int now = vertical ? y : x;
                    m_glyf.u16(now - before);
                    before = now;
                }
        }
        m_glyf.align();
        m_box.add(box.left, box.bottom);
        m_box.add(box.right, box.top);
    }
    m_loca.u32(static_cast<std::uint32_t>(m_glyf.size()));
    const int advance = std::max(0, units(letter.advance));
    m_hmtx.u16(advance);
    m_hmtx.u16(box.empty() ? 0 : box.left);
    m_widest = std::max(m_widest, advance);
    m_most_points = std::max(m_most_points, points);
    m_most_contours = std::max(m_most_contours, static_cast<int>(contours.size()));
    m_glyphs++;
}

/** The glyph of each letter: a segment of its own for every letter, then the closing one. */
Writer FontWriter::cmap(const std::vector<LetterPicture>& letters) const {
    const int segments = static_cast<int>(letters.size()) + 1;
    Writer out;
    for (const int value : {0, 1, 3, 1})
        out.u16(value);
    out.u32(12);
    for (const int value : {4, 16 + segments * 8, 0, segments * 2})
        out.u16(value);
    write_search(out, segments, 2);
    for (const LetterPicture& letter : letters)
        out.u16(letter.code);
    out.u16(0xffff);
    out.u16(0);
    for (const LetterPicture& letter : letters)
        out.u16(letter.code);
    out.u16(0xffff);
    for (int i = 0; i + 1 < segments; i++)
        out.u16(i + 1 - letters[i].code);
    out.u16(1);
    for (int i = 0; i < segments; i++)
        out.u16(0);
    return out;
}

/** The distances of the pairs whose letters are there; nothing when there are none. */
Writer FontWriter::kern(const std::vector<LetterPicture>& letters, const std::vector<LetterPair>& pairs) const {
    const auto glyph = [&](char16_t code) {
        const auto at =
            std::lower_bound(letters.begin(), letters.end(), code,
                             [](const LetterPicture& letter, char16_t wanted) { return letter.code < wanted; });
        return at != letters.end() && at->code == code ? static_cast<int>(at - letters.begin()) + 1 : 0;
    };
    std::map<std::pair<int, int>, int> distances;
    for (const LetterPair& pair : pairs)
        if (glyph(pair.left) && glyph(pair.right))
            distances[{glyph(pair.left), glyph(pair.right)}] = units(pair.distance);
    const int count = static_cast<int>(distances.size());
    Writer out;
    if (count == 0)
        return out;
    for (const int value : {0, 1, 0, 14 + count * 6, 1, count})
        out.u16(value);
    write_search(out, count, 6);
    for (const auto& [glyphs, distance] : distances)
        for (const int value : {glyphs.first, glyphs.second, distance})
            out.u16(value);
    return out;
}

Writer FontWriter::head() const {
    Writer out;
    out.u32(0x00010000);
    out.u32(0x00010000);
    out.u32(0);
    out.u32(0x5f0f3cf5);
    out.u16(0);
    out.u16(kUnitsPerEm);
    for (int i = 0; i < 4; i++)
        out.u32(0);
    m_box.write(out);
    for (const int value : {0, 8, 2, 1, 0})
        out.u16(value);
    return out;
}

Writer FontWriter::hhea() const {
    Writer out;
    out.u32(0x00010000);
    out.u16(static_cast<int>(kAscentEms * kUnitsPerEm));
    out.u16(-static_cast<int>(kDescentEms * kUnitsPerEm));
    out.u16(0);
    out.u16(m_widest);
    out.u16(m_box.empty() ? 0 : m_box.left);
    out.u16(0);
    out.u16(m_box.empty() ? 0 : m_box.right);
    out.u16(1);
    for (int i = 0; i < 7; i++)
        out.u16(0);
    out.u16(m_glyphs);
    return out;
}

Writer FontWriter::maxp() const {
    Writer out;
    out.u32(0x00010000);
    for (const int value : {m_glyphs, m_most_points, m_most_contours, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0})
        out.u16(value);
    return out;
}

std::vector<std::byte> FontWriter::finish(const std::vector<LetterPicture>& letters,
                                          const std::vector<LetterPair>& pairs) {
    if (m_most_points > kMostPoints || m_most_contours > kMostContours)
        return {};
    std::vector<std::pair<std::string_view, Writer>> tables;
    tables.emplace_back("cmap", cmap(letters));
    tables.emplace_back("glyf", m_glyf);
    tables.emplace_back("head", head());
    tables.emplace_back("hhea", hhea());
    tables.emplace_back("hmtx", m_hmtx);
    if (Writer table = kern(letters, pairs); table.size() > 0)
        tables.emplace_back("kern", std::move(table));
    tables.emplace_back("loca", m_loca);
    tables.emplace_back("maxp", maxp());
    const int count = static_cast<int>(tables.size());
    Writer out;
    out.u32(0x00010000);
    out.u16(count);
    write_search(out, count, 16);
    std::size_t offset = 12 + tables.size() * 16;
    for (auto& [name, table] : tables) {
        out.text(name);
        out.u32(0);
        out.u32(static_cast<std::uint32_t>(offset));
        out.u32(static_cast<std::uint32_t>(table.size()));
        table.align();
        offset += table.size();
    }
    for (const auto& [name, table] : tables)
        out.append(table);
    return out.take();
}

} // namespace

std::vector<std::byte> make_outline_font(std::vector<LetterPicture> letters, std::vector<LetterPair> pairs,
                                         int capital_height) {
    std::erase_if(letters, [](const LetterPicture& letter) {
        return letter.code == 0 || letter.code == 0xffff || letter.width < 0 || letter.height < 0 ||
               letter.pixels.size() != static_cast<std::size_t>(letter.width) * letter.height;
    });
    std::sort(letters.begin(), letters.end(),
              [](const LetterPicture& a, const LetterPicture& b) { return a.code < b.code; });
    letters.erase(std::unique(letters.begin(), letters.end(),
                              [](const LetterPicture& a, const LetterPicture& b) { return a.code == b.code; }),
                  letters.end());
    if (letters.empty() || capital_height <= 0)
        return {};
    const double scale = kUnitsPerEm * kCapitalEms / capital_height;
    const auto fits = [scale](int pixels) { return (std::abs(pixels) + 2 * kBorder) * scale <= kMostUnits; };
    if (!std::all_of(letters.begin(), letters.end(),
                     [&](const LetterPicture& letter) {
                         return fits(letter.width) && fits(letter.advance) &&
                                fits(std::abs(letter.top) + letter.height);
                     }) ||
        !std::all_of(pairs.begin(), pairs.end(), [&](const LetterPair& pair) { return fits(pair.distance); }))
        return {};
    FontWriter font(scale);
    for (const LetterPicture& letter : letters)
        font.add(letter);
    return font.finish(letters, pairs);
}

} // namespace launcher
