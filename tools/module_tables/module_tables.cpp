// SPDX-License-Identifier: GPL-3.0-or-later
// Follows module-template/gen_module_tables.py of RecompCore (GPL-3.0-or-later) and writes the same tables.
/** @file Writes module_tables.inc, the address ranges and checksums that RecompCore's module template includes. */
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct Range {
    std::uint32_t start;
    std::uint32_t end;

    bool operator<(const Range& other) const { return start != other.start ? start < other.start : end < other.end; }
};

std::string read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error(std::string("cannot read ") + path);
    return {std::istreambuf_iterator<char>(in), {}};
}

/** Reads text piece by piece; blanks before a piece are skipped. */
class Reader {
  public:
    explicit Reader(std::string_view text) : m_text(text) {}

    /** Goes past piece when it comes next. */
    bool take(std::string_view piece) {
        m_text.remove_prefix(std::min(m_text.find_first_not_of(" \t\r\n"), m_text.size()));
        if (!m_text.starts_with(piece))
            return false;
        m_text.remove_prefix(piece.size());
        return true;
    }

    /** Reads a hexadecimal number of at most eight digits. */
    bool number(std::uint32_t& value) {
        const std::size_t length = std::min(m_text.find_first_not_of("0123456789abcdefABCDEF"), m_text.size());
        if (length == 0 || length > 8)
            return false;
        value = static_cast<std::uint32_t>(std::strtoul(std::string(m_text.substr(0, length)).c_str(), nullptr, 16));
        m_text.remove_prefix(length);
        return true;
    }

  private:
    std::string_view m_text;
};

/** Calls found with a reader behind each place where text has piece. */
template <typename Found> void each(std::string_view text, std::string_view piece, const Found& found) {
    for (std::size_t at = text.find(piece); at != std::string_view::npos; at = text.find(piece, at + piece.size()))
        found(Reader(text.substr(at + piece.size())));
}

/** The address ranges the generated dispatcher covers, from its guards and its offset tables. */
std::vector<Range> code_ranges(std::string_view header) {
    std::set<Range> ranges;
    each(header, "address >= 0x", [&](Reader in) {
        Range range{};
        if (in.number(range.start) && in.take("u && address < 0x") && in.number(range.end) && in.take("u"))
            ranges.insert(range);
    });
    each(header, "offset", [&](Reader in) {
        std::uint32_t start = 0;
        std::uint32_t size = 0;
        if (in.take("=") && in.take("address") && in.take("-") && in.take("0x") && in.number(start) && in.take("u") &&
            in.take(";") && in.take("if") && in.take("(") && in.take("offset") && in.take("<") && in.take("0x") &&
            in.number(size) && in.take("u"))
            ranges.insert({start, start + size});
    });
    if (ranges.empty())
        throw std::runtime_error("the generated header has no address ranges");
    return {ranges.begin(), ranges.end()};
}

/** One range for each generated function: up to the next one or the end of its code range. */
std::vector<Range> chunk_ranges(std::string_view header, const std::vector<Range>& code) {
    std::vector<std::uint32_t> starts;
    each(header, "void func_", [&](Reader in) {
        std::uint32_t start = 0;
        if (in.number(start) && in.take("(CPUState* ctx);"))
            starts.push_back(start);
    });
    std::sort(starts.begin(), starts.end());
    if (starts.empty())
        throw std::runtime_error("the generated header has no functions");
    std::vector<Range> chunks;
    for (std::size_t i = 0; i < starts.size(); i++) {
        const auto around = std::find_if(code.begin(), code.end(), [&](const Range& range) {
            return range.start <= starts[i] && starts[i] < range.end;
        });
        if (around == code.end())
            throw std::runtime_error("a function is outside all address ranges");
        const bool next_inside = i + 1 < starts.size() && starts[i + 1] < around->end;
        chunks.push_back({starts[i], next_inside ? starts[i + 1] : around->end});
    }
    return chunks;
}

