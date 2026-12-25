// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The launcher's window: shows the pages, starts the game and backs the save up around each session. */
#include "backups.hpp"
#include "disc_import.hpp"
#include "game.hpp"
#include "pad_keys.hpp"
#include "pages.hpp"
#include "paths.hpp"
#include "settings.hpp"

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/rmlui.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <sys/file.h>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace {

using namespace launcher;

constexpr int kShortestWait = 8;
constexpr int kLongestWait = 1000;

/** Prints Aurora's errors and the warnings about the pages; a fatal error ends the program. */
void on_log(AuroraLogLevel level, const char* module, const char* message, unsigned int length) {
    const bool about_pages = module && std::strstr(module, "rmlui");
    if (level >= LOG_ERROR || (level == LOG_WARNING && about_pages))
        std::fprintf(stderr, "[aurora] %s: %.*s\n", module ? module : "", static_cast<int>(length), message);
    if (level == LOG_FATAL)
        std::abort();
}

/** The program behind the pages. */
class Launcher : public PageHost {
  public:
    explicit Launcher(GamePaths paths)
        : m_paths(std::move(paths)), m_settings(settings_file()), m_pages(m_settings, *this),
          m_session(user_folder("XDG_STATE_HOME", ".local/state") / "game.log"),
          m_import(m_paths, user_folder("XDG_STATE_HOME", ".local/state") / "disc.log",
                   [this] { push(m_import_event); }) {}

    /** Shows the window until the player quits; returns the exit code. */
    int run(const std::filesystem::path& cache);

  private:
    const GameFiles& game_files() override;
    void play() override;
    std::string found_image() override { return find_image(m_paths).string(); }
    void select_disc() override;
    void import_disc(const std::string& image) override;
    void cancel_import() override { m_import.cancel(); }
    ImportState import_state() override { return m_import.state(); }
    void quit() override { m_quit = true; }
    void settings_changed() override;
    std::vector<SaveCopy> save_copies() override;
    std::string copies_folder() override { return copies().folder().string(); }
    void back_up() override;
    void restore(const std::string& name) override;

    Backups copies();
    std::size_t copies_to_keep() const;
    bool refuse_while_running();
    bool back_up_session();
    void start_game();
    void game_ended();
    void image_chosen(const SDL_Event& event);
    static void push(Uint32 type, Sint32 code = 0, std::string* text = nullptr);
    void handle(const AuroraEvent& event);
    void wait_for_event() const;

    GamePaths m_paths;
    Settings m_settings;
    Pages m_pages;
    Session m_session;
    GameFiles m_files;
    PadKeys m_pad;
    SDL_Window* m_window = nullptr;
    std::thread m_waiter;
    SessionEnd m_end;
    Uint32 m_end_event = 0;
    /** Not a member of the object: the file window may answer from its own thread after the launcher is gone. */
    static inline Uint32 s_image_event = 0;
    Uint32 m_import_event = 0;
    bool m_quit = false;
    bool m_playing = false;
    bool m_choosing = false;
    DiscImport m_import;
};

/** Puts an event of the launcher in the queue, from any thread; text goes over to the one who handles it. */
void Launcher::push(Uint32 type, Sint32 code, std::string* text) {
    SDL_Event event{};
    event.type = type;
    event.user.code = code;
    event.user.data1 = text;
    if (!SDL_PushEvent(&event))
        delete text;
}

/** Opens the system's file window; its answer arrives as an s_image_event with the file, or the error and code 1. */
void Launcher::select_disc() {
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
            push(s_image_event, 1, new std::string(SDL_GetError()));
        else
            push(s_image_event, 0, new std::string(files[0] ? files[0] : ""));
    };
    SDL_ShowOpenFileDialog(answer, nullptr, m_window, filters, 1, nullptr, false);
}

void Launcher::image_chosen(const SDL_Event& event) {
    const std::unique_ptr<std::string> text(static_cast<std::string*>(event.user.data1));
    m_choosing = false;
    if (event.user.code != 0)
        m_pages.ask("The file window could not be opened",
                    "Put your disc image in " + (m_paths.source / "private").string() + " and check again. (" + *text +
                        ")",
                    {{"Close", {}}});
    else if (!text->empty())
        import_disc(*text);
}

