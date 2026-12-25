// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_menu.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>

#include <cstdio>

namespace {

constexpr const char* kPage = R"(<rml><head><style>
body { width: 100%; height: 100%; font-family: Noto Sans; color: #eef5f9; background-color: #0a0f13b0; }
div { display: block; text-align: center; }
#title { margin-top: 38vh; font-size: 40dp; }
#help { margin-top: 12dp; font-size: 18dp; color: #b4c3cd; }
</style></head><body>
<div id="title">Paused</div><div id="help">Escape or the Guide button: back to the game</div>
</body></rml>)";

Rml::ElementDocument* g_page;
bool g_wanted;

} // namespace

const char* game_menu_resources() {
    return THAWMERE_SOURCE_DIR "/launcher/ui/";
}

bool game_menu_load(Rml::Context* context) {
    if (!context || !Rml::LoadFontFace("fonts/NotoSans-Regular.ttf")) {
        std::fprintf(stderr, "[menu] the menu's fonts in %s could not be loaded; no menu\n", game_menu_resources());
        return false;
    }
    g_page = context->LoadDocumentFromMemory(kPage);
    if (!g_page)
        std::fprintf(stderr, "[menu] the menu could not be loaded\n");
    return g_page != nullptr;
}

bool game_menu_event(const SDL_Event& event) {
    if (!g_page)
        return false;
    bool pressed = false;
    if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
        if (event.key.scancode != SDL_SCANCODE_ESCAPE)
            return false;
        pressed = event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat;
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        if (event.gbutton.button != SDL_GAMEPAD_BUTTON_GUIDE)
            return false;
        pressed = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    } else {
        return false;
    }
    if (pressed)
        game_menu_set_open(!g_wanted);
    return true;
}

void game_menu_set_open(bool open) {
    if (!g_page || g_wanted == open)
        return;
    g_wanted = open;
    if (open)
        g_page->Show();
    else
        g_page->Hide();
}

bool game_menu_open() {
    return g_wanted;
}