/** The ranges of code that changes itself; the file names their last instructions, the table their ends. */
std::vector<Range> changing_ranges(const std::string& text) {
    std::vector<Range> ranges;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        Reader in(std::string_view(text).substr(at, end - at));
        Range range{};
        if (in.take("0x") && in.number(range.start) && in.take("-0x") && in.number(range.end))
            ranges.push_back({range.start, range.end + 4});
        at = end + 1;
    }
    std::sort(ranges.begin(), ranges.end());
    return ranges;
}

/** The game's executable, addressed as the console loads it. */
class Executable {
  public:
    explicit Executable(std::string bytes) : m_bytes(std::move(bytes)) {
        if (m_bytes.size() < 0x100)
            throw std::runtime_error("the game's executable is too short");
    }

    /** The 64-bit FNV-1a checksum of the bytes in range, which must lie in one section. */
    std::uint64_t checksum(const Range& range) const {
        for (std::size_t i = 0; i < 18; i++) {
            const std::uint32_t offset = word(i * 4);
            const std::uint32_t address = word(0x48 + i * 4);
            const std::uint64_t size = word(0x90 + i * 4);
            if (!offset || !address || range.start < address || range.end > address + size)
                continue;
            const std::size_t first = std::size_t{offset} + (range.start - address);
            const std::size_t length = range.end - range.start;
            if (first + length > m_bytes.size())
                break;
            std::uint64_t sum = 0xcbf29ce484222325u;
            for (std::size_t at = first; at < first + length; at++)
                sum = (sum ^ static_cast<unsigned char>(m_bytes[at])) * 0x100000001b3u;
            return sum;
        }
        throw std::runtime_error("a function is not inside one section of the game's executable");
    }

  private:
    std::uint32_t word(std::size_t at) const {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4; i++)
            value = value << 8 | static_cast<unsigned char>(m_bytes[at + i]);
        return value;
    }

    std::string m_bytes;
};

void write_ranges(std::FILE* out, const char* name, const char* count, const std::vector<Range>& ranges) {
    std::fprintf(out, "static const StaticRecompRange %s[] = {\n", name);
    for (const Range& range : ranges)
        std::fprintf(out, "    {0x%08Xu, 0x%08Xu},\n", range.start, range.end);
    if (ranges.empty())
        std::fprintf(out, "    {0u, 0u},\n");
    std::fprintf(out, "};\n#define %s %zuu\n", count, ranges.size());
}

void write_tables(const char* header_path, const char* changing_path, const char* game_path, const char* out_path) {
    const std::string header = read_file(header_path);
    const std::vector<Range> code = code_ranges(header);
    const std::vector<Range> chunks = chunk_ranges(header, code);
    const std::vector<Range> changing = changing_ranges(read_file(changing_path));
    const Executable game(read_file(game_path));
    std::vector<std::uint64_t> sums;
    for (const Range& chunk : chunks)
        sums.push_back(game.checksum(chunk));
    std::FILE* out = std::fopen(out_path, "w");
    if (!out)
        throw std::runtime_error(std::string("cannot write ") + out_path);
    write_ranges(out, "s_code_ranges", "MODULE_CODE_RANGE_COUNT", code);
    write_ranges(out, "s_smc_ranges", "MODULE_SMC_RANGE_COUNT", changing);
    write_ranges(out, "s_chunk_ranges", "MODULE_CHUNK_RANGE_COUNT", chunks);
    std::fprintf(out, "static const u64 s_chunk_hashes[] = {\n");
    for (const std::uint64_t sum : sums)
        std::fprintf(out, "    0x%016llXu,\n", static_cast<unsigned long long>(sum));
    std::fprintf(out, "};\n");
    const bool written = !std::ferror(out);
    if (std::fclose(out) != 0 || !written)
        throw std::runtime_error(std::string("cannot write ") + out_path);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s generated.h generated_smc.txt main.dol module_tables.inc\n", argv[0]);
        return 2;
    }
    try {
        write_tables(argv[1], argv[2], argv[3], argv[4]);
    } catch (const std::exception& problem) {
        std::fprintf(stderr, "error: %s\n", problem.what());
        return 1;
    }
    return 0;
}
