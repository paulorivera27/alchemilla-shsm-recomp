// SPDX-License-Identifier: GPL-3.0-or-later
#include "texture_pack.hpp"

#include "paths.hpp"

#include <aurora/texture.hpp>

#include <filesystem>

namespace {

aurora::texture::ReplacementGroup g_pack;

} // namespace

bool texture_pack_blank_grain() {
    return !g_pack.registrations.empty() && aurora::texture::blank_replacement_refused();
}

std::string texture_pack_set(bool on) {
    aurora::texture::unregister_replacements(g_pack);
    g_pack = {};
    if (!on)
        return "Texture pack off";
    const std::filesystem::path folder = launcher::textures_folder();
    if (folder.empty())
        return "No home folder for a texture pack";
    g_pack = aurora::texture::load_replacement_directory(folder);
    const size_t count = g_pack.registrations.size();
    if (count == 0)
        return "No textures in " + folder.string();
    return "Texture pack: " + std::to_string(count) + (count == 1 ? " texture" : " textures");
}
