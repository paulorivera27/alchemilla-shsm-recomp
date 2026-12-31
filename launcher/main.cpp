// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The launcher: starts the game, whose own menu is all the player sees, and backs the save up around each session. Its
 * own window with the pages opens when the game cannot start, when it ended with a problem and with --window.
 */
#include "backups.hpp"
#include "disc_font.hpp"
#include "game.hpp"
#include "graphics_start.hpp"
#include "importer.hpp"
#include "pad_keys.hpp"
#include "pages.hpp"
#include "paths.hpp"
#include "request.hpp"
#include "settings.hpp"

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/rmlui.hpp>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

constexpr const char* kStateVariable = "ALCHEMILLA_STATE_LOAD";
constexpr const char* kStorageBusy =
    "The game is running, or another program is using its save folder. Close it first.";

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
          m_request_file(user_folder("XDG_STATE_HOME", ".local/state") / "menu-request"),
          m_importer(m_paths, m_settings, m_pages, *this) {}

    /**
     * Runs the game without a window of the launcher until the player quits it. Returns false when there is something
     * to show in the window: the game cannot start, it ended with a problem, or its save could not be copied. When only
     * the disc is missing, the game's own window asks for it, unless it is not known which disc's save to copy.
     */
    bool run_sessions();

    /** Shows the window until the player quits; returns the exit code. */
    int run(const std::filesystem::path& cache);

    /** Returns whether run opened the window; Aurora then has to be shut down. */
    bool has_window() const { return m_window != nullptr; }

  private:
    const GameFiles& game_files() override;
    void play() override { play_from({}); }
    std::string found_image() override { return find_image(m_paths).string(); }
    void select_disc() override { m_importer.select_disc(m_window); }
    void import_disc(const std::string& image) override;
    void prepare_game() override {
        if (!refuse_while_running())
            m_importer.prepare();
    }
    void cancel_import() override { m_importer.cancel(); }
    ImportState import_state() override { return m_importer.state(); }
    void quit() override {
        if (!m_importer.ask_to_quit([this] { m_quit = true; }))
            m_quit = true;
    }
    void settings_changed() override;
    std::vector<SaveCopy> save_copies() override;
    std::string copies_folder() override { return copies().folder().string(); }
    void back_up() override;
    void restore(const std::string& name) override;
    States states() override { return States(states_folder(), save_disc()); }
    void load_state(const SavedState& state) override;

    std::string save_disc() const;
    Backups copies();
    std::size_t copies_to_keep() const;
    bool storage_busy();
    bool refuse_while_running();
    bool back_up_session();
    bool start_session(std::string_view menu, const std::string& state = {});
    void play_from(const std::string& state);
    bool finish_session();
    void show_problems();
    void start_game(const std::string& state);
    void game_ended();
    void handle(const AuroraEvent& event);
    void wait_for_event() const;

    GamePaths m_paths;
    Settings m_settings;
    Pages m_pages;
    Session m_session;
    std::filesystem::path m_request_file;
    /** What went wrong around a session, to be shown in the window: a title and a text. */
    std::vector<std::pair<std::string, std::string>> m_problems;
    GameFiles m_files;
    PadKeys m_pad;
    SDL_Window* m_window = nullptr;
    std::thread m_waiter;
    SessionEnd m_end;
    Uint32 m_end_event = 0;
    bool m_quit = false;
    bool m_playing = false;
    Importer m_importer;
};

void Launcher::import_disc(const std::string& image) {
    if (!refuse_while_running())
        m_importer.start(image);
}

const GameFiles& Launcher::game_files() {
    m_files = find_game(m_paths);
    return m_files;
}

/** The disc ID the save belongs to: the game's, or without its files the only one known here; else empty. */
std::string Launcher::save_disc() const {
    if (!m_files.disc_id.empty())
        return m_files.disc_id;
    const std::vector<std::string> known = known_discs(m_paths);
    return known.size() == 1 ? known.front() : std::string{};
}

Backups Launcher::copies() {
    const std::filesystem::path storage = storage_folder();
    return Backups(storage.empty() ? storage : save_folder(storage, save_disc()), launcher::copies_folder());
}

std::size_t Launcher::copies_to_keep() const {
    return static_cast<std::size_t>(std::atoi(m_settings.value(*find_option("saves.keep")).c_str()));
}

std::vector<SaveCopy> Launcher::save_copies() {
    return copies().list();
}

void Launcher::settings_changed() {
    if (!m_settings.save())
        m_pages.ask("The settings could not be saved", save_problem(), {{"Close", {}}});
}

bool Launcher::refuse_while_running() {
    if (!storage_busy())
        return false;
    m_pages.ask("The game is already running", kStorageBusy, {{"Close", {}}});
    return true;
}

