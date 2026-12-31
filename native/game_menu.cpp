// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_menu.hpp"

#include "app_paths.h"
#include "disc_font.hpp"
#include "graphics_start.hpp"
#include "importer.hpp"
#include "menu_keys.hpp"
#include "pad_keys.hpp"
#include "pages.hpp"
#include "paths.hpp"
#include "request.hpp"
#include "settings.hpp"
#include "state.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <SDL3/SDL_timer.h>

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace {

using namespace launcher;

static_assert(kStateSlots == STATE_SLOTS);

/** Where the runner finds the game when no other folder is given; the runner itself is this program. */
GamePaths game_paths() {
    GamePaths paths = own_paths();
    paths.runner = "/proc/self/exe";
    return paths;
}

/** The pages over the game, and what they ask for. */
class GameMenu : private PageHost {
  public:
    GameMenu(SDL_Window* window, GameMenuActions actions, GameMenuStart start)
        : m_actions(std::move(actions)), m_settings(settings_file()), m_pages(m_settings, *this),
          m_copies({}, launcher::copies_folder()), m_window(window), m_importing(start == GameMenuStart::Import),
          m_waiting(start != GameMenuStart::Closed) {
        if (m_importing)
            m_importer.emplace(game_paths(), m_settings, m_pages, static_cast<PageHost&>(*this));
        if (const char* file = std::getenv(kRequestVariable))
            m_request_file = file;
        for (const Option& option : options())
            if (applies_at_once(option))
                m_applied[option.key] = m_settings.value(option);
    }

    /** Loads the pages, hidden unless the menu waits for Play; false when they cannot be loaded. */
    bool load(Rml::Context& context) {
        m_settings.offer("display.backend", launcher::detected_graphics());
        if (!m_pages.open(context))
            return false;
        m_pages.use_font(read_disc_font(game_paths(), find_game(game_paths())), false);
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
    bool waiting() const override { return m_waiting && !m_importing; }
    bool ask_to_quit() { return m_importer && m_importer->ask_to_quit(m_actions.quit); }
    bool importing() const;
    void end_import();

  private:
    bool in_game() const override { return !m_importing; }
    bool in_game_window() const override { return true; }
    void leave() override { m_keys.leave(m_gamepad); }
    void play() override;
    void quit() override;
    void settings_changed() override;
    void controls_changed() override { m_actions.reload_controls(); }
    bool blank_grain() const override { return m_actions.blank_grain(); }
    const GameFiles& game_files() override;
    std::string found_image() override { return find_image(game_paths()).string(); }
    void select_disc() override;
    void import_disc(const std::string& image) override;
    void prepare_game() override {
        if (m_importer)
            m_importer->prepare();
    }
    void cancel_import() override;
    ImportState import_state() override { return m_importer ? m_importer->state() : ImportState{}; }
    std::vector<SaveCopy> save_copies() override { return m_copies.list(); }
    std::string copies_folder() override { return m_copies.folder().string(); }
    void back_up() override {}
    bool can_restart() const override { return !m_importing && !m_request_file.empty(); }
    void restart() override { end_with({RequestKind::Restart, {}}); }
    void restore(const std::string& name) override;
    States states() override { return States(states_folder(), m_actions.disc_id()); }
    void load_state(const SavedState& state) override;
    void save_state(int slot) override;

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
    SDL_Window* m_window;
    /** Only in a menu that began with the import, also afterwards: its sound may still play. */
    std::optional<Importer> m_importer;
    bool m_open = false;
    /** True until the game that was imported starts. */
    bool m_importing;
    /** True until the first Play of a menu that was open from the start. */
    bool m_waiting;
    /** True once the pages have been told that the game is known. */
    bool m_game_known = false;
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

const GameFiles& GameMenu::game_files() {
    if (m_importing)
        m_files = find_game(game_paths());
    return m_files;
}

void GameMenu::select_disc() {
    if (m_importer)
        m_importer->select_disc(m_window);
}

void GameMenu::import_disc(const std::string& image) {
    if (m_importing)
        m_importer->start(image);
}

void GameMenu::cancel_import() {
    if (m_importer)
        m_importer->cancel();
}

/** The frost at the end of an import melts before the game starts, unless the player has already chosen Play. */
bool GameMenu::importing() const {
    if (!m_importing)
        return false;
    return m_importer->state().running() || !m_files.missing.empty() || (m_waiting && m_pages.freezing());
}

void GameMenu::end_import() {
    m_settings.export_environment();
    m_importing = false;
    m_pages.use_font(read_disc_font(game_paths(), m_files), false);
    m_pages.enter_game();
    if (!m_waiting)
        set_open(false);
}

void GameMenu::load_state(const SavedState& state) {
    const std::string problem = m_actions.load_state(state.file.string(), state.previous ? 0 : state.slot, m_waiting);
    if (problem.empty())
        play();
    else
        m_pages.notify(problem);
}

void GameMenu::save_state(int slot) {
    const std::string problem = m_actions.save_state(slot);
    if (problem.empty())
        set_open(false);
    else
        m_pages.notify(problem);
}

void GameMenu::restore(const std::string& name) {
    if (m_importing)
        m_pages.notify("You can restore a backup once the game's files are in place.");
    else
        end_with({RequestKind::Restore, name});
}

bool GameMenu::event(const SDL_Event& event) {
    if (m_importer && m_importer->event(event))
        return true;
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
    if (!m_game_known && !m_actions.disc_id().empty()) {
        m_game_known = true;
        m_pages.game_known();
    }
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
    if (m_importing && !game_files().missing.empty()) {
        m_pages.refresh();
        return;
    }
    m_waiting = false;
    if (!m_importing)
        set_open(false);
}

void GameMenu::quit() {
    if (m_waiting) {
        if (!ask_to_quit())
            m_actions.quit();
        return;
    }
    m_pages.ask("Quit the game?", "Everything since your last save in the game will be lost.",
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
    static const std::string folder = std::string(app_paths()->resources) + "/launcher/ui/";
    return folder.c_str();
}

bool game_menu_only_disc_missing() {
    return find_game(game_paths()).only_disc_missing();
}

bool game_menu_load(Rml::Context* context, SDL_Window* window, GameMenuActions actions, GameMenuStart start) {
    if (context) {
        auto menu = std::make_unique<GameMenu>(window, std::move(actions), start);
        if (menu->load(*context)) {
            g_menu = menu.release();
            return true;
        }
    }
    std::fprintf(stderr, "[menu] the pages in %s could not be loaded; no menu\n", game_menu_resources());
    return false;
}

bool game_menu_ask_to_quit() {
    return g_menu && g_menu->ask_to_quit();
}

bool game_menu_importing() {
    return g_menu && g_menu->importing();
}

void game_menu_end_import() {
    if (g_menu)
        g_menu->end_import();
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
