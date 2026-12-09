// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_layout.hpp"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

namespace gx_layout {

namespace {

/** Returns text with surrounding blanks removed. */
std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return "";
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

} // namespace

bool load(const char* path, Layout* out, std::string* error) {
    std::ifstream in(path);
    if (!in) {
        *error = std::string("cannot read the layout file ") + path;
        return false;
    }
    std::map<std::string, std::string> values;
    for (std::string line; std::getline(in, line);) {
        const size_t hash = line.find('#');
        if (hash != std::string::npos)
            line.erase(hash);
        const size_t eq = line.find('=');
        if (eq != std::string::npos)
            values[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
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
    out->has_bp_sent_not = false;
    out->bp_sent_not = 0;
    out->replace.clear();
    const auto flag = values.find("bp_sent_not");
    if (flag != values.end()) {
        char* end = nullptr;
        errno = 0;
        const long long value = std::strtoll(flag->second.c_str(), &end, 0);
        if (flag->second.empty() || *end || errno || value < 0 || value > 0xffff) {
            *error = std::string("layout key bp_sent_not is not a number from 0 to 0xffff in ") + path;
            return false;
        }
        out->has_bp_sent_not = true;
        out->bp_sent_not = static_cast<uint32_t>(value);
    }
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
