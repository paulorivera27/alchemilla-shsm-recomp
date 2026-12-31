// SPDX-License-Identifier: GPL-3.0-or-later
/** @file What the pages need to import a disc image: the system's file window, the import and the sound at its end. */
#pragma once

#include "disc_import.hpp"
#include "disc_sound.hpp"
#include "game.hpp"
#include "pages.hpp"
#include "settings.hpp"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <filesystem>
#include <functional>
#include <string>

namespace launcher {

/** Imports a disc image for the pages of a window; its events come back through event(). */
class Importer {
  public:
    /** settings, pages and host must outlive it. Its log is in the user's state folder. */
    Importer(GamePaths paths, const Settings& settings, Pages& pages, PageHost& host);
    /** Cancels an import that is still running, waits for it and ends the sound. */
    ~Importer();
    Importer(const Importer&) = delete;
    Importer& operator=(const Importer&) = delete;

    /** Opens the system's file window over window; the host then gets the chosen file through import_disc(). */
    void select_disc(SDL_Window* window);

    /** Checks the image and copies its files. Does nothing while an import is running. */
    void start(const std::string& image) { m_import.start(image); }

    /** Prepares the game whose files are already there. */
    void prepare() { m_import.prepare(); }

    void cancel() { m_import.cancel(); }

    /** Asks before quit ends a running import. Returns false when none runs or it has asked already. */
    bool ask_to_quit(std::function<void()> quit);

    ImportState state() const { return m_import.state(); }

    /** Handles an event of the window; returns whether it was one of the importer's own. */
    bool event(const SDL_Event& event);

    void stop_sound();

  private:
    void image_chosen(const SDL_Event& event);
    void show_import();
    void play_sound(const DiscSound& sound);

    GamePaths m_paths;
    const Settings& m_settings;
    Pages& m_pages;
    PageHost& m_host;
    SDL_AudioStream* m_sound = nullptr;
    bool m_choosing = false;
    DiscImport m_import;
};

} // namespace launcher
