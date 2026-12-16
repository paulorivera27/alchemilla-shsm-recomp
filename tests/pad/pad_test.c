// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_script.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void test_parse(void) {
    PadScript s;
    check(pad_parse_script("600:800,606:0", &s) && s.count == 2, "two steps parse");
    check(s.steps[0].retrace == 600 && s.steps[0].buttons == 0x800, "first step values");
    check(s.steps[1].retrace == 606 && s.steps[1].buttons == 0, "second step values");
    check(pad_parse_script("0:ffffffff", &s) && s.count == 1 && s.steps[0].buttons == 0xFFFFFFFFu,
          "a full 32-bit mask");
    const char* bad[] = {"",        "600",           "600:",          ":800",   "600:800,", "600:800,600:0", "9:1,8:2",
                         "600:xyz", "600:800;606:0", "600:1ffffffff", "-1:800", "600 :800", "600:0x800",     "600:0X8"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        s.count = 99;
        check(!pad_parse_script(bad[i], &s) && s.count == 0, "a malformed script is refused and left empty");
    }
    char longer[PAD_STEPS_MAX * 8u + 16u] = "";
    for (u32 i = 0; i <= PAD_STEPS_MAX; i++) {
        char step[16];
        snprintf(step, sizeof(step), "%s%u:1", i ? "," : "", i);
        strcat(longer, step);
    }
    check(!pad_parse_script(longer, &s), "more steps than fit are refused");
}

static void test_sample(void) {
    PadScript s;
    check(pad_parse_script("10:800,20:c00,30:400,40:0", &s), "edge script parses");
    check(pad_script_buttons(&s, 9) == 0 && pad_script_buttons(&s, 10) == 0x800 &&
              pad_script_buttons(&s, 25) == 0xC00 && pad_script_buttons(&s, 1000) == 0,
          "held buttons follow the last step at or before the retrace");
}

int main(void) {
    test_parse();
    test_sample();
    if (g_failures) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("pad script test passed\n");
    return 0;
}
