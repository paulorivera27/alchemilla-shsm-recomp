// SPDX-License-Identifier: GPL-3.0-or-later
#include "pages.hpp"

#include "app_paths.h"
#include "frost.hpp"
#include "paths.hpp"
#include "rml.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Input.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_misc.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace launcher {

namespace {

struct PageEntry {
    const char* title;
    const char* intro;
};

constexpr std::array<PageEntry, 7> kPages = {{
    {"Play", ""},
    {"Display", "The window and the shape of the picture."},
    {"Graphics", "The quality of the picture. A preset sets the first three options below; Original also resets the "
                 "other picture options, except gamma."},
    {"Audio", "Volume and speakers."},
    {"Controls", "Buttons, keys and motions. Changes apply immediately."},
    {"System", "Start-up and language."},
    {"Saves", "Save states and backups of your save."},
}};
constexpr std::size_t kPlayPage = 0;
constexpr std::size_t kDisplayPage = 1;
constexpr std::size_t kGraphicsPage = 2;
constexpr std::size_t kAudioPage = 3;
constexpr std::size_t kControlsPage = 4;
constexpr std::size_t kSystemPage = 5;
constexpr std::size_t kSavesPage = 6;
constexpr const char* kPresetKey = "preset";
constexpr const char* kTabs = "#tabs";
constexpr const char* kContent = "#content";
constexpr const char* kQuestion = "#question";

/** A size in the unit that suits it. */
std::string size_text(std::uintmax_t bytes) {
    char text[32];
    if (bytes < 1024u * 1024u)
        std::snprintf(text, sizeof(text), "%.0f KB", static_cast<double>(bytes) / 1024.0);
    else if (bytes < 1024u * 1024u * 1024u)
        std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    else
        std::snprintf(text, sizeof(text), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    return text;
}

/** The row of a slot with its state, nullptr for an empty one, and what can be done with it. */
std::string state_row(int slot, const SavedState* state, bool can_save) {
    const std::string number = std::to_string(slot);
    std::string text = "<div class=\"copy\"><div class=\"slot\">Slot " + number +
                       (state && state->previous ? ", previous" : "") + "</div><div class=\"soft when\">" +
                       (state ? safe(state->time) : "Empty") + "</div><div class=\"soft size\">" +
                       (state ? size_text(state->bytes) : "") + "</div><div class=\"name\"></div>";
    if (can_save)
        text += button("save-state", "Save", "small", number);
    if (state) {
        const std::string file = state->file.filename().string();
        text += button("load-state", "Load", "small", file) + button("delete-state", "Delete", "small", file);
    }
    return text + "</div>";
}

/** The line of buttons that item is in, or item itself when it has a line of its own. */
Rml::Element* line_of(Rml::Element* item) {
    Rml::Element* parent = item->GetParentNode();
    return parent && parent->IsClassSet("copy") ? parent : item;
}

/** The item at or above element, or nullptr. */
Rml::Element* item_of(Rml::Element* element) {
    while (element && !element->IsClassSet("item"))
        element = element->GetParentNode();
    return element;
}

/** The key the pages use for a key of the keyboard. */
PageKey key_of(Rml::Input::KeyIdentifier key) {
    switch (key) {
    case Rml::Input::KI_UP:
        return PageKey::Up;
    case Rml::Input::KI_DOWN:
        return PageKey::Down;
    case Rml::Input::KI_LEFT:
        return PageKey::Left;
    case Rml::Input::KI_RIGHT:
        return PageKey::Right;
    case Rml::Input::KI_RETURN:
    case Rml::Input::KI_NUMPADENTER:
    case Rml::Input::KI_SPACE:
        return PageKey::Accept;
    case Rml::Input::KI_ESCAPE:
        return PageKey::Back;
    case Rml::Input::KI_PRIOR:
        return PageKey::PreviousPage;
    case Rml::Input::KI_NEXT:
        return PageKey::NextPage;
    default:
        return PageKey::None;
    }
}

} // namespace

Pages::Pages(Settings& settings, PageHost& host)
    : m_settings(settings), m_host(host), m_controls(input_file(), *this) {}

Pages::~Pages() {
    if (!m_document)
        return;
    for (const char* event : {"click", "mouseover", "keydown"})
        m_document->RemoveEventListener(event, this);
    m_document->Close();
}

bool Pages::open(Rml::Context& context) {
    if (!Rml::LoadFontFace("fonts/NotoSans-Regular.ttf", true) || !Rml::LoadFontFace("fonts/NotoSans-Bold.ttf"))
        return false;
    Frost::add_tag();
    m_document = context.LoadDocument("launcher.rml");
    if (!m_document)
        return false;
    for (const char* event : {"click", "mouseover", "keydown"})
        m_document->AddEventListener(event, this);
    std::string tabs;
    for (std::size_t i = 0; i < kPages.size(); i++)
        tabs += "<div class=\"item tab\" action=\"page\" argument=\"" + std::to_string(i) + "\">" + kPages[i].title +
                "</div>";
    m_document->GetElementById("tabs")->SetInnerRML(tabs);
    if (m_host.in_game())
        enter_game();
    show();
    return true;
}

void Pages::enter_game() {
    m_document->SetClass("game", true);
    m_document->GetElementById("leave")->SetInnerRML("Quit the game");
    if (!m_shown)
        return;
    refresh();
    if (m_page == kPlayPage && m_answers.empty())
        focus(items(kContent).front());
}

bool Pages::freezing() const {
    const auto* frost = rmlui_dynamic_cast<Frost*>(m_document->GetElementById("frost"));
    return frost && frost->active();
}

bool Pages::use_font(std::vector<std::byte> font, bool freeze) {
    static std::vector<std::byte> s_font;
    if (font.empty() || !s_font.empty())
        return false;
    s_font = std::move(font);
    const Rml::Span<const Rml::byte> data(reinterpret_cast<const Rml::byte*>(s_font.data()), s_font.size());
    if (!Rml::LoadFontFace(data, "Disc", Rml::Style::FontStyle::Normal)) {
        s_font.clear();
        return false;
    }
    const auto change = [this] { m_document->SetClass("disc-font", true); };
    if (auto* frost = rmlui_dynamic_cast<Frost*>(m_document->GetElementById("frost")); freeze && frost)
        frost->start(change);
    else
        change();
    return true;
}

void Pages::show() {
    if (!m_answers.empty())
        answer(m_answers.size() - 1);
    m_shown = true;
    m_document->Show();
    open_page(kPlayPage);
    const Rml::ElementList content = items(kContent);
    focus(content.empty() ? items(kTabs).front() : content.front());
}

void Pages::hide() {
    m_shown = false;
    m_document->Hide();
}

Rml::ElementList Pages::items(const char* group) const {
    Rml::ElementList list;
    m_document->QuerySelectorAll(list, std::string(group) + " .item");
    return list;
}

Rml::Element* Pages::focused_item() const {
    return item_of(m_document->GetContext()->GetFocusElement());
}

bool Pages::in_group(const char* group) const {
    const Rml::ElementList list = items(group);
    return std::find(list.begin(), list.end(), focused_item()) != list.end();
}

void Pages::focus(Rml::Element* item) {
    if (!item)
        return;
    item->Focus(true);
    item->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
    show_help(item);
}

void Pages::show_help(Rml::Element* item) {
    std::string text;
    if (item && item->HasAttribute("option")) {
        const std::string key = item->GetAttribute<Rml::String>("option", "");
        if (const Option* option = find_option(key))
            text = option->help;
        else if (ControlsPage::owns(key))
            text = m_controls.help(key);
        else if (key == kPresetKey)
            text = "Original looks like the console, Standard is the default. High and Ultra need a faster graphics "
                   "card.";
    }
    m_document->GetElementById("help")->SetInnerRML(safe(text));
}

void Pages::notify(const std::string& text) {
    m_document->GetElementById("help")->SetInnerRML("<span class=\"news\">" + safe(text) + "</span>");
}

/** Shows a page from its beginning. */
void Pages::open_page(std::size_t index) {
    if (index == kControlsPage)
        m_controls.open();
    show_page(index);
}

void Pages::show_page(std::size_t index) {
    m_page = index;
    m_document->SetClass("front", m_host.waiting() && index == kPlayPage);
    const Rml::ElementList tabs = items(kTabs);
    for (std::size_t i = 0; i < tabs.size(); i++)
        tabs[i]->SetClass("open", i == index);
    m_document->GetElementById("title")->SetInnerRML(kPages[index].title);
    m_document->GetElementById("intro")->SetInnerRML(kPages[index].intro);
    Rml::Element* content = m_document->GetElementById("content");
    content->SetInnerRML(page_content(index));
    content->SetScrollTop(0.0f);
    update_values();
    update_import();
}

void Pages::refresh() {
    const Rml::ElementList before = items(kContent);
    const auto at = std::find(before.begin(), before.end(), focused_item());
    const std::size_t position = static_cast<std::size_t>(at - before.begin());
    const bool inside = at != before.end();
    show_page(m_page);
    if (!inside)
        return;
    const Rml::ElementList after = items(kContent);
    focus(after.empty() ? items(kTabs)[m_page] : after[std::min(position, after.size() - 1)]);
}

void Pages::refresh_states(const std::string& file) {
    const auto buttons_of_states = [this] {
        Rml::ElementList buttons = items(kContent);
        std::erase_if(buttons, [](Rml::Element* item) {
            return item->GetAttribute<Rml::String>("action", "") != "delete-state";
        });
        return buttons;
    };
    const Rml::ElementList before = buttons_of_states();
    const auto at = std::find_if(before.begin(), before.end(), [&file](Rml::Element* item) {
        return item->GetAttribute<Rml::String>("argument", "") == file;
    });
    const std::size_t position = static_cast<std::size_t>(at - before.begin());
    refresh();
    const Rml::ElementList after = buttons_of_states();
    focus(after.empty() ? items(kTabs)[m_page] : after[std::min(position, after.size() - 1)]);
}

void Pages::game_known() {
    if (m_page == kSavesPage)
        refresh();
}

std::string Pages::page_content(std::size_t index) {
    switch (index) {
    case kPlayPage:
        return play_page();
    case kDisplayPage:
        return options_page(Page::Display);
    case kGraphicsPage:
        return row(kPresetKey, "Preset", false) + "<div class=\"gap\"></div>" + options_page(Page::Graphics);
    case kAudioPage:
        return options_page(Page::Audio);
    case kControlsPage:
        return m_controls.content();
    case kSystemPage:
        return options_page(Page::System) + version_line();
    default:
        return saves_page();
    }
}

/** The version of a package; empty in a source tree. */
std::string Pages::version_line() const {
    std::string version;
    std::ifstream in(std::string(app_paths()->resources) + "/version");
    std::getline(in, version);
    return version.empty() ? version : "<p class=\"soft\">Alchemilla " + safe(version) + "</p>";
}

/** The page shown while something the game needs is missing. */
std::string Pages::missing_page(const GameFiles& files) {
    std::string text;
    if (m_import.step == ImportStep::Failed) {
        text = "<div class=\"card bad\"><h3>" + safe(m_import.message) + "</h3>";
        for (const std::string& line : m_import.log_lines)
            text += "<p class=\"log\">" + safe(line) + "</p>";
        text += "</div>";
    }
    text += "<div class=\"card\"><h3>The game cannot start yet</h3>";
    for (const Missing& missing : files.missing)
        text +=
            "<p class=\"missing\">" + safe(missing.what) + " <span class=\"soft\">" + safe(missing.how) + "</span></p>";
    text += "</div>";
    if (files.needs_disc) {
        const std::string image = m_host.found_image();
        if (!image.empty())
            text += button("import", "Use " + image.substr(image.rfind('/') + 1), "", image);
        text += button("select-disc", "Select disc image");
    }
    if (files.needs_preparing)
        text += button("prepare", "Prepare the game");
    return text + button("check", "Check again");
}

/** The page shown while the game's files are copied from the disc image and the game is prepared. */
std::string Pages::import_page() const {
    const std::string bar = "<div class=\"bar wide\"><div class=\"fill\" id=\"import-fill\"></div></div>"
                            "<p class=\"soft\" id=\"import-text\"></p>";
    std::string text = "<div class=\"card\"><h3>";
    if (m_import.step == ImportStep::Copying)
        text += "Copying the game's files</h3>" + bar;
    else if (m_import.step == ImportStep::Preparing)
        text += "Preparing the game for your computer</h3>" + bar +
                "<p class=\"soft\">This is done once and takes several minutes. Your computer is busy until then.</p>";
    else
        text += "Checking the disc image</h3><p class=\"soft\">The first time, a small tool that reads disc images is "
                "downloaded.</p>";
    return text + "</div>" + button("cancel-import", "Cancel");
}

void Pages::update_import() {
    Rml::Element* fill = m_document->GetElementById("import-fill");
    Rml::Element* text = m_document->GetElementById("import-text");
    if (!fill || !text)
        return;
    const double part =
        m_import.total == 0 ? 0.0 : static_cast<double>(m_import.copied) / static_cast<double>(m_import.total);
    fill->SetProperty("width", std::to_string(part * 100.0) + "%");
    if (m_import.total == 0)
        text->SetInnerRML("Starting");
    else if (m_import.step == ImportStep::Preparing)
        text->SetInnerRML(std::to_string(static_cast<int>(part * 100.0)) + "%");
    else
        text->SetInnerRML(size_text(m_import.copied) + " of " + size_text(m_import.total));
}

void Pages::show_import() {
    const bool was_running = m_import.running();
    const ImportStep before = m_import.step;
    m_import = m_host.import_state();
    if (m_quitting && !m_import.running())
        answer(m_answers.size() - 1);
    if (m_import.step != before) {
        if (m_page == kPlayPage) {
            const bool inside = in_group(kContent);
            refresh();
            if (inside && was_running && !m_import.running() && m_answers.empty())
                focus(items(kTabs)[m_page]);
        }
        if (m_import.step == ImportStep::Done)
            notify(m_host.game_files().missing.empty() ? "The game is ready." : "The game's files were copied.");
        else if (m_import.step == ImportStep::Cancelled)
            notify("Cancelled.");
    } else if (m_page == kPlayPage) {
        update_import();
    }
}

/** The options most worth seeing before a session, with their values. */
std::string Pages::summary() const {
    std::string text;
    for (const char* key : {"graphics.resolution", "display.mode", "audio.volume"}) {
        const Option& option = *find_option(key);
        text += "<div class=\"fact\"><div class=\"soft\">" + safe(std::string(option.label)) + "</div>" +
                safe(m_settings.label(option)) + "</div>";
    }
    return "<div class=\"facts\">" + text + "</div>";
}

std::string Pages::play_page() {
    if (m_host.in_game())
        return button("play", m_host.waiting() ? "Play" : "Resume", "primary") + summary();
    if (m_import.running())
        return import_page();
    const GameFiles& files = m_host.game_files();
    if (!files.missing.empty())
        return missing_page(files);
    std::string text = button("play", "Play", "primary") + summary();
    if (!m_end.message.empty()) {
        text += "<div class=\"card bad\"><h3>" + safe(m_end.message) + "</h3>";
        if (!m_end.log_lines.empty())
            text += "<p class=\"soft\">Last messages of the game:</p>";
        for (const std::string& line : m_end.log_lines)
            text += "<p class=\"log\">" + safe(line) + "</p>";
        text += "<p class=\"soft path\">Full log, for your own use: " + safe(m_log) + "</p></div>";
    }
    return text;
}

std::string Pages::options_page(Page page) {
    std::string text;
    for (const Option& option : options())
        if (option.page == page)
            text += row(std::string(option.key), std::string(option.label), option.choices.empty());
    if (page == Page::Graphics)
        text += button("open-textures", "Open the texture folder", "small");
    text += button("reset", "Back to the defaults", "small", std::to_string(static_cast<int>(page)));
    const bool restart_helps = std::any_of(options().begin(), options().end(), [this, page](const Option& option) {
        return option.page == page && needs_restart(option);
    });
    return restart_helps && m_host.can_restart() ? text + button("restart", "Restart the game", "small") : text;
}

/** The slots with their states: all of them in the game, where a state can be saved, else those that hold one. */
std::string Pages::states_section() {
    if (!m_host.states().known())
        return {};
    const bool can_save = m_host.in_game() && !m_host.waiting();
    const std::vector<SavedState> states = m_host.states().list();
    std::string text = "<div class=\"heading\">Save states</div>";
    if (states.empty() && !can_save)
        return text + "<p class=\"soft\">There are no save states yet. Press F5 in the game to make one.</p>";
    auto state = states.begin();
    for (int slot = 1; slot <= kStateSlots; slot++) {
        const bool used = state != states.end() && state->slot == slot && !state->previous;
        if (used)
            text += state_row(slot, &*state++, can_save);
        else if (can_save)
            text += state_row(slot, nullptr, true);
        if (state != states.end() && state->slot == slot)
            text += state_row(slot, &*state++, false);
    }
    return text;
}

std::string Pages::saves_page() {
    std::string text = states_section() + "<div class=\"heading\">Save backups</div>";
    for (const Option& option : options())
        if (option.page == Page::Saves)
            text += row(std::string(option.key), std::string(option.label), false);
    if (m_host.in_game() && !m_host.can_restart())
        return text + "<p class=\"soft path\">You can see the backups of your save in the launcher.</p>";
    if (!m_host.in_game_window())
        text += button("backup", "Back up now", "small");
    const std::vector<SaveCopy> copies = m_host.save_copies();
    if (copies.empty())
        text += "<p class=\"soft\">There are no backups yet.</p>";
    for (const SaveCopy& copy : copies)
        text += "<div class=\"copy\"><div class=\"name\">" + safe(copy.time) + "</div><div class=\"soft kind\">" +
                (copy.kind == CopyKind::Manual ? "manual" : "automatic") + "</div><div class=\"soft size\">" +
                size_text(copy.bytes) + "</div>" + button("restore", "Restore", "small", copy.name) + "</div>";
    const std::string folder = m_host.copies_folder();
    return text + "<p class=\"soft path\">" +
           (folder.empty() ? "There is no save folder, so there is nothing to back up." : "Folder: " + safe(folder)) +
           "</p>";
}

/** Whether a change of the option counts only from the next start of the running game. */
bool Pages::needs_restart(const Option& option) const {
    if (option.variable.empty() || applies_at_once(option))
        return false;
    return m_host.in_game() || (m_host.in_game_window() && needs_new_window(option));
}

/** The short line below the option's label. */
std::string Pages::option_note(const Option& option) const {
    if (Settings::is_locked(option))
        return "Set outside the launcher, so it cannot be changed here";
    if (needs_restart(option))
        return "Takes effect the next time the game starts";
    if (option.key == "graphics.grain" && m_host.blank_grain())
        return "The texture pack's film grain is blank, so the game's own is used";
    return std::string(option.note);
}

void Pages::update_values() {
    for (Rml::Element* item : items(kContent))
        if (item->HasAttribute("option"))
            update_value(item);
}

void Pages::update_value(Rml::Element* item) {
    const std::string key = item->GetAttribute<Rml::String>("option", "");
    if (ControlsPage::owns(key)) {
        m_controls.update(item, key);
        return;
    }
    std::string label;
    if (const Option* option = find_option(key)) {
        label = m_settings.label(*option);
        item->SetClass("locked", Settings::is_locked(*option));
        item->QuerySelector(".note")->SetInnerRML(safe(option_note(*option)));
        item->SetClass("first", !m_settings.has_step(*option, -1));
        item->SetClass("last", !m_settings.has_step(*option, 1));
        if (Rml::Element* fill = item->QuerySelector(".fill")) {
            fill->SetProperty("width", std::to_string(m_settings.position(*option) * 100.0) + "%");
        }
    } else {
        const Preset* preset = m_settings.current_preset();
        label = preset ? std::string(preset->label) : "Custom";
        item->SetClass("first", preset == &presets().front());
        item->SetClass("last", preset == &presets().back());
    }
    item->QuerySelector(".value")->SetInnerRML(safe(label));
}

void Pages::change(Rml::Element* item, int direction, bool wrap) {
    const std::string key = item->GetAttribute<Rml::String>("option", "");
    if (ControlsPage::owns(key)) {
        m_controls.change(key, direction, wrap);
        return;
    }
    bool changed = false;
    if (const Option* option = find_option(key)) {
        changed = m_settings.step(*option, direction);
        if (!changed && wrap && !option->choices.empty())
            changed = m_settings.choose(*option, option->choices.front().value);
    } else {
        const std::vector<Preset>& list = presets();
        const Preset* current = m_settings.current_preset();
        std::ptrdiff_t next = current ? current - list.data() + direction : 1;
        const std::ptrdiff_t count = static_cast<std::ptrdiff_t>(list.size());
        if (wrap && next >= count)
            next = 0;
        if (next >= 0 && next < count) {
            m_settings.apply(list[static_cast<std::size_t>(next)]);
            changed = true;
        }
    }
    show_help(item);
    if (!changed)
        return;
    m_host.settings_changed();
    update_values();
}

void Pages::activate(Rml::Element* item) {
    if (!m_answers.empty() && !item->Closest(kQuestion))
        return;
    if (item->HasAttribute("option")) {
        change(item, 1, true);
        return;
    }
    const std::string action = item->GetAttribute<Rml::String>("action", "");
    const std::string argument = item->GetAttribute<Rml::String>("argument", "");
    if (m_controls.activate(action, argument))
        return;
    if (action == "page") {
        open_page(static_cast<std::size_t>(std::atoi(argument.c_str())));
    } else if (action == "answer") {
        answer(static_cast<std::size_t>(std::atoi(argument.c_str())));
    } else if (action == "play") {
        m_host.play();
    } else if (action == "quit") {
        m_host.quit();
    } else if (action == "select-disc") {
        m_host.select_disc();
    } else if (action == "import") {
        m_host.import_disc(argument);
    } else if (action == "prepare") {
        m_host.prepare_game();
    } else if (action == "cancel-import") {
        m_host.cancel_import();
    } else if (action == "open-textures") {
        open_textures();
    } else if (action == "check") {
        refresh();
    } else if (action == "reset") {
        m_settings.reset(static_cast<Page>(std::atoi(argument.c_str())));
        m_host.settings_changed();
        update_values();
        notify("The options on this page are back to their defaults.");
    } else if (action == "restart") {
        ask("Restart the game?", "Everything since your last save in the game will be lost.",
            {{"Restart", [this] { m_host.restart(); }}, {"Cancel", {}}});
    } else if (action == "save-state") {
        ask_save(std::atoi(argument.c_str()));
    } else if (action == "load-state" || action == "delete-state") {
        for (const SavedState& state : m_host.states().list())
            if (state.file.filename() == argument) {
                if (action == "load-state")
                    ask_load(state);
                else
                    ask_delete(state);
                return;
            }
        refresh_states(argument);
        notify("This save state no longer exists.");
    } else if (action == "backup") {
        m_host.back_up();
    } else if (action == "restore") {
        ask_restore(argument);
    }
}

/** Shows the folder of the texture pack, made when it is missing, in the player's file manager. */
void Pages::open_textures() {
    const std::filesystem::path folder = textures_folder();
    if (folder.empty()) {
        notify("There is no home folder to keep textures in.");
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error)
        notify("The texture folder could not be created: " + folder.string());
    else if (SDL_OpenURL(file_link(folder).c_str()))
        notify("Opening " + folder.string());
    else
        notify("The texture folder could not be opened. You can find it here: " + folder.string());
}

/** Restores a copy of the save, after a question. */
void Pages::ask_restore(const std::string& name) {
    const std::vector<SaveCopy> copies = m_host.save_copies();
    const auto chosen =
        std::find_if(copies.begin(), copies.end(), [&name](const SaveCopy& copy) { return copy.name == name; });
    if (chosen == copies.end()) {
        refresh();
        notify("This backup no longer exists.");
        return;
    }
    ask("Restore this backup?",
        "Your save will be replaced with the backup from " + chosen->time + ". Your current save is backed up first." +
            (m_host.in_game() ? " The game restarts, and everything since your last save will be lost." : ""),
        {{"Restore", [this, name] { m_host.restore(name); }}, {"Cancel", {}}});
}

/** Saves a state to the slot, after a question when it holds one. */
void Pages::ask_save(int slot) {
    const std::vector<SavedState> states = m_host.states().list();
    const auto held = std::find_if(states.begin(), states.end(),
                                   [slot](const SavedState& state) { return state.slot == slot && !state.previous; });
    if (held == states.end()) {
        m_host.save_state(slot);
        return;
    }
    ask("Overwrite this save state?",
        "The save state from " + held->time +
            " is kept as the previous one, and any older one in this slot is replaced.",
        {{"Save", [this, slot] { m_host.save_state(slot); }}, {"Cancel", {}}});
}

/** Loads a state, after a question when that ends a game in progress. */
void Pages::ask_load(const SavedState& state) {
    if (!m_host.in_game() || m_host.waiting()) {
        m_host.load_state(state);
        return;
    }
    ask("Load this save state?",
        "The game continues from " + state.time + ". Everything since your last save or save state will be lost.",
        {{"Load", [this, state] { m_host.load_state(state); }}, {"Cancel", {}}});
}

/** Asks before a state is deleted. */
void Pages::ask_delete(const SavedState& state) {
    ask("Delete this save state?",
        "The save state from " + state.time + " in slot " + std::to_string(state.slot) +
            (state.previous ? " (previous)" : "") + " will be deleted for good.",
        {{"Delete",
          [this, state] {
              std::string reason;
              const bool removed = States::remove(state, reason);
              refresh_states(state.file.filename().string());
              notify(removed ? "The save state was deleted." : "The save state could not be deleted: " + reason + ".");
          }},
         {"Cancel", {}}});
}

void Pages::ask(const std::string& title, const std::string& text, std::vector<Answer> answers, bool first) {
    if (m_answers.empty())
        keep_focus();
    m_answers = std::move(answers);
    m_quitting = false;
    std::string content = "<h3>" + safe(title) + "</h3><p>" + safe(text) + "</p><div class=\"answers\">";
    for (std::size_t i = 0; i < m_answers.size(); i++)
        content += button("answer", m_answers[i].label, "small", std::to_string(i));
    m_document->GetElementById("question")->SetInnerRML(content + "</div>");
    m_document->GetElementById("shade")->SetClass("shown", true);
    focus(first ? items(kQuestion).front() : items(kQuestion).back());
}

bool Pages::ask_to_quit(std::function<void()> quit) {
    if (m_quitting)
        return false;
    m_controls.cancel();
    ask("Quit now?", "The game is not ready yet. If you quit, the step in progress starts again next time.",
        {{"Quit", std::move(quit)}, {"Cancel", {}}});
    m_quitting = true;
    return true;
}

/** Notes which item of the page has the focus, before something is shown over the page. */
void Pages::keep_focus() {
    const Rml::ElementList content = items(kContent);
    const auto at = std::find(content.begin(), content.end(), focused_item());
    m_before_question = at == content.end() ? -1 : at - content.begin();
}

/** Gives the focus back to the item noted by keep_focus(). */
void Pages::restore_focus() {
    const Rml::ElementList content = items(kContent);
    const bool in_content = m_before_question >= 0 && m_before_question < static_cast<std::ptrdiff_t>(content.size());
    focus(in_content ? content[static_cast<std::size_t>(m_before_question)] : items(kTabs)[m_page]);
}

void Pages::show_prompt(const std::string& title, const std::string& text) {
    if (!title.empty())
        keep_focus();
    const std::string content = "<h3>" + safe(title) + "</h3><p>" + safe(text) + "</p>";
    m_document->GetElementById("question")->SetInnerRML(title.empty() ? "" : content);
    m_document->GetElementById("shade")->SetClass("shown", !title.empty());
    if (title.empty())
        restore_focus();
}

void Pages::rebuild(bool new_view) {
    if (!new_view) {
        refresh();
        return;
    }
    show_page(m_page);
    const Rml::ElementList content = items(kContent);
    focus(content.empty() ? items(kTabs)[m_page] : content.front());
}

void Pages::controls_changed() {
    m_host.controls_changed();
}

bool Pages::event(const SDL_Event& event) {
    return m_controls.event(event);
}

void Pages::tick() {
    m_controls.tick();
}

void Pages::answer(std::size_t index) {
    if (index >= m_answers.size())
        return;
    const std::function<void()> action = std::move(m_answers[index].action);
    m_answers.clear();
    m_quitting = false;
    m_document->GetElementById("shade")->SetClass("shown", false);
    m_document->GetElementById("question")->SetInnerRML("");
    restore_focus();
    if (action)
        action();
}

void Pages::show_end(const SessionEnd& end, const std::string& log) {
    m_end = end;
    m_log = log;
    refresh();
}

void Pages::move(int direction) {
    const char* group = !m_answers.empty() ? kQuestion : in_group(kContent) ? kContent : "#side";
    const Rml::ElementList list = items(group);
    const auto at = std::find(list.begin(), list.end(), focused_item());
    if (list.empty())
        return;
    const std::ptrdiff_t next = at == list.end() ? 0 : at - list.begin() + direction;
    if (next < 0 || next >= static_cast<std::ptrdiff_t>(list.size()))
        return;
    Rml::Element* item = list[static_cast<std::size_t>(next)];
    focus(item);
    if (item->GetAttribute<Rml::String>("action", "") == "page")
        activate(item);
}

void Pages::move_line(int direction) {
    const Rml::ElementList list = items(kContent);
    const auto at = std::find(list.begin(), list.end(), focused_item());
    if (at == list.end()) {
        move(direction);
        return;
    }
    const auto on_line = [](Rml::Element* line) {
        return [line](Rml::Element* item) { return line_of(item) == line; };
    };
    const auto first = std::find_if(list.begin(), list.end(), on_line(line_of(*at)));
    const auto next = std::find_if_not(at, list.end(), on_line(line_of(*at)));
    if (direction > 0 && next != list.end())
        focus(*next);
    else if (direction < 0 && first != list.begin())
        focus(*std::find_if(list.begin(), list.end(), on_line(line_of(*(first - 1)))));
}

bool Pages::move_in_line(int direction) {
    const Rml::ElementList list = items(kContent);
    const auto at = std::find(list.begin(), list.end(), focused_item());
    if (at == list.end() || (direction < 0 ? at == list.begin() : at + 1 == list.end()))
        return false;
    Rml::Element* next = *(at + direction);
    if (line_of(next) != line_of(*at))
        return false;
    focus(next);
    return true;
}

void Pages::press(PageKey key) {
    if (m_controls.capturing())
        return;
    Rml::Element* item = focused_item();
    const bool asking = !m_answers.empty();
    const bool inside = !asking && in_group(kContent);
    const bool is_row = inside && item->HasAttribute("option");
    switch (key) {
    case PageKey::Up:
    case PageKey::Down: {
        const int direction = key == PageKey::Down ? 1 : -1;
        if (inside)
            move_line(direction);
        else
            move(direction);
        break;
    }
    case PageKey::Left:
        if (asking)
            move(-1);
        else if (is_row)
            change(item, -1, false);
        else if (inside && !move_in_line(-1))
            focus(items(kTabs)[m_page]);
        break;
    case PageKey::Right:
        if (asking) {
            move(1);
        } else if (is_row) {
            change(item, 1, false);
        } else if (inside) {
            move_in_line(1);
        } else {
            const Rml::ElementList content = items(kContent);
            if (!content.empty())
                focus(content.front());
        }
        break;
    case PageKey::Accept:
        if (!asking && item && item->GetAttribute<Rml::String>("action", "") == "page")
            press(PageKey::Right);
        else if (item)
            activate(item);
        break;
    case PageKey::Back:
        if (asking)
            answer(m_answers.size() - 1);
        else if (m_page == kControlsPage && m_controls.back())
            break;
        else if (m_host.in_game())
            m_host.leave();
        else if (inside)
            focus(items(kTabs)[m_page]);
        break;
    case PageKey::PreviousPage:
    case PageKey::NextPage: {
        if (asking)
            break;
        const std::size_t step = key == PageKey::NextPage ? 1 : kPages.size() - 1;
        open_page((m_page + step) % kPages.size());
        focus(items(kTabs)[m_page]);
        break;
    }
    case PageKey::None:
        break;
    }
}

void Pages::ProcessEvent(Rml::Event& event) {
    if (!m_shown || m_controls.capturing())
        return;
    Rml::Element* target = event.GetTargetElement();
    if (event.GetId() == Rml::EventId::Keydown) {
        const auto pressed = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter<int>("key_identifier", 0));
        const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
        const PageKey key = key_of(pressed);
        if (pressed == Rml::Input::KI_TAB) {
            event.StopPropagation();
            move(shift ? -1 : 1);
        } else if (key != PageKey::None) {
            event.StopPropagation();
            press(key);
        }
        return;
    }
    Rml::Element* item = item_of(target);
    if (!item || (!m_answers.empty() && !item->Closest(kQuestion)))
        return;
    if (event.GetId() == Rml::EventId::Mouseover) {
        if (item->HasAttribute("option"))
            show_help(item);
        return;
    }
    if (event.GetId() != Rml::EventId::Click)
        return;
    event.StopPropagation();
    focus(item);
    if (!item->HasAttribute("option"))
        activate(item);
    else if (target->IsClassSet("less"))
        change(item, -1, false);
    else if (target->IsClassSet("more"))
        change(item, 1, false);
}

} // namespace launcher
