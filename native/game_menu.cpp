// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_menu.hpp"

#include "disc_font.hpp"
#include "menu_keys.hpp"
#include "pad_keys.hpp"
#include "pages.hpp"
#include "paths.hpp"
#include "request.hpp"
#include "settings.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <SDL3/SDL_timer.h>

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <utility>

namespace {

using namespace launcher;

/** The pages over the game, and what they ask for. */
class GameMenu : private PageHost {
  public:
    GameMenu(GameMenuActions actions, bool waiting)
        : m_actions(std::move(actions)), m_settings(settings_file()), m_pages(m_settings, *this),
          m_copies({}, launcher::copies_folder()), m_waiting(waiting) {
        if (const char* file = std::getenv(kRequestVariable))
            m_request_file = file;
        for (const Option& option : options())
            if (applies_at_once(option))
                m_applied[option.key] = m_settings.value(option);
    }

    /** Loads the pages, hidden unless the menu waits for Play; false when they cannot be loaded. */
    bool load(Rml::Context& context) {
        if (!m_pages.open(context))
            return false;
        const GamePaths paths{THAWMERE_SOURCE_DIR, THAWMERE_BUILD_DIR, {}};
        m_pages.use_font(read_disc_font(paths, find_game(paths)), false);
        m_open = m_waiting;
        if (!m_open)
            m_pages.hide();
        return true;
    }

    bool event(const SDL_Event& event);
    bool repeat();
    void set_open(bool open);
    void set_mode(bool fullscreen);
    bool is_open() const { return m_open; }
    bool waiting() const override { return m_waiting; }

  private:
    bool in_game() const override { return true; }
    void leave() override { m_keys.leave(m_gamepad); }
    void play() override;
    void quit() override;
    void settings_changed() override;
    void controls_changed() override { m_actions.reload_controls(); }
    const GameFiles& game_files() override { return m_files; }
    std::string found_image() override { return {}; }
    void select_disc() override {}
    void import_disc(const std::string&) override {}
    void cancel_import() override {}
    ImportState import_state() override { return {}; }
    std::vector<SaveCopy> save_copies() override { return m_copies.list(); }
    std::string copies_folder() override { return m_copies.folder().string(); }
    void back_up() override {}
    bool can_restart() const override { return !m_request_file.empty(); }
    void restart() override { end_with({RequestKind::Restart, {}}); }
    void restore(const std::string& name) override { end_with({RequestKind::Restore, name}); }

    void take(MenuStep step);
    void end_with(const Request& request);

    GameMenuActions m_actions;
    Settings m_settings;
    Pages m_pages;
    MenuKeys m_keys;
    PadKeys m_pad;
    GameFiles m_files;
    /** The copies of the save; only read here. */
    Backups m_copies;
    /** Where a request to the launcher goes; empty when no launcher waits for the end of the game. */
    std::filesystem::path m_request_file;
    /** The last value, by key, of each option that applies at once: from the settings at first, then as applied. */
    std::map<std::string_view, std::string> m_applied;
    bool m_open = false;
    /** True until the first Play of a menu that was open from the start. */
    bool m_waiting;
    /** True while the pages handle a key of the gamepad. */
    bool m_gamepad = false;
};

/** Only game_menu_unload() deletes it: a run that ends through exit() must not touch the pages any more. */
GameMenu* g_menu;

/** Opens or closes the menu as a key asked; only Play closes a menu that waits for it. */
void GameMenu::take(MenuStep step) {
    if (step != MenuStep::None && !m_waiting)
        set_open(step == MenuStep::Open);
}

bool GameMenu::event(const SDL_Event& event) {
    if (m_open && m_pages.event(event)) {
        m_pad.clear();
        return true;
    }
    if (MenuKeys::owns(event)) {
        take(m_keys.press(event, m_open));
        return true;
    }
    if (m_open) {
        m_gamepad = true;
        m_pages.press(m_pad.event(event, SDL_GetTicks()));
        m_gamepad = false;
        take(m_keys.after_gamepad());
    }
    return false;
}

bool GameMenu::repeat() {
    m_pages.press(m_pad.repeat(SDL_GetTicks()));
    m_pages.tick();
    return m_pad.held();
}

void GameMenu::set_open(bool open) {
    if (m_open == open)
        return;
    m_open = open;
    m_pad.clear();
    if (open)
        m_pages.show();
    else
        m_pages.hide();
}

void GameMenu::set_mode(bool fullscreen) {
    const Option& option = *find_option("display.mode");
    if (Settings::is_locked(option))
        return;
    const std::string mode = fullscreen ? "fullscreen" : "windowed";
    m_applied[option.key] = mode;
    if (m_settings.value(option) != mode && m_settings.choose(option, mode) && m_open)
        m_pages.refresh();
}

void GameMenu::play() {
    m_waiting = false;
    set_open(false);
}

void GameMenu::quit() {
    if (m_waiting) {
        m_actions.quit();
        return;
    }
    m_pages.ask("Quit the game?", "Everything since the last save in the game is lost.",
                {{"Quit", m_actions.quit}, {"Cancel", {}}});
}

/** Ends the game with a request to the launcher. */
void GameMenu::end_with(const Request& request) {
    std::string reason;
    if (write_request(m_request_file, request, reason))
        m_actions.quit();
    else
        m_pages.ask("The game cannot be restarted", m_request_file.string() + " cannot be written: " + reason,
                    {{"Close", {}}});
}

/** Saves the settings and puts those that changed and apply at once into force. */
void GameMenu::settings_changed() {
    for (auto& [key, applied] : m_applied) {
        const Option& option = *find_option(key);
        const std::string value = m_settings.value(option);
        if (Settings::is_locked(option) || value == applied)
            continue;
        applied = value;
        m_actions.apply(key, value);
    }
    if (!m_settings.save())
        m_pages.ask("The settings could not be saved", save_problem(), {{"Close", {}}});
}

} // namespace

const char* game_menu_resources() {
    return THAWMERE_SOURCE_DIR "/launcher/ui/";
}

bool game_menu_load(Rml::Context* context, GameMenuActions actions, bool waiting) {
    if (context) {
        auto menu = std::make_unique<GameMenu>(std::move(actions), waiting);
        if (menu->load(*context)) {
            g_menu = menu.release();
            return true;
        }
    }
    std::fprintf(stderr, "[menu] the pages in %s could not be loaded; no menu\n", game_menu_resources());
    return false;
}

void game_menu_unload() {
    delete std::exchange(g_menu, nullptr);
}

bool game_menu_event(const SDL_Event& event) {
    return g_menu && g_menu->event(event);
}

bool game_menu_repeat() {
    return g_menu && g_menu->repeat();
}

void game_menu_set_open(bool open) {
    if (g_menu)
        g_menu->set_open(open);
}

void game_menu_set_mode(bool fullscreen) {
    if (g_menu)
        g_menu->set_mode(fullscreen);
}

bool game_menu_open() {
    return g_menu && g_menu->is_open();
}

bool game_menu_waiting() {
    return g_menu && g_menu->waiting();
}
