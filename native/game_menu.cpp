// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_menu.hpp"

#include "menu_keys.hpp"
#include "pad_keys.hpp"
#include "pages.hpp"
#include "paths.hpp"
#include "settings.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <SDL3/SDL_timer.h>

#include <cstdio>
#include <map>
#include <memory>
#include <utility>

namespace {

using namespace launcher;

/** The pages over the game, and what they ask for. */
class GameMenu : private PageHost {
  public:
    explicit GameMenu(GameMenuActions actions)
        : m_actions(std::move(actions)), m_settings(settings_file()), m_pages(m_settings, *this) {
        for (const Option& option : options())
            if (applies_at_once(option))
                m_applied[option.key] = m_settings.value(option);
    }

    /** Loads the pages, hidden; false when they cannot be loaded. */
    bool load(Rml::Context& context) {
        if (!m_pages.open(context))
            return false;
        m_pages.hide();
        return true;
    }

    bool event(const SDL_Event& event);
    bool repeat();
    void set_open(bool open);
    void set_mode(bool fullscreen);
    bool is_open() const { return m_open; }

  private:
    bool in_game() const override { return true; }
    void leave() override { m_keys.leave(m_gamepad); }
    void play() override { set_open(false); }
    void quit() override;
    void settings_changed() override;
    const GameFiles& game_files() override { return m_files; }
    std::string found_image() override { return {}; }
    void select_disc() override {}
    void import_disc(const std::string&) override {}
    void cancel_import() override {}
    ImportState import_state() override { return {}; }
    std::vector<SaveCopy> save_copies() override { return {}; }
    std::string copies_folder() override { return {}; }
    void back_up() override {}
    void restore(const std::string&) override {}

    void take(MenuStep step);

    GameMenuActions m_actions;
    Settings m_settings;
    Pages m_pages;
    MenuKeys m_keys;
    PadKeys m_pad;
    GameFiles m_files;
    /** The last value, by key, of each option that applies at once: from the settings at first, then as applied. */
    std::map<std::string_view, std::string> m_applied;
    bool m_open = false;
    /** True while the pages handle a key of the gamepad. */
    bool m_gamepad = false;
};

/** Only game_menu_unload() deletes it: a run that ends through exit() must not touch the pages any more. */
GameMenu* g_menu;

/** Opens or closes the menu as a key asked. */
void GameMenu::take(MenuStep step) {
    if (step != MenuStep::None)
        set_open(step == MenuStep::Open);
}

bool GameMenu::event(const SDL_Event& event) {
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

void GameMenu::quit() {
    m_pages.ask("Quit the game?", "Everything since the last save in the game is lost.",
                {{"Quit", m_actions.quit}, {"Cancel", {}}});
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

bool game_menu_load(Rml::Context* context, GameMenuActions actions) {
    if (context && Rml::LoadFontFace("fonts/NotoSans-Regular.ttf") && Rml::LoadFontFace("fonts/NotoSans-Bold.ttf")) {
        auto menu = std::make_unique<GameMenu>(std::move(actions));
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
