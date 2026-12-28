// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_TEXTURE_PACK_HPP
#define THAWMERE_TEXTURE_PACK_HPP

#include <string>

/**
 * Shows the textures of the folder textures in the player's data folder in place of the game's own, or the game's own
 * again. The folder is made when it is missing and read anew each time. Returns a line for the player that says what
 * was found.
 */
std::string texture_pack_set(bool on);

#endif
