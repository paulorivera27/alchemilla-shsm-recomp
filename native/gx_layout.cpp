// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_layout.hpp"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <vector>

namespace gx_layout {

namespace {

/** Returns text with surrounding blanks removed. */
std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return "";
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

/** Reads the key = value lines of a layout file. Returns false and describes the problem when it cannot be opened. */
bool read_values(const char* path, std::map<std::string, std::string>* values, std::string* error) {
    std::ifstream in(path);
    if (!in) {
        *error = std::string("cannot read the layout file ") + path;
        return false;
    }
    for (std::string line; std::getline(in, line);) {
        const size_t hash = line.find('#');
        if (hash != std::string::npos)
            line.erase(hash);
        const size_t eq = line.find('=');
        if (eq != std::string::npos)
            (*values)[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return true;
}

/**
 * Reads an optional offset key into has and value. Returns false and describes the problem when the key is present and
 * is not a number from 0 to 0xffff.
 */
bool read_offset(const std::map<std::string, std::string>& values, const char* key, const char* path, bool* has,
                 uint32_t* value, std::string* error) {
    *has = false;
    *value = 0;
    const auto found = values.find(key);
    if (found == values.end())
        return true;
    char* end = nullptr;
    errno = 0;
    const long long number = std::strtoll(found->second.c_str(), &end, 0);
    if (found->second.empty() || *end || errno || number < 0 || number > 0xffff) {
        *error = std::string("layout key ") + key + " is not a number from 0 to 0xffff in " + path;
        return false;
    }
    *has = true;
    *value = static_cast<uint32_t>(number);
    return true;
}

/** Returns true when the three render mode offsets are aligned for the words they name. */
bool render_mode_aligned(uint32_t tv_mode, uint32_t fb_width, uint32_t efb_height) {
    return tv_mode % 4 == 0 && fb_width % 2 == 0 && efb_height % 2 == 0;
}

/** Returns the error text for render mode keys that are partly present or misaligned in the file at path. */
std::string render_mode_error(const char* path) {
    return std::string("the render mode keys in ") + path +
           " must all be present, with rm_tv_mode a multiple of 4 and the others even, or all be absent";
}

} // namespace

bool load_render_mode(const char* path, uint32_t* tv_mode, uint32_t* fb_width, uint32_t* efb_height,
                      std::string* error) {
    std::map<std::string, std::string> values;
    if (!read_values(path, &values, error))
        return false;
    bool has[3] = {};
    uint32_t offsets[3] = {};
    static const char* const keys[3] = {"rm_tv_mode", "rm_fb_width", "rm_efb_height"};
    for (int i = 0; i < 3; i++)
        if (!read_offset(values, keys[i], path, &has[i], &offsets[i], error))
            return false;
    if (!has[0] && !has[1] && !has[2]) {
        *error = std::string("the layout file ") + path + " has no render mode keys";
        return false;
    }
    if (!(has[0] && has[1] && has[2]) || !render_mode_aligned(offsets[0], offsets[1], offsets[2])) {
        *error = render_mode_error(path);
        return false;
    }
    *tv_mode = offsets[0];
    *fb_width = offsets[1];
    *efb_height = offsets[2];
    return true;
}

bool load_bp_sent_not(const char* path, bool* has, uint32_t* value, std::string* error) {
    *has = false;
    *value = 0;
    std::map<std::string, std::string> values;
    return read_values(path, &values, error) && read_offset(values, "bp_sent_not", path, has, value, error);
}

bool load(const char* path, Layout* out, std::string* error) {
    std::map<std::string, std::string> values;
    if (!read_values(path, &values, error))
        return false;
    struct Field {
        const char* key;
        int64_t value;
    };
    Field fields[] = {{"gx_lib_lo", 0},     {"gx_lib_hi", 0},     {"state_pointer_r2", 0}, {"z_offset_word", 0},
                      {"z_scale_word", 0},  {"texobj_mode0", 0},  {"texobj_mode1", 0},     {"texobj_image0", 0},
                      {"texobj_image3", 0}, {"texobj_format", 0}, {"texobj_tlut", 0},      {"texobj_flags", 0},
                      {"light_color", 0},   {"light_params", 0}};
    for (Field& field : fields) {
        const auto it = values.find(field.key);
        if (it == values.end() || it->second.empty()) {
            *error = std::string("layout key ") + field.key + " is missing in " + path;
            return false;
        }
        char* end = nullptr;
        errno = 0;
        field.value = std::strtoll(it->second.c_str(), &end, 0);
        if (*end || errno) {
            *error = std::string("layout key ") + field.key + " is not a number in " + path;
            return false;
        }
    }
    if (fields[0].value <= 0 || fields[1].value <= fields[0].value || fields[1].value > 0xFFFFFFFFll) {
        *error = std::string("the library range in ") + path + " is empty or out of range";
        return false;
    }
    for (size_t i = 2; i < sizeof fields / sizeof fields[0]; i++) {
        const int64_t lowest = i == 2 ? -0x8000 : 0;
        const int64_t highest = i == 2 ? 0x7fff : 0xffff;
        if (fields[i].value < lowest || fields[i].value > highest) {
            *error = std::string("layout key ") + fields[i].key + " is out of range in " + path;
            return false;
        }
    }
    out->lib_lo = static_cast<uint32_t>(fields[0].value);
    out->lib_hi = static_cast<uint32_t>(fields[1].value);
    out->state_pointer_r2 = static_cast<int32_t>(fields[2].value);
    out->z_offset_word = static_cast<uint32_t>(fields[3].value);
    out->z_scale_word = static_cast<uint32_t>(fields[4].value);
    out->texobj_mode0 = static_cast<uint32_t>(fields[5].value);
    out->texobj_mode1 = static_cast<uint32_t>(fields[6].value);
    out->texobj_image0 = static_cast<uint32_t>(fields[7].value);
    out->texobj_image3 = static_cast<uint32_t>(fields[8].value);
    out->texobj_format = static_cast<uint32_t>(fields[9].value);
    out->texobj_tlut = static_cast<uint32_t>(fields[10].value);
    out->texobj_flags = static_cast<uint32_t>(fields[11].value);
    out->light_color = static_cast<uint32_t>(fields[12].value);
    out->light_params = static_cast<uint32_t>(fields[13].value);
    struct Optional {
        const char* key;
        bool* has;
        uint32_t* value;
    };
    const Optional optional[] = {{"bp_sent_not", &out->has_bp_sent_not, &out->bp_sent_not},
                                 {"dirty_state", &out->has_dirty_state, &out->dirty_state},
                                 {"dirty_vat", &out->has_dirty_vat, &out->dirty_vat}};
    bool tlut_present[5] = {};
    const Optional tlut[] = {{"tlut_callback_word", &tlut_present[0], &out->tlut_callback_word},
                             {"tlut_regions", &tlut_present[1], &out->tlut_regions},
                             {"tlut_region_size", &tlut_present[2], &out->tlut_region_size},
                             {"tlut_region_count", &tlut_present[3], &out->tlut_region_count},
                             {"tlut_region_register", &tlut_present[4], &out->tlut_region_register}};
    bool fifo_present[6] = {};
    const Optional fifo[] = {{"fifo_object_size", &fifo_present[0], &out->fifo_object_size},
                             {"fifo_base", &fifo_present[1], &out->fifo_base},
                             {"fifo_size", &fifo_present[2], &out->fifo_size},
                             {"fifo_read", &fifo_present[3], &out->fifo_read},
                             {"fifo_write", &fifo_present[4], &out->fifo_write},
                             {"fifo_count", &fifo_present[5], &out->fifo_count}};
    bool mode_present[3] = {};
    const Optional mode[] = {{"rm_tv_mode", &mode_present[0], &out->rm_tv_mode},
                             {"rm_fb_width", &mode_present[1], &out->rm_fb_width},
                             {"rm_efb_height", &mode_present[2], &out->rm_efb_height}};
    std::vector<Optional> fields_optional(std::begin(optional), std::end(optional));
    fields_optional.insert(fields_optional.end(), std::begin(tlut), std::end(tlut));
    fields_optional.insert(fields_optional.end(), std::begin(fifo), std::end(fifo));
    fields_optional.insert(fields_optional.end(), std::begin(mode), std::end(mode));
    for (const Optional& field : fields_optional)
        if (!read_offset(values, field.key, path, field.has, field.value, error))
            return false;
    const int tlut_keys = tlut_present[0] + tlut_present[1] + tlut_present[2] + tlut_present[3] + tlut_present[4];
    if (tlut_keys != 0 && (tlut_keys != 5 || out->tlut_region_register + 4u > out->tlut_region_size)) {
        *error = std::string("the TLUT region keys in ") + path +
                 " must all be present, with the tlut_region_register word inside tlut_region_size, or all be absent";
        return false;
    }
    out->has_tlut_regions = tlut_keys == 5;
    int fifo_keys = 0;
    for (const bool present : fifo_present)
        fifo_keys += present;
    const uint32_t object = out->fifo_object_size;
    bool fifo_ok = fifo_keys == 6 && object >= 4 && object <= 64 && object % 4 == 0;
    for (size_t i = 1; fifo_ok && i < 6; i++)
        fifo_ok = *fifo[i].value % 4 == 0 && *fifo[i].value + 4u <= object;
    if (fifo_keys != 0 && !fifo_ok) {
        *error = std::string("the FIFO object keys in ") + path +
                 " must all be present, with an object size of 4 to 64 bytes in steps of 4 and every word aligned "
                 "inside it, or all be absent";
        return false;
    }
    out->has_fifo = fifo_keys == 6;
    const int mode_keys = mode_present[0] + mode_present[1] + mode_present[2];
    if (mode_keys != 0 &&
        (mode_keys != 3 || !render_mode_aligned(out->rm_tv_mode, out->rm_fb_width, out->rm_efb_height))) {
        *error = render_mode_error(path);
        return false;
    }
    out->has_render_mode = mode_keys == 3;
    out->replace.clear();
    const auto list = values.find("byname_replace");
    if (list == values.end())
        return true;
    std::istringstream entries(list->second);
    for (std::string entry; std::getline(entries, entry, ',');) {
        entry = trim(entry);
        if (entry.empty())
            continue;
        const size_t colon = entry.find(':');
        const std::string name = trim(entry.substr(0, colon));
        const std::string value = colon == std::string::npos ? "" : trim(entry.substr(colon + 1));
        const int stored = value == "0" ? 0 : value == "1" ? 1 : value == "-" ? -1 : -2;
        if (name.empty() || stored == -2) {
            *error = "byname_replace entry \"" + entry + "\" is not name:0, name:1 or name:- in " + path;
            return false;
        }
        if (stored >= 0 && !out->has_bp_sent_not) {
            *error = "byname_replace entry \"" + entry + "\" needs bp_sent_not in " + path;
            return false;
        }
        if (!out->replace.emplace(name, stored).second) {
            *error = "byname_replace names " + name + " twice in " + path;
            return false;
        }
    }
    return true;
}

bool load_addresses(const char* path, std::map<std::string, uint32_t>* addresses) {
    std::ifstream in(path);
    if (!in)
        return false;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream fields(line);
        std::string address, size, name;
        if (!(fields >> address >> size >> name))
            continue;
        char* end = nullptr;
        errno = 0;
        const unsigned long value = std::strtoul(address.c_str(), &end, 16);
        if (*end || errno || value > 0xFFFFFFFFul)
            continue;
        if (name == "-") {
            for (auto it = addresses->begin(); it != addresses->end();)
                it = it->second == value ? addresses->erase(it) : std::next(it);
            continue;
        }
        (*addresses)[name] = static_cast<uint32_t>(value);
    }
    return true;
}

std::set<std::string> split_names(const char* list) {
    std::set<std::string> out;
    std::string current;
    for (const char* p = list ? list : "";; p++) {
        if (*p == ',' || *p == 0) {
            const std::string name = trim(current);
            if (!name.empty())
                out.insert(name);
            current.clear();
            if (!*p)
                break;
        } else {
            current += *p;
        }
    }
    return out;
}

} // namespace gx_layout
