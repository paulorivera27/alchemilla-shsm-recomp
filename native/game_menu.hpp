// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The menu over the running game (ALCHEMILLA_MENU): the launcher's pages, shown by the runner. It knows whether the
 * menu is open and turns events into page keys; the window code shows it, holds the game and applies the options.
 */
#pragma once

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <functional>
#include <string>
#include <string_view>

namespace Rml {
class Context;
}

/** What the menu asks of the window code. */
struct GameMenuActions {
    /** Puts the new value of an option that applies at once (launcher::applies_at_once) into force; key names it. */
    std::function<void(std::string_view key, const std::string& value)> apply;
    /** Reads the bindings file again and puts it into force. */
    std::function<void()> reload_controls;
    /** The game that runs; empty while that is not known yet. */
    std::function<std::string()> disc_id;
    /** Saves a state to the slot once the game goes on. Returns why that is refused, else an empty text. */
    std::function<std::string(int slot)> save_state;
    /**
     * Loads the state in file once the game goes on and makes slot the current one, unless it is 0. starting tells that
     * the game may still be starting. Returns why that is refused, else an empty text.
     */
    std::function<std::string(const std::string& file, int slot, bool starting)> load_state;
    /** Whether the texture pack in use has a blank film grain, so that the game's own is drawn. */
    std::function<bool()> blank_grain;
    /** Ends the run. */
    std::function<void()> quit;
};

/** Returns the folder with the pages and their fonts, for Aurora's resourcesPath. */
const char* game_menu_resources();

/** Returns whether the game could start if its files were imported from a disc image. */
bool game_menu_only_disc_missing();

/** How the menu begins. */
enum class GameMenuStart {
    Closed,
    /** Open in front of the running game until the player chooses Play. */
    Waiting,
    /** Open before there is a game: it imports the game's files, and then waits like Waiting. */
    Import,
};

/**
 * Loads the menu into the context of the window. Returns false, with the reason on stderr, when it cannot.
 */
bool game_menu_load(Rml::Context* context, SDL_Window* window, GameMenuActions actions, GameMenuStart start);

/** Asks before the window closes while the game's files are imported; returns whether it asked. */
bool game_menu_ask_to_quit();

/** Returns whether a menu that began with Import still needs the player, or still shows the end of the import. */
bool game_menu_importing();

/**
 * Ends the import: puts the settings into the environment, for the game that starts now, and turns the pages into its
 * menu. Closes the menu when the player has already chosen Play.
 */
void game_menu_end_import();

/** Removes the menu; call it before Aurora ends. */
void game_menu_unload();

/**
 * Handles an event: the press of Escape or of a gamepad's Guide button opens the menu, Guide closes it, and Escape goes
 * back in it; neither closes a menu that waits for Play. While it is open a gamepad's other keys work the pages. The
 * keyboard and the mouse reach the pages through Aurora. Returns whether the event belongs to Escape or Guide, repeats
 * and releases included, or to a page that waits for a button. Does nothing without a loaded menu.
 */
bool game_menu_event(const SDL_Event& event);

/**
 * Repeats a direction held on a gamepad and ends a wait for a button; returns whether a direction is held. Call it for
 * every picture of the open menu.
 */
bool game_menu_repeat();

/** Opens or closes the menu; does nothing without a loaded menu. */
void game_menu_set_open(bool open);

/**
 * Tells the menu whether the window is fullscreen now, whoever changed it: the pages then show that as the display
 * mode, and it is saved with the next change of a setting.
 */
void game_menu_set_mode(bool fullscreen);

/** Returns whether the menu is open. */
bool game_menu_open();

/** Returns whether the menu is open in front of the running game, which goes on without input until Play. */
bool game_menu_waiting();
