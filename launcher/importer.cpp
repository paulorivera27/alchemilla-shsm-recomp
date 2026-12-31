// SPDX-License-Identifier: GPL-3.0-or-later
#include "importer.hpp"

#include "disc_font.hpp"
#include "paths.hpp"

#include <cstdio>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <utility>

namespace launcher {

namespace {

/** The first of the two events: a chosen image, and after it a step of the import. */
Uint32 first_event() {
    static const Uint32 first = SDL_RegisterEvents(2);
    return first;
}

/** Puts an event in the queue, from any thread; text goes over to the one who handles it. */
void push(Uint32 type, Sint32 code = 0, std::string* text = nullptr) {
    SDL_Event event{};
    event.type = type;
    event.user.code = code;
    event.user.data1 = text;
    if (!SDL_PushEvent(&event))
        delete text;
}

} // namespace

Importer::Importer(GamePaths paths, const Settings& settings, Pages& pages, PageHost& host)
    : m_paths(std::move(paths)), m_settings(settings), m_pages(pages), m_host(host),
      m_import(m_paths, user_folder("XDG_STATE_HOME", ".local/state") / "disc.log", [] { push(first_event() + 1); }) {
    first_event();
}

Importer::~Importer() {
    stop_sound();
}

/** The answer of the file window may come from its own thread, and after the importer is gone. */
void Importer::select_disc(SDL_Window* window) {
    if (m_choosing)
        return;
    m_choosing = true;
    static const std::string pattern = [] {
        std::string text;
        for (const std::string_view kind : kImageKinds)
            text += (text.empty() ? "" : ";") + std::string(kind);
        return text;
    }();
    static const SDL_DialogFileFilter filters[] = {{"Disc images", pattern.c_str()}};
    const auto answer = [](void*, const char* const* files, int) {
        if (!files)
            push(first_event(), 1, new std::string(SDL_GetError()));
        else
            push(first_event(), 0, new std::string(files[0] ? files[0] : ""));
    };
    SDL_ShowOpenFileDialog(answer, nullptr, window, filters, 1, nullptr, false);
}

bool Importer::event(const SDL_Event& event) {
    if (event.type == first_event())
        image_chosen(event);
    else if (event.type == first_event() + 1)
        show_import();
    else
        return false;
    return true;
}

bool Importer::ask_to_quit(std::function<void()> quit) {
    return state().running() && m_pages.ask_to_quit(std::move(quit));
}

void Importer::image_chosen(const SDL_Event& event) {
    const std::unique_ptr<std::string> text(static_cast<std::string*>(event.user.data1));
    m_choosing = false;
    if (event.user.code != 0) {
        std::error_code ignored;
        std::filesystem::create_directories(m_paths.data, ignored);
        std::fprintf(stderr, "the file window could not be opened: %s\n", text->c_str());
        m_pages.ask("The file window could not be opened",
                    "Put your disc image in the folder " + m_paths.data.string() + ", then choose Check again.",
                    {{"Close", {}}});
    } else if (!text->empty()) {
        m_host.import_disc(*text);
    }
}

/** Shows how far the import is; the letters of a game that has just arrived freeze over the present ones. */
void Importer::show_import() {
    m_pages.show_import();
    if (state().step != ImportStep::Done)
        return;
    const GameFiles& files = m_host.game_files();
    if (m_pages.use_font(read_disc_font(m_paths, files), true))
        play_sound(read_disc_sound(m_paths, files));
}

void Importer::stop_sound() {
    if (!m_sound)
        return;
    SDL_DestroyAudioStream(m_sound);
    m_sound = nullptr;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

/** Plays a sound once at the master volume; without a sound device nothing is heard. */
void Importer::play_sound(const DiscSound& sound) {
    stop_sound();
    if (sound.samples.empty() || !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, sound.rate};
    m_sound = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!m_sound) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }
    const double volume = std::atof(m_settings.value(*find_option("audio.volume")).c_str()) / 100;
    SDL_SetAudioStreamGain(m_sound, static_cast<float>(std::clamp(volume, 0.0, 1.0)));
    SDL_PutAudioStreamData(m_sound, sound.samples.data(),
                           static_cast<int>(sound.samples.size() * sizeof(sound.samples[0])));
    SDL_FlushAudioStream(m_sound);
    SDL_ResumeAudioStreamDevice(m_sound);
}

} // namespace launcher
