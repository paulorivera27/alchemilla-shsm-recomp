// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The pages of the launcher and of the menu in the game: Play, Display, Graphics, Audio, System and Saves. They show
 * the settings and tell a PageHost what the player asks for; they know neither the window nor how the game is started.
 */
#pragma once

#include "backups.hpp"
#include "disc_import.hpp"
#include "game.hpp"
#include "pad_keys.hpp"
#include "settings.hpp"

#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Types.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace Rml {
class Context;
class Element;
class ElementDocument;
} // namespace Rml

namespace launcher {

/** What the pages ask of the program that shows them. */
class PageHost {
  public:
    virtual ~PageHost() = default;
    /** True for the menu over a running game: play() goes on with it, and what needs a closed game is left out. */
    virtual bool in_game() const { return false; }
    /** True while the game runs behind the pages and waits for play(); only in the game. */
    virtual bool waiting() const { return false; }
    /** True when restart() and restore() work in the game, because the launcher waits for its end. */
    virtual bool can_restart() const { return false; }
    /** Ends the game and starts it again; only in the game. */
    virtual void restart() {}
    /** The player goes back from the pages; only in the game. */
    virtual void leave() {}
    virtual const GameFiles& game_files() = 0;
    virtual void play() = 0;
    /** The disc image offered without asking for one; empty when there is none. */
    virtual std::string found_image() = 0;
    /** Lets the player choose a disc image and imports it. */
    virtual void select_disc() = 0;
    virtual void import_disc(const std::string& image) = 0;
    virtual void cancel_import() = 0;
    virtual ImportState import_state() = 0;
    virtual void quit() = 0;
    virtual void settings_changed() = 0;
    virtual std::vector<SaveCopy> save_copies() = 0;
    virtual std::string copies_folder() = 0;
    virtual void back_up() = 0;
    virtual void restore(const std::string& name) = 0;
};

/** One button of a question; action runs after the question has closed. */
struct Answer {
    std::string label;
    std::function<void()> action;
};

class Pages : private Rml::EventListener {
  public:
    /** settings and host must outlive the pages. */
    Pages(Settings& settings, PageHost& host);
    ~Pages() override;
    Pages(const Pages&) = delete;
    Pages& operator=(const Pages&) = delete;

    /**
     * Loads the document and its fonts from the context's file interface and shows the first page. Returns false on
     * failure.
     */
    bool open(Rml::Context& context);

    /**
     * Changes the texts to this TrueType font; a letter it lacks stays in the usual one. With freeze the change is
     * shown as frost that grows over the page. Returns false and changes nothing when the font is empty or unusable or
     * when one is already in use.
     */
    bool use_font(std::vector<std::byte> font, bool freeze);

    /** Shows the pages again, from the Play page and without an open question. */
    void show();

    /** Hides the pages; they take no input until they are shown again. */
    void hide();

    /** Handles a key of the gamepad or the keyboard. */
    void press(PageKey key);

    /** Builds the page in view again, after something it shows has changed. */
    void refresh();

    /**
     * Shows how far the import of the disc image is and builds the page again when its step has changed. The end of
     * the import moves the focus to the page's tab, so that a press meant for Cancel starts nothing.
     */
    void show_import();

    /** Shows a line at the bottom of the window until the next action. */
    void notify(const std::string& text);

    /** Shows the end of the last session on the Play page; an empty message removes it. */
    void show_end(const SessionEnd& end, const std::string& log);

    /** Asks a question over the page. The last answer is also the one for going back. */
    void ask(const std::string& title, const std::string& text, std::vector<Answer> answers);

  private:
    void ProcessEvent(Rml::Event& event) override;

    void show_page(std::size_t index);
    void activate(Rml::Element* item);
    void change(Rml::Element* item, int direction, bool wrap);
    void update_values();
    void update_value(Rml::Element* item);
    void show_help(Rml::Element* item);
    void answer(std::size_t index);
    void focus(Rml::Element* item);
    void move(int direction);
    bool in_group(const char* group) const;
    Rml::ElementList items(const char* group) const;
    Rml::Element* focused_item() const;

    std::string play_page();
    std::string summary() const;
    bool needs_restart(const Option& option) const;
    std::string option_note(const Option& option) const;
    std::string missing_page(const GameFiles& files);
    std::string import_page() const;
    void update_import();
    std::string options_page(Page page);
    std::string saves_page();
    std::string page_content(std::size_t index);

    Settings& m_settings;
    PageHost& m_host;
    Rml::ElementDocument* m_document = nullptr;
    bool m_shown = false;
    std::size_t m_page = 0;
    ImportState m_import;
    SessionEnd m_end;
    std::string m_log;
    std::vector<Answer> m_answers;
    /** The item of the page that had the focus before the question, counted from 0; -1 for the page's tab. */
    std::ptrdiff_t m_before_question = -1;
};

} // namespace launcher