void Launcher::import_disc(const std::string& image) {
    if (!refuse_while_running())
        m_import.start(image);
}

const GameFiles& Launcher::game_files() {
    m_files = find_game(m_paths);
    return m_files;
}

Backups Launcher::copies() {
    const std::filesystem::path storage = storage_folder();
    if (storage.empty())
        return Backups({}, {});
    return Backups(save_folder(storage, m_files.disc_id), storage.parent_path() / "backups");
}

std::size_t Launcher::copies_to_keep() const {
    return static_cast<std::size_t>(std::atoi(m_settings.value(*find_option("saves.keep")).c_str()));
}

std::vector<SaveCopy> Launcher::save_copies() {
    return copies().list();
}

void Launcher::settings_changed() {
    if (!m_settings.save())
        m_pages.ask("The settings could not be saved", settings_file().string() + " cannot be written.",
                    {{"Close", {}}});
}

bool Launcher::refuse_while_running() {
    if (!is_running(m_paths.runner) && !is_in_use(storage_folder()))
        return false;
    m_pages.ask("The game is already running", "Or another program has its save folder open. Close it first.",
                {{"Close", {}}});
    return true;
}

void Launcher::back_up() {
    if (refuse_while_running())
        return;
    if (m_files.disc_id.empty()) {
        m_pages.notify("The game's files are missing, so its save is not known.");
        return;
    }
    Backups backups = copies();
    const BackupResult result = backups.make(CopyKind::Manual, copies_to_keep());
    m_pages.refresh();
    switch (result) {
    case BackupResult::Done:
        m_pages.notify("The save was copied.");
        break;
    case BackupResult::NoSave:
        m_pages.notify("There is no save yet.");
        break;
    case BackupResult::Unchanged:
        m_pages.notify("The save has not changed since your last copy.");
        break;
    case BackupResult::Failed:
        m_pages.ask("The save was not copied", backups.error(), {{"Close", {}}});
        break;
    }
}

void Launcher::restore(const std::string& name) {
    if (refuse_while_running())
        return;
    if (m_files.disc_id.empty()) {
        m_pages.notify("The game's files are missing, so its save is not known.");
        return;
    }
    Backups backups = copies();
    const bool restored = backups.restore(name, copies_to_keep()) == BackupResult::Done;
    m_pages.refresh();
    if (restored)
        m_pages.notify("The copy is your save now.");
    else
        m_pages.ask("The copy was not restored", "Your save is as it was. " + backups.error(), {{"Close", {}}});
}

/** Makes the automatic copy before or after a session; false when it failed, with the question left to the caller. */
bool Launcher::back_up_session() {
    if (m_settings.value(*find_option("saves.backup")) != "on")
        return true;
    Backups backups = copies();
    if (backups.make(CopyKind::Automatic, copies_to_keep()) != BackupResult::Failed)
        return true;
    std::fprintf(stderr, "the save was not copied: %s\n", backups.error().c_str());
    return false;
}

void Launcher::play() {
    if (!game_files().missing.empty()) {
        m_pages.refresh();
        return;
    }
    if (refuse_while_running())
        return;
    if (back_up_session())
        start_game();
    else
        m_pages.ask("The save could not be copied", "You can play without a copy of the present save.",
                    {{"Play anyway", [this] { start_game(); }}, {"Cancel", {}}});
}

void Launcher::start_game() {
    std::string message;
    if (!m_session.start(m_paths.runner, m_settings.environment(), message)) {
        m_pages.show_end({message, {}, {}}, m_session.log().string());
        return;
    }
    m_playing = true;
    m_pad.clear();
    SDL_HideWindow(m_window);
    m_waiter = std::thread([this] {
        m_end = m_session.wait();
        SDL_Event event{};
        event.type = m_end_event;
        SDL_PushEvent(&event);
    });
}

void Launcher::game_ended() {
    m_waiter.join();
    m_playing = false;
    if (!m_end.window_size.empty()) {
        m_settings.remember_window(m_end.window_size);
        m_settings.save();
    }
    const bool copied = back_up_session();
    SDL_ShowWindow(m_window);
    SDL_RaiseWindow(m_window);
    m_pages.show_end(m_end, m_session.log().string());
    if (!copied)
        m_pages.ask("The save was not copied", "The game has closed, but its save could not be backed up.",
                    {{"Close", {}}});
}

