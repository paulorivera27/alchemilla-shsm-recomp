// SPDX-License-Identifier: GPL-3.0-or-later
#include "camera.h"

#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>

static bool g_hooked;
static float g_scale = 1.0f;
static u64 g_views;

/** Filter on camera_set_view(mode, camera, width, ratio): the width is a tangent, so a zoom keeps its strength. */
static bool set_view(CPUState* cpu) {
    g_views++;
    if (g_scale != 1.0f)
        cpu->fpr[1] = (double)((float)cpu->fpr[1] * g_scale);
    return false;
}

void camera_hooks_init(const SymMap* map, const char* verified_path) {
    const char* name = "camera_set_view";
    const u32 address = sym_map_address_of(map, name);
    SymMap verified = {0};
    const bool known = verified_path && sym_map_load(&verified, verified_path) && address &&
                       sym_map_address_of(&verified, name) == address;
    sym_map_free(&verified);
    g_views = 0;
    g_hooked = known && !hooks_has_handler(address) && hooks_filter(map, name, set_view);
    if (!g_hooked)
        fprintf(stderr,
                "[camera] %s is not in the verified map or cannot be hooked; the field of view stays as it is\n", name);
}

void camera_set_view_scale(float scale) {
    g_scale = scale;
}

void camera_hooks_report(void) {
    if (g_hooked)
        printf("camera        : view set %" PRIu64 " times, field of view %.0f%%\n", g_views, (double)g_scale * 100.0);
}
