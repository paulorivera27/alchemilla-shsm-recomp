// SPDX-License-Identifier: GPL-3.0-or-later
#include "texture_pack.hpp"

#include <aurora/texture.hpp>

#include <cstdlib>
#include <filesystem>

namespace {

aurora::texture::ReplacementGroup g_pack;

/** The folder of the pack; empty without a home folder. */
std::filesystem::path pack_folder() {
    const char* data = std::getenv("XDG_DATA_HOME");
    if (data && data[0] == '/')
        return std::filesystem::path(data) / "Thawmere" / "textures";
    const char* home = std::getenv("HOME");
    if (home && home[0] == '/')
        return std::filesystem::path(home) / ".local/share/Thawmere/textures";
    return {};
}

} // namespace

std::string texture_pack_set(bool on) {
    aurora::texture::unregister_replacements(g_pack);
    g_pack = {};
    if (!on)
        return "Texture pack off";
    const std::filesystem::path folder = pack_folder();
    if (folder.empty())
        return "No home folder for a texture pack";
    g_pack = aurora::texture::load_replacement_directory(folder);
    const size_t count = g_pack.registrations.size();
    if (count == 0)
        return "No textures in " + folder.string();
    return "Texture pack: " + std::to_string(count) + (count == 1 ? " texture" : " textures");
}