void Launcher::handle(const AuroraEvent& event) {
    if (event.type == AURORA_EXIT) {
        m_quit = true;
    } else if (event.type == AURORA_SDL_EVENT) {
        if (event.sdl.type == m_end_event)
            game_ended();
        else if (event.sdl.type == s_image_event)
            image_chosen(event.sdl);
        else if (event.sdl.type == m_import_event)
            m_pages.show_import();
        else if (!m_playing)
            m_pages.press(m_pad.event(event.sdl, SDL_GetTicks()));
    }
}

/** Sleeps until there is an event, an animation needs the next picture or a held direction may repeat. */
void Launcher::wait_for_event() const {
    const double delay = aurora::rmlui::get_context()->GetNextUpdateDelay() * 1000.0;
    const int longest = m_pad.held() ? kShortestWait : kLongestWait;
    SDL_WaitEventTimeout(nullptr, static_cast<int>(std::clamp<double>(delay, kShortestWait, longest)));
}

int Launcher::run(const std::filesystem::path& cache) {
    const std::string cache_text = cache.string() + "/";
    AuroraConfig config{};
    config.appName = "Thawmere";
    config.userPath = cache_text.c_str();
    config.cachePath = cache_text.c_str();
    config.resourcesPath = THAWMERE_SOURCE_DIR "/launcher/ui/";
    config.allowCpuAdapter = true;
    config.enableRmlUi = true;
    config.windowPosX = -1;
    config.windowPosY = -1;
    config.windowWidth = 1120;
    config.windowHeight = 720;
    config.logCallback = on_log;
    config.logLevel = LOG_WARNING;
    char name[] = "thawmere-launcher";
    char* arguments[] = {name, nullptr};
    const AuroraInfo info = aurora_initialize(1, arguments, &config);
    Rml::Context* context = aurora::rmlui::get_context();
    if (!info.window || !context) {
        std::fprintf(stderr, "error: the window could not be opened\n");
        return 1;
    }
    m_window = info.window;
    m_end_event = SDL_RegisterEvents(3);
    s_image_event = m_end_event + 1;
    m_import_event = m_end_event + 2;
    if (!Rml::LoadFontFace("fonts/NotoSans-Regular.ttf") || !Rml::LoadFontFace("fonts/NotoSans-Bold.ttf") ||
        !m_pages.open(*context)) {
        std::fprintf(stderr, "error: the pages in %s could not be loaded\n", config.resourcesPath);
        return 1;
    }
    while (!m_quit || m_playing) {
        for (const AuroraEvent* event = aurora_update(); event && event->type != AURORA_NONE; event++)
            handle(*event);
        m_pages.press(m_pad.repeat(SDL_GetTicks()));
        if (aurora_begin_frame()) {
            aurora_end_frame();
            wait_for_event();
        } else if (!m_playing) {
            SDL_WaitEventTimeout(nullptr, kLongestWait / 10);
        }
    }
    return 0;
}

/** Takes the lock that keeps a second launcher from starting; false when another one holds it. */
bool take_lock(const std::filesystem::path& file) {
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;
}

} // namespace

int main(int argc, char** argv) {
    GamePaths paths{THAWMERE_SOURCE_DIR, THAWMERE_BUILD_DIR, THAWMERE_BUILD_DIR "/native/thawmere-native"};
    if (argc == 3 && std::strcmp(argv[1], "--runner") == 0) {
        paths.runner = argv[2];
    } else if (argc != 1) {
        std::fprintf(stderr, "usage: %s [--runner FILE]\n", argv[0]);
        return 2;
    }
    const std::filesystem::path cache = user_folder("XDG_CACHE_HOME", ".cache") / "launcher";
    std::error_code error;
    std::filesystem::create_directories(cache, error);
    if (!cache.is_absolute() || error) {
        std::fprintf(stderr, "error: no folder for the launcher's own files (%s)\n", cache.c_str());
        return 1;
    }
    if (!take_lock(cache / "lock")) {
        std::fprintf(stderr, "error: the launcher is already open\n");
        return 1;
    }
    int code = 0;
    {
        Launcher launcher(std::move(paths));
        code = launcher.run(cache);
    }
    aurora_shutdown();
    return code;
}