void Launcher::back_up() {
    if (refuse_while_running())
        return;
    if (save_disc().empty()) {
        m_pages.notify("The game's files are missing, so its save cannot be found.");
        return;
    }
    Backups backups = copies();
    const BackupResult result = backups.make(CopyKind::Manual, copies_to_keep());
    m_pages.refresh();
    switch (result) {
    case BackupResult::Done:
        m_pages.notify("Your save was backed up.");
        break;
    case BackupResult::NoSave:
        m_pages.notify("There is no save yet.");
        break;
    case BackupResult::Unchanged:
        m_pages.notify("Your save has not changed since your last manual backup.");
        break;
    case BackupResult::Failed:
        m_pages.ask("Your save could not be backed up", backups.error(), {{"Close", {}}});
        break;
    }
}

void Launcher::restore(const std::string& name) {
    if (refuse_while_running())
        return;
    if (save_disc().empty()) {
        m_pages.notify("The game's files are missing, so its save cannot be found.");
        return;
    }
    Backups backups = copies();
    const bool restored = backups.restore(name, copies_to_keep()) == BackupResult::Done;
    m_pages.refresh();
    if (restored)
        m_pages.notify("The backup was restored.");
    else
        m_pages.ask("The backup could not be restored", "Your save has not changed. " + backups.error(),
                    {{"Close", {}}});
}

