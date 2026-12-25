// SPDX-License-Identifier: GPL-3.0-or-later
#include "picture.h"
#include "test_util.h"

#include <stdlib.h>

/** Returns whether the picture's shape for a console setting and a width value (NULL for unset) is width:height. */
static bool shape_is(bool wide, const char* value, int width, int height) {
    if (value)
        setenv("THAWMERE_PICTURE_WIDTH", value, 1);
    else
        unsetenv("THAWMERE_PICTURE_WIDTH");
    picture_init(wide);
    const PictureAspect a = picture_aspect();
    return a.height > 0 && a.width * height == a.height * width;
}

/** Returns the render scale for a THAWMERE_RES value (NULL for unset). */
static float scale_of(const char* value) {
    if (value)
        setenv("THAWMERE_RES", value, 1);
    else
        unsetenv("THAWMERE_RES");
    return picture_render_scale();
}

int main(void) {
    check(picture_aspect().width == 16 && picture_aspect().height == 9, "W1 16:9 before the choice");
    check(shape_is(true, NULL, 16, 9) && shape_is(false, NULL, 4, 3), "W2 unset fills the whole line");
    check(shape_is(true, "", 16, 9) && shape_is(true, "720", 16, 9), "W3 empty and 720 are the whole line");
    check(shape_is(true, "660", 44, 27) && shape_is(false, "660", 11, 9), "W4 a smaller number narrows the shape");
    check(picture_line_width() == 660, "W4b the chosen width is given back");
    check(shape_is(true, "640", 128, 81), "W5 the narrowest picture");
    const char* const bad_widths[] = {"639", "721", "-660", " 660", "660p", "wide", "99999999999999999999"};
    for (size_t i = 0; i < sizeof(bad_widths) / sizeof(bad_widths[0]); i++)
        check(shape_is(true, bad_widths[i], 16, 9), "W6 a width out of range or no number fills the whole line");

    check(scale_of(NULL) == 2.25f && scale_of("") == 2.25f, "R1 1080 lines by default");
    check(scale_of("auto") == 0.0f && scale_of("native") == 1.0f, "R2 auto and native");
    check(scale_of("1x") == 1.0f && scale_of("8x") == 8.0f, "R3 multiples of native");
    check(scale_of("480p") == 1.0f && scale_of("1080p") == 2.25f && scale_of("3840p") == 8.0f, "R4 line counts");
    const char* const bad_sizes[] = {"0x", "9x", "479p", "3841p", "1080", "12q", "x", "1080pp", "-1x", "AUTO"};
    for (size_t i = 0; i < sizeof(bad_sizes) / sizeof(bad_sizes[0]); i++)
        check(scale_of(bad_sizes[i]) == 2.25f, "R5 any other render size is the default");
    return test_finish("picture: all checks passed");
}
