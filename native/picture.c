// SPDX-License-Identifier: GPL-3.0-or-later
#include "picture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH_MIN 640ul
#define NATIVE_LINES 480ul
#define DEFAULT_LINES 1080ul
#define SCALE_MAX 8ul
#define LINES_MAX (NATIVE_LINES * SCALE_MAX)

static int g_line_width = PICTURE_LINE_SAMPLES;
static PictureAspect g_aspect = {16, 9};

/** Reads the digits text starts with and points *rest at what follows; false when it starts with no digit. */
static bool read_number(const char* text, unsigned long* value, const char** rest) {
    if (*text < '0' || *text > '9')
        return false;
    char* end = NULL;
    *value = strtoul(text, &end, 10);
    *rest = end;
    return true;
}

/** Reads ALCHEMILLA_PICTURE_WIDTH (see picture_init). */
static int width_from_env(void) {
    const char* text = getenv("ALCHEMILLA_PICTURE_WIDTH");
    if (!text || !*text)
        return PICTURE_LINE_SAMPLES;
    unsigned long value = 0;
    const char* rest = NULL;
    if (read_number(text, &value, &rest) && !*rest && value >= WIDTH_MIN && value <= PICTURE_LINE_SAMPLES)
        return (int)value;
    fprintf(stderr, "[gx] ALCHEMILLA_PICTURE_WIDTH \"%s\" is not a number from %lu to %d; using %d\n", text, WIDTH_MIN,
            PICTURE_LINE_SAMPLES, PICTURE_LINE_SAMPLES);
    return PICTURE_LINE_SAMPLES;
}

void picture_init(bool wide) {
    g_line_width = width_from_env();
    g_aspect.width = (wide ? 16 : 4) * g_line_width;
    g_aspect.height = (wide ? 9 : 3) * PICTURE_LINE_SAMPLES;
}

int picture_line_width(void) {
    return g_line_width;
}

PictureAspect picture_aspect(void) {
    return g_aspect;
}

float picture_render_scale(void) {
    return picture_scale_of(getenv("ALCHEMILLA_RES"));
}

float picture_scale_of(const char* text) {
    const float default_scale = (float)DEFAULT_LINES / (float)NATIVE_LINES;
    if (!text || !*text)
        return default_scale;
    if (strcmp(text, "auto") == 0)
        return 0.0f;
    if (strcmp(text, "native") == 0)
        return 1.0f;
    unsigned long value = 0;
    const char* rest = NULL;
    if (read_number(text, &value, &rest)) {
        if (strcmp(rest, "x") == 0 && value >= 1 && value <= SCALE_MAX)
            return (float)value;
        if (strcmp(rest, "p") == 0 && value >= NATIVE_LINES && value <= LINES_MAX)
            return (float)value / (float)NATIVE_LINES;
    }
    fprintf(stderr, "[gx] ALCHEMILLA_RES \"%s\" is not auto, native, 1x-8x or 480p-3840p; using 1080p\n", text);
    return default_scale;
}