void Launcher::load_state(const SavedState& state) {
    play_from(state.file.string());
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

/** Starts the game, from the save state in the file state unless that is empty. */
void Launcher::play_from(const std::string& state) {
    if (!game_files().missing.empty()) {
        m_pages.refresh();
        if (!state.empty())
            m_pages.notify("The game's files are missing. See the Play page.");
        return;
    }
    if (refuse_while_running())
        return;
    if (back_up_session())
        start_game(state);
    else
        m_pages.ask("Your save could not be backed up",
                    "You can still play, but without a backup of your current save.",
                    {{"Play anyway", [this, state] { start_game(state); }}, {"Cancel", {}}});
}

/**
 * Starts the game with this kind of menu (ALCHEMILLA_MENU), from the save state in the file state unless that is empty;
 * a failure is kept as the end of the session.
 */
bool Launcher::start_session(std::string_view menu, const std::string& state) {
    take_request(m_request_file);
    Environment variables = m_settings.session_environment(menu);
    variables.emplace_back(kRequestVariable, m_request_file.string());
    if (!state.empty())
        variables.emplace_back(kStateVariable, state);
    m_end = {};
    return m_session.start(m_paths.runner, variables, m_end.message);
}

/** True while a game runs or another program has the save storage open. */
bool Launcher::storage_busy() {
    return is_running(m_paths.runner) || is_in_use(storage_folder());
}

/**
 * Takes over what the ended session left: the settings, the game's files, its save and the menu's request. A restore
 * copies the present save first and the restored save after it. Returns whether the game is to start again.
 */
bool Launcher::finish_session() {
    m_settings.reload();
    game_files();
    if (!m_end.window_size.empty()) {
        m_settings.remember_window(m_end.window_size);
        m_settings.save();
    }
    const Request request = take_request(m_request_file);
    const bool good_end = m_end.message.empty();
    if (request.kind == RequestKind::Restore) {
        Backups backups = copies();
        std::string reason;
        if (!good_end)
            reason = "The game did not close properly.";
        else if (storage_busy())
            reason = kStorageBusy;
        else if (backups.restore(request.copy, copies_to_keep()) != BackupResult::Done)
            reason = backups.error();
        else if (!back_up_session())
            m_problems.emplace_back("Your save could not be backed up", "The backup you chose was restored.");
        if (!reason.empty())
            m_problems.emplace_back("The backup could not be restored", "Your save has not changed. " + reason);
    } else {
        if (!back_up_session())
            m_problems.emplace_back("Your save could not be backed up",
                                    "The game has closed. To try again, use Back up now on the Saves page.");
        if (request.kind == RequestKind::Restart && good_end && storage_busy())
            m_problems.emplace_back("The game could not be restarted", kStorageBusy);
    }
    return request.kind != RequestKind::None && good_end && m_problems.empty();
}

bool Launcher::run_sessions() {
    const GameFiles& files = game_files();
    const bool can_start = files.missing.empty() || (files.only_disc_missing() && !save_disc().empty());
    if (!can_start || storage_busy())
        return false;
    if (!back_up_session()) {
        m_problems.emplace_back("Your save could not be backed up",
                                "You can still play, but without a backup of your current save.");
        return false;
    }
    do {
        if (!start_session("start"))
            return false;
        m_end = m_session.wait();
    } while (finish_session());
    return m_end.message.empty() && m_problems.empty();
}

/** Shows how the last session ended and what went wrong around it. */
void Launcher::show_problems() {
    m_pages.show_end(m_end, m_session.log().string());
    if (m_problems.empty())
        return;
    std::string text;
    for (const auto& [title, detail] : m_problems)
        text += (text.empty() ? "" : " ") + (m_problems.size() > 1 ? title + ". " + detail : detail);
    m_pages.ask(m_problems.front().first, text, {{"Close", {}}});
    m_problems.clear();
}

void Launcher::start_game(const std::string& state) {
    if (!start_session("1", state)) {
        show_problems();
        return;
    }
    m_importer.stop_sound();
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
    if (finish_session()) {
        start_game({});
        if (m_playing)
            return;
    } else if (m_end.message.empty() && m_problems.empty()) {
        m_quit = true;
        return;
    }
    SDL_ShowWindow(m_window);
    SDL_RaiseWindow(m_window);
    show_problems();
}

void Launcher::handle(const AuroraEvent& event) {
    if (event.type == AURORA_EXIT) {
        quit();
    } else if (event.type == AURORA_SDL_EVENT) {
        if (event.sdl.type == SDL_EVENT_QUIT)
            m_quit = true;
        else if (event.sdl.type == m_end_event)
            game_ended();
        else if (m_importer.event(event.sdl))
            return;
        else if (!m_playing && m_pages.event(event.sdl))
            m_pad.clear();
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
    config.appName = "Alchemilla";
    config.userPath = cache_text.c_str();
    config.cachePath = cache_text.c_str();
    const std::string pages = (m_paths.source / "launcher/ui/").string();
    config.resourcesPath = pages.c_str();
    config.allowCpuAdapter = true;
    config.enableRmlUi = true;
    config.windowPosX = -1;
    config.windowPosY = -1;
    config.windowWidth = 1120;
    config.windowHeight = 720;
    config.logCallback = on_log;
    config.logLevel = LOG_WARNING;
    const AuroraBackend chosen = graphics_choice(m_settings.value(*find_option("display.backend")).c_str());
    const std::optional<AuroraInfo> info = start_graphics(config, chosen == BACKEND_NULL ? BACKEND_AUTO : chosen);
    if (!info) {
        std::fprintf(stderr, "error: %s\n", kNoGraphics);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Alchemilla", kNoGraphics, nullptr);
        return 1;
    }
    m_window = info->window;
    Rml::Context* context = aurora::rmlui::get_context();
    if (!context) {
        std::fprintf(stderr, "error: the window could not be opened\n");
        return 1;
    }
    m_end_event = SDL_RegisterEvents(1);
    m_settings.offer("display.backend", detected_graphics());
    if (!m_pages.open(*context)) {
        std::fprintf(stderr, "error: the pages in %s could not be loaded\n", config.resourcesPath);
        return 1;
    }
    m_pages.use_font(read_disc_font(m_paths, game_files()), false);
    const bool problems = !m_problems.empty();
    show_problems();
    if (!problems && game_files().missing.empty())
        refuse_while_running();
    while (!m_quit || m_playing) {
        for (const AuroraEvent* event = aurora_update(); event && event->type != AURORA_NONE; event++)
            handle(*event);
        m_pages.press(m_pad.repeat(SDL_GetTicks()));
        m_pages.tick();
        if (aurora_begin_frame()) {
            aurora_end_frame();
            wait_for_event();
        } else if (!m_playing) {
            SDL_WaitEventTimeout(nullptr, kLongestWait / 10);
        }
    }
    return 0;
}

/** Takes the lock that keeps a second launcher from starting; returns why that failed, else an empty text. */
std::string take_lock(const std::filesystem::path& file) {
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0)
        return {};
    if (fd >= 0 && errno == EWOULDBLOCK)
        return "Alchemilla is already open.";
    return "The file " + file.string() + " cannot be used: " + std::strerror(errno) + ".";
}

/** Reports in the terminal and in a window why the launcher cannot start; returns the exit code. */
int refuse(const std::string& reason) {
    std::fprintf(stderr, "error: %s\n", reason.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Alchemilla", reason.c_str(), nullptr);
    return 1;
}

} // namespace

/**
 * --window opens the launcher's own window at once. An inherited save state is dropped: a game starts from one only
 * when the player chose it on the Saves page.
 */
int main(int argc, char** argv) {
    GamePaths paths = own_paths();
    bool window = false;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--window") == 0) {
            window = true;
        } else if (std::strcmp(argv[i], "--runner") == 0 && i + 1 < argc) {
            paths.runner = argv[++i];
        } else {
            std::fprintf(stderr, "usage: %s [--window] [--runner FILE]\n", argv[0]);
            return 2;
        }
    }
    unsetenv(kStateVariable);
    const std::filesystem::path cache = user_folder("XDG_CACHE_HOME", ".cache") / "launcher";
    std::error_code error;
    std::filesystem::create_directories(cache, error);
    if (!cache.is_absolute())
        return refuse("There is no home folder for Alchemilla's files.");
    if (error)
        return refuse("The folder " + cache.string() + " cannot be made: " + error.message() + ".");
    const std::string held = take_lock(cache / "lock");
    if (!held.empty())
        return refuse(held);
    int code = 0;
    {
        Launcher launcher(std::move(paths));
        window = window || !launcher.run_sessions();
        if (window)
            code = launcher.run(cache);
        window = launcher.has_window();
    }
    if (window)
        aurora_shutdown();
    return code;
}
