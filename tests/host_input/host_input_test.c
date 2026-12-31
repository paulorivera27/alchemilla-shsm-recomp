// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_input.h"
#include "pad_script.h"
#include "test_util.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DT 0.01f
#define EPS 1e-5f
#define TIGHT 1e-6f
#define DEG(d) ((float)(d) * 3.14159265358979323846f / 180.0f)
#define HALF_PI DEG(90)
#define PAD_ID 7u
#define PAD_ID2 9u
#define FILE_MAX 16384u
#define HOLD_OFF "[profile keyboard]\nroll_hold = off\n[profile gamepad]\nroll_hold = off\n"

void* __real_malloc(size_t size);
void* __real_calloc(size_t n, size_t size);
static bool g_fail_malloc;
static bool g_fail_calloc;

/** The linker's replacement of malloc: fails while g_fail_malloc is set. */
void* __wrap_malloc(size_t size) {
    return g_fail_malloc ? NULL : __real_malloc(size);
}

/** The linker's replacement of calloc: fails while g_fail_calloc is set. */
void* __wrap_calloc(size_t n, size_t size) {
    return g_fail_calloc ? NULL : __real_calloc(n, size);
}

/** Returns true when a and b are within EPS. */
static bool near(float a, float b) {
    return fabsf(a - b) <= EPS;
}

/** Returns true when a and b are within TIGHT. */
static bool near_tight(float a, float b) {
    return fabsf(a - b) <= TIGHT;
}

/** Returns the push waveform for sample i of n at peak 1. */
static double wave(uint32_t i, uint32_t n) {
    const double pi = 3.14159265358979323846;
    const uint32_t h = n / 2u;
    return n == 1u ? 1.0 : i < h ? sin(pi * (i + 0.5) / h) : -0.5 * sin(pi * (i - h + 0.5) / (n - h));
}

/** Returns true when s is the controller at rest with buttons held: pointer off, acc (0, -1, 0), distance 1. */
static bool is_rest(const KpadHostSample* s, uint16_t buttons) {
    KpadHostSample r;
    memset(&r, 0, sizeof(r));
    r.acc[1] = -1.0f;
    r.ext_acc[1] = -1.0f;
    r.dist = 1.0f;
    return s->buttons == buttons && s->error == 0 && !s->pointer && !s->direct && s->pos[0] == 0 && s->pos[1] == 0 &&
           s->roll == 0 && s->dist == r.dist && memcmp(s->acc, r.acc, sizeof(r.acc)) == 0 &&
           memcmp(s->ext_acc, r.ext_acc, sizeof(r.ext_acc)) == 0 && s->stick[0] == 0 && s->stick[1] == 0 &&
           s->classic_buttons == 0 && s->classic_left[0] == 0 && s->classic_left[1] == 0 && s->classic_right[0] == 0 &&
           s->classic_right[1] == 0 && s->classic_trigger[0] == 0 && s->classic_trigger[1] == 0;
}

/** Every plain script parses as pad_parse_script parses it and holds the same buttons per retrace. */
static void test_script_compat(void) {
    const char* scripts[] = {"4500:c00,4510:0",
                             "10:800,20:c00,30:400,40:0",
                             "600:800,606:0",
                             "100000:0",
                             "0:ffff",
                             "1:1,2:2,3:4,4:8,5:0",
                             "zz",
                             "",
                             "10:1,5:2",
                             "10:0x1",
                             "10:1,",
                             "10:1g",
                             ":1",
                             "10:100000000"};
    for (size_t i = 0; i < sizeof(scripts) / sizeof(scripts[0]); i++) {
        PadScript old;
        HostScript now;
        const bool a = pad_parse_script(scripts[i], &old);
        const bool b = host_script_parse(scripts[i], &now);
        check(a == b, "a script is valid exactly when the old parser takes it");
        bool same = true;
        for (uint64_t r = 0; r < 5000u && a && b; r++)
            same = same && pad_script_buttons(&old, r) == pad_script_buttons(&now.pad, r);
        same = same && pad_script_buttons(&old, 100000u) == pad_script_buttons(&now.pad, 100000u);
        check(same, "the same held buttons at every retrace");
        check(now.item_count == 0, "a plain script has no optional items");
    }
    HostScript mixed;
    PadScript plain;
    check(host_script_parse("4500:c00,4505:ptr=0.1/-0.2,4510:0", &mixed), "a script with an item parses");
    check(pad_parse_script("4500:c00,4510:0", &plain), "its button steps parse alone");
    bool same = mixed.pad.count == plain.count;
    for (uint64_t r = 0; r < 5000u; r++)
        same = same && pad_script_buttons(&mixed.pad, r) == pad_script_buttons(&plain, r);
    check(same, "the optional items leave the held buttons as the button steps alone give them");

    HostInput in;
    host_input_init(&in, NULL);
    check(host_input_set_script(&in, "4500:c00,4510:0"), "the script is set");
    KpadHostSample s;
    host_input_script_sample(&in, 4505, 0x0C00, &s);
    check(is_rest(&s, 0x0C00), "a plain script's sample is the controller at rest with its buttons");
    check(in.ch[0].samples == 1 && in.ch[0].pointer_samples == 0 && in.ch[0].gestures_fired == 0,
          "a plain script's sample is counted for its channel");
    check(!host_input_set_script(&in, "zz") && !in.script_valid, "an invalid script is refused");
}

/** A script with the most steps and items that fit parses and keeps them all; one more of either is refused. */
static void test_script_limits(void) {
    char text[HOST_SCRIPT_TEXT_MAX];
    HostScript script;
    for (uint32_t extra = 0; extra < 3; extra++) {
        const uint32_t steps = PAD_STEPS_MAX + (extra == 1);
        const uint32_t items = HOST_SCRIPT_ITEMS_MAX + (extra == 2);
        size_t length = 0;
        for (uint32_t i = 0; i < steps; i++)
            length += (size_t)snprintf(text + length, sizeof(text) - length, "%s%u0:%s", length ? "," : "", i + 1u,
                                       i & 1u ? "0" : "800");
        for (uint32_t i = 0; i < items; i++)
            length += (size_t)snprintf(text + length, sizeof(text) - length, ",%u5:ptr=0.5/-0.5", i + 1u);
        check(length < sizeof(text), "the test script fits the text limit");
        const bool parsed = host_script_parse(text, &script);
        if (extra == 0)
            check(parsed && script.pad.count == PAD_STEPS_MAX && script.item_count == HOST_SCRIPT_ITEMS_MAX,
                  "a script at the step and item limits parses whole");
        else
            check(!parsed && script.pad.count == 0 && script.item_count == 0,
                  "a script over a limit is refused and left empty");
    }
}

/** A script with items is refused from HOST_SCRIPT_TEXT_MAX characters on and accepted one character below. */
static void test_script_text_limit(void) {
    static const char tail[] = "800,15:ptr=0.5/-0.5";
    char text[HOST_SCRIPT_TEXT_MAX + 8u];
    HostScript script;
    for (uint32_t length = HOST_SCRIPT_TEXT_MAX - 1u; length <= HOST_SCRIPT_TEXT_MAX; length++) {
        const size_t zeros = length - 3u - (sizeof(tail) - 1u);
        memcpy(text, "10:", 3);
        memset(text + 3, '0', zeros);
        memcpy(text + 3 + zeros, tail, sizeof(tail));
        check(strlen(text) == length, "the test text has the intended length");
        check(host_script_parse(text, &script) == (length < HOST_SCRIPT_TEXT_MAX),
              "a script with items is accepted below the text limit and refused at it");
    }
}

/** The optional items: pointer, roll, sticks, triggers, Classic buttons, extension, gestures; invalid items. */
static void test_script_items(void) {
    HostInput in;
    host_input_init(&in, NULL);
    host_input_advance(&in, DT);
    check(host_input_set_script(&in, "10:800,20:ptr=0.25/-0.5,30:roll=0.5,40:stick=1/-0.5,50:ext=classic,"
                                     "50:cbtn=8,50:lstick=0.5/0.5,50:rstick=-1/0,50:trig=0.25/1,60:ptr=off,"
                                     "70:ext=none,80:gesture=push,200:release=push"),
          "a script with every item parses");
    check(in.script.item_count == 12, "12 items");
    KpadHostSample s;
    host_input_script_sample(&in, 15, 0x800, &s);
    check(is_rest(&s, 0x800), "before the first item the controller is at rest");
    host_input_script_sample(&in, 25, 0x800, &s);
    check(s.pointer && s.pos[0] == 0.25f && s.pos[1] == -0.5f, "ptr puts the pointer on at its position");
    host_input_script_sample(&in, 35, 0, &s);
    check(near(s.roll, 0.5f) && near(s.acc[0], sinf(0.5f)) && near(s.acc[1], -cosf(0.5f)) && s.acc[2] == 0,
          "roll turns the roll angle and the resting gravity together");
    host_input_script_sample(&in, 45, 0, &s);
    check(s.stick[0] == 1.0f && s.stick[1] == -0.5f, "stick sets the Nunchuk stick");
    host_input_script_sample(&in, 55, 0, &s);
    check(s.classic_buttons == 8 && s.classic_left[0] == 0.5f && s.classic_right[0] == -1.0f &&
              s.classic_trigger[0] == 0.25f && s.classic_trigger[1] == 1.0f,
          "cbtn, lstick, rstick and trig set the Classic Controller state");
    check(host_script_device(&in.script, 45, 1) == 1 && host_script_device(&in.script, 55, 1) == 2 &&
              host_script_device(&in.script, 75, 1) == 0,
          "ext changes the device type from its retrace on");
    host_input_script_sample(&in, 65, 0, &s);
    check(!s.pointer, "ptr=off puts the pointer off");
    float peak = 0;
    for (uint64_t r = 80; r < 80u + 40u; r++) {
        host_input_script_sample(&in, r, 0, &s);
        peak = fmaxf(peak, s.acc[2]);
    }
    const double crest = in.config.gestures[HOST_GESTURE_PUSH].peak * wave(4, 20);
    check(near(peak, (float)crest) && near(s.acc[2], 0),
          "gesture=push fires the push waveform once and returns to rest");
    check(in.ch[0].gestures_fired == 1, "one gesture fired");
    const char* bad[] = {"10:ptr=3/0",
                         "10:roll=4",
                         "10:stick=0.5",
                         "10:ext=wheel",
                         "10:gesture=wave",
                         "20:ptr=off,10:roll=0",
                         "10:what=1",
                         "x:ptr=off",
                         "10:cbtn=10000",
                         "10:trig=-1/0",
                         "10:ptr=nan/0",
                         "10:1,ptr=off",
                         "10:800,5:800,20:ptr=off"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        check(!host_input_set_script(&in, bad[i]), "an invalid optional item makes the script invalid");
}

/** Reads the whole of f into buffer and returns it. */
static const char* slurp(FILE* f, char* buffer, size_t size) {
    rewind(f);
    const size_t n = fread(buffer, 1, size - 1u, f);
    buffer[n] = 0;
    return buffer;
}

/** Returns whether the binding key of profile p reads exactly expected ("" for none). */
static bool binds(const HostConfig* c, int p, const char* key, const char* expected) {
    char text[512];
    host_binding_text(&c->profiles[p], key, text, sizeof(text));
    return strcmp(text, expected) == 0;
}

/** Returns how often needle stands in text. */
static uint32_t count_of(const char* text, const char* needle) {
    uint32_t n = 0;
    for (const char* p = strstr(text, needle); p; p = strstr(p + 1, needle))
        n++;
    return n;
}

/** Returns whether two configurations hold the same profiles, bindings, gesture settings and active names. */
static bool same_config(const HostConfig* a, const HostConfig* b) {
    static const char* const keys[] = {"a",
                                       "b",
                                       "one",
                                       "two",
                                       "plus",
                                       "minus",
                                       "home",
                                       "up",
                                       "down",
                                       "left",
                                       "right",
                                       "z",
                                       "c",
                                       "stick",
                                       "stick.up",
                                       "gesture.push",
                                       "gesture.shake",
                                       "gesture.shove",
                                       "gesture.flick",
                                       "roll.left",
                                       "roll.center",
                                       "pitch",
                                       "pitch.up",
                                       "pitch.down",
                                       "tilt",
                                       "pointer.recenter",
                                       "layer",
                                       "layer.gesture.push",
                                       "layer.gesture.pull",
                                       "layer.gesture.left",
                                       "layer.gesture.right",
                                       "layer.gesture.down",
                                       "layer.gesture.grab",
                                       "layer.gesture.repeat",
                                       "layer.gesture.twist",
                                       "layer.roll",
                                       "layer.pitch",
                                       "layer.roll.center"};
    if (a->profile_count != b->profile_count)
        return false;
    for (uint32_t i = 0; i < a->profile_count; i++) {
        const HostProfile* p = &a->profiles[i];
        const HostProfile* q = &b->profiles[i];
        if (strcmp(p->name, q->name) || p->device != q->device || p->channel != q->channel || p->pad != q->pad ||
            p->extension != q->extension || p->pointer != q->pointer || p->direct != q->direct ||
            p->rumble != q->rumble || p->pointer_speed != q->pointer_speed || p->roll_max_deg != q->roll_max_deg ||
            p->roll_hold != q->roll_hold || p->bind_count != q->bind_count)
            return false;
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            char x[512], y[512];
            host_binding_text(p, keys[k], x, sizeof(x));
            host_binding_text(q, keys[k], y, sizeof(y));
            if (strcmp(x, y))
                return false;
        }
    }
    return memcmp(a->gestures, b->gestures, sizeof(a->gestures)) == 0 &&
           memcmp(a->active, b->active, sizeof(a->active)) == 0;
}

/** The rules of the bindings file. */
static void test_bindings(void) {
    HostConfig c;
    FILE* report = tmpfile();
    check(report != NULL, "a report file");
    char text[4096];
    const uint32_t one = host_config_parse(&c, "[profile keyboard]\na = mouse:left\nb = pad:nosuch\n", report);
    check(one == 1, "one bad line is one problem");
    check(strstr(slurp(report, text, sizeof(text)), "line 3") != NULL, "the report names the line");
    check(binds(&c, 0, "b", "mouse:right, key:Left Shift"),
          "an invalid line with no earlier valid line leaves the default");
    check(binds(&c, 0, "a", "mouse:left"), "a valid line replaces the target's bindings");

    HostConfig d;
    host_config_defaults(&d);
    check(d.profiles[0].extension == KPAD_DEV_NUNCHUK && d.profiles[1].extension == KPAD_DEV_NUNCHUK &&
              d.profiles[0].pointer == HOST_POINTER_MOUSE && d.profiles[1].pointer == HOST_POINTER_RSTICK &&
              d.profiles[1].rumble,
          "default profiles: both with a Nunchuk, mouse and right stick pointers, rumble on");
    check(binds(&d, 1, "a", "pad:south") && binds(&d, 1, "b", "pad:rtrigger") && binds(&d, 1, "z", "pad:ltrigger") &&
              binds(&d, 1, "c", "pad:lshoulder") && binds(&d, 1, "layer", "pad:rshoulder") &&
              binds(&d, 1, "layer.gesture.pull", "pad:south") && binds(&d, 1, "layer.roll", "pad:rightx") &&
              binds(&d, 1, "layer.pitch", "pad:righty") && binds(&d, 0, "tilt", "key:Left Ctrl") &&
              binds(&d, 0, "pitch.up", "") && binds(&d, 0, "pitch.down", "") && binds(&d, 1, "tilt", "") &&
              binds(&d, 1, "layer.pitch.up", "") && binds(&d, 1, "layer.pitch.down", "") && binds(&d, 0, "layer", ""),
          "the default gamepad layout with its gesture layer; the keyboard has none");

    const char* lines = "[profile pad2]\ndevice = gamepad\nchannel = 2\ngamepad = 2\nextension = nunchuk\n"
                        "channel = 9\npointer = sideways\npointer_speed = 50\nfilter = smooth\nwhat = 1\n"
                        "[gestures]\npush.peak = 99\nshake.hz = 6.5\ntwist.samples = 0\n"
                        "[active]\n1 = pad2\n2 = pad2\n5 = keyboard\n[nosuch]\nx = 1\nlonely\n";
    const uint32_t problems = host_config_parse(&c, lines, NULL);
    const int pad2 = 2;
    check(problems == 10, "every invalid line outside a refused section is reported once");
    check(c.profile_count == 3 && c.profiles[pad2].channel == 1 && c.profiles[pad2].pad == 1 &&
              c.profiles[pad2].extension == KPAD_DEV_NUNCHUK,
          "a new profile takes its valid settings");
    check(c.profiles[pad2].pointer == HOST_POINTER_RSTICK && near(c.profiles[pad2].pointer_speed, 1.0f) &&
              !c.profiles[pad2].direct,
          "invalid settings with no earlier valid line leave the scheme's defaults (right stick pointer)");
    check(near(c.gestures[HOST_GESTURE_PUSH].peak, 2.0f) && near(c.gestures[HOST_GESTURE_SHAKE].hz, 6.5f) &&
              c.gestures[HOST_GESTURE_TWIST].samples == 30u,
          "gesture settings: valid ones taken, invalid ones at their defaults");
    check(c.active[0] == -1 && c.active[1] == pad2, "an active line naming a profile of another channel is refused");

    check(host_config_parse(&c,
                            "[profile gamepad]\nlayer = pad:lshoulder\nlayer.gesture.push = pad:south, pad:east\n"
                            "layer.gesture.pull = none\nlayer.a = pad:west\n",
                            NULL) == 0,
          "the layer input and layered bindings can be set");
    check(binds(&c, 1, "layer", "pad:lshoulder") && binds(&c, 1, "layer.gesture.push", "pad:south, pad:east") &&
              binds(&c, 1, "layer.gesture.pull", "") && binds(&c, 1, "layer.a", "pad:west") &&
              binds(&c, 1, "a", "pad:south") && binds(&c, 1, "layer.gesture.left", "pad:west"),
          "a layered line replaces the layered default of its target only");
    check(host_config_parse(&c, "[profile gamepad]\nlayer = none\n", NULL) == 0 && binds(&c, 1, "layer", ""),
          "the layer input can be removed");
    check(host_config_parse(&c,
                            "[profile gamepad]\nlayer = pad:left\nlayer = pad:south, pad:east\n"
                            "layer.stick = pad:south\nlayer.nosuch = pad:south\n",
                            NULL) == 4 &&
              binds(&c, 1, "layer", "pad:rshoulder"),
          "a stick or two inputs as the layer input, or a bad layered line, are refused");
    check(host_config_parse(&c, "[profile gamepad]\nrumble = off\n", NULL) == 0 && !c.profiles[1].rumble,
          "rumble can be turned off");
    check(host_config_parse(&c, "[profile gamepad]\nrumble = maybe\n[profile keyboard]\nrumble = off\n", NULL) == 2 &&
              c.profiles[1].rumble,
          "an invalid rumble value, and rumble on a keyboard profile, are refused");
    fclose(report);
}

/** Parses text into c, keeps the report in out and returns the number of problems, UINT32_MAX without a report file. */
static uint32_t parse_reported(HostConfig* c, const char* text, char* out, size_t size) {
    FILE* report = tmpfile();
    if (!report) {
        test_fail("a report file");
        host_config_defaults(c);
        out[0] = 0;
        return UINT32_MAX;
    }
    const uint32_t problems = host_config_parse(c, text, report);
    slurp(report, out, size);
    fclose(report);
    return problems;
}

/** Returns whether reported holds exactly n lines, each of an ignored line, one of them naming line number. */
static bool ignored_lines(const char* reported, uint32_t n, uint32_t number) {
    char name[32];
    snprintf(name, sizeof(name), "bindings line %u: ", number);
    return count_of(reported, "\n") == n && count_of(reported, "; line ignored\n") == n &&
           count_of(reported, name) == 1 && !strstr(reported, "default");
}

/** Returns whether two profiles hold the same bindings in the same order. */
static bool same_binds(const HostProfile* a, const HostProfile* b) {
    return a->bind_count == b->bind_count && memcmp(a->binds, b->binds, a->bind_count * sizeof(a->binds[0])) == 0;
}

/** An invalid line after a valid one of the same setting, binding, gesture or channel changes nothing. */
static void test_invalid_after_valid(void) {
    static const struct {
        const char* section;
        const char* valid;
        const char* invalid;
        const char* what;
    } cases[] = {
        {"profile gamepad", "pointer_speed = 3", "pointer_speed = 50", "the pointer speed keeps its earlier value"},
        {"profile gamepad", "roll_max = 120", "roll_max = 0", "the roll maximum keeps its earlier value"},
        {"profile gamepad", "roll_hold = off", "roll_hold = maybe", "roll hold keeps its earlier value"},
        {"profile gamepad", "layer.roll.center = pad:west", "layer.roll.center = pad:left", "roll.center is kept"},
        {"profile gamepad", "a = pad:west", "a = pad:nosuch", "a button binding keeps its earlier inputs"},
        {"profile gamepad", "a = pad:west, pad:north", "a = pad:south, pad:nosuch, pad:east",
         "one unknown input among valid ones makes the whole line invalid"},
        {"profile gamepad", "layer.a = pad:west", "layer.a = pad:south, pad:left", "a layered binding is kept"},
        {"profile gamepad", "layer = pad:lshoulder", "layer = pad:south, pad:east", "the layer input is kept"},
        {"profile gamepad", "device = keyboard", "device = wheel", "the device kind is kept"},
        {"profile gamepad", "channel = 3", "channel = 5", "the channel is kept"},
        {"profile gamepad", "gamepad = 2", "gamepad = 0", "the gamepad slot is kept"},
        {"profile gamepad", "extension = none", "extension = wheel", "the extension is kept"},
        {"profile gamepad", "pointer = lstick", "pointer = up", "the pointer source is kept"},
        {"profile gamepad", "filter = direct", "filter = smooth", "the filter is kept"},
        {"profile gamepad", "rumble = off", "rumble = maybe", "the rumble setting is kept"},
        {"gestures", "push.peak = 3", "push.peak = 99", "a gesture's peak is kept"},
        {"gestures", "push.samples = 40", "push.samples = 0", "a gesture's duration is kept"},
        {"gestures", "push.hz = 7", "push.hz = 99", "a gesture's frequency is kept"},
        {"active", "1 = gamepad", "1 = nosuch", "an unknown active profile keeps the earlier one"},
    };
    HostConfig valid, both, alone, defaults;
    char text[256], reported[512];
    host_config_defaults(&defaults);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(text, sizeof(text), "[%s]\n%s\n", cases[i].section, cases[i].valid);
        check(host_config_parse(&valid, text, NULL) == 0 && !same_config(&valid, &defaults), cases[i].what);
        snprintf(text, sizeof(text), "[%s]\n%s\n%s\n", cases[i].section, cases[i].valid, cases[i].invalid);
        check(parse_reported(&both, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
                  same_config(&both, &valid),
              cases[i].what);
        snprintf(text, sizeof(text), "[%s]\n%s\n", cases[i].section, cases[i].invalid);
        check(parse_reported(&alone, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 2) &&
                  same_config(&alone, &defaults),
              "an invalid line with no earlier valid line gives the default");
    }

    check(host_config_parse(&both,
                            "[profile gamepad]\na = pad:west\na = pad:north\npointer_speed = 2\n"
                            "pointer_speed = 4\n",
                            NULL) == 0 &&
              binds(&both, 1, "a", "pad:north") && both.profiles[1].pointer_speed == 4.0f,
          "of several valid lines for one target the last counts");
    check(parse_reported(&both, "[profile gamepad]\nchannel = 2\n[active]\n1 = keyboard\n1 = gamepad\n", reported,
                         sizeof(reported)) == 1 &&
              ignored_lines(reported, 1, 5) && both.active[0] == 0,
          "an active line naming an unbound profile keeps the earlier active profile");
    check(parse_reported(&both,
                         "[active]\n1 = gamepad\n[gestures]\npush.hz = 7\n[active]\n1 = nosuch\n[gestures]\n"
                         "push.hz = 99\n",
                         reported, sizeof(reported)) == 2 &&
              ignored_lines(reported, 2, 6) && both.active[0] == 1 && both.gestures[HOST_GESTURE_PUSH].hz == 7.0f,
          "a [gestures] or [active] section that appears twice counts as one");
}

/** An empty item makes a binding line invalid, and a number that is not decimal makes its line invalid. */
static void test_items_and_numbers(void) {
    static const char* const lists[] = {"",           ",",     "key:K,", ", key:K", "key:K,,key:L", "key:K, ,key:L",
                                        "key:K,\t,x", "none,", ",none"};
    static const char* const numbers[] = {"0x2", "0X2", "0x1.8p1", "inf", "-inf", "infinity", "nan", "NAN", "nan(1)"};
    static const char* const settings[][2] = {{"[profile keyboard]\npointer_speed = 3\npointer_speed", "speed"},
                                              {"[profile keyboard]\nroll_max = 120\nroll_max", "roll"},
                                              {"[profile keyboard]\nchannel = 3\nchannel", "channel"},
                                              {"[profile gamepad]\ngamepad = 3\ngamepad", "gamepad"},
                                              {"[gestures]\npush.peak = 3\npush.peak", "peak"},
                                              {"[gestures]\npush.samples = 40\npush.samples", "samples"},
                                              {"[gestures]\npush.hz = 7\npush.hz", "hz"}};
    HostConfig c, valid;
    char text[256], reported[512], what[128];
    for (size_t i = 0; i < sizeof(lists) / sizeof(lists[0]); i++) {
        snprintf(text, sizeof(text), "[profile keyboard]\na = key:J\na = %s\n", lists[i]);
        snprintf(what, sizeof(what), "an empty item makes the binding line invalid: '%s'", lists[i]);
        check(parse_reported(&c, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
                  binds(&c, 0, "a", "key:J"),
              what);
    }
    check(host_config_parse(&c, "[profile keyboard]\na = key:K,key:L ,\tkey:M\n", NULL) == 0 &&
              binds(&c, 0, "a", "key:K, key:L, key:M"),
          "blanks around the items of a binding line do not matter");
    for (size_t s = 0; s < sizeof(settings) / sizeof(settings[0]); s++) {
        snprintf(text, sizeof(text), "%s = 1\n", settings[s][0]);
        check(host_config_parse(&c, text, NULL) == 0, "a decimal number is taken");
        snprintf(text, sizeof(text), "%.*s\n", (int)(strrchr(settings[s][0], '\n') - settings[s][0]), settings[s][0]);
        host_config_parse(&valid, text, NULL);
        for (size_t i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++) {
            snprintf(text, sizeof(text), "%s = %s\n", settings[s][0], numbers[i]);
            snprintf(what, sizeof(what), "%s does not take %s", settings[s][1], numbers[i]);
            check(parse_reported(&c, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
                      same_config(&c, &valid),
                  what);
        }
    }
}

/** Lines are judged against the final settings, each invalid one gives one report line, refused sections one. */
static void test_line_reports(void) {
    HostConfig c;
    char reported[1024];
    check(parse_reported(&c, "[profile keyboard]\nrumble = maybe\nrumble = off\n", reported, sizeof(reported)) == 2 &&
              ignored_lines(reported, 2, 2) && ignored_lines(reported, 2, 3) && c.profiles[0].rumble,
          "each rumble line of a keyboard profile is reported once and changes nothing");
    check(host_config_parse(&c, "[profile new]\nrumble = off\ndevice = gamepad\n", NULL) == 0 && !c.profiles[2].rumble,
          "a rumble line is judged against a device line below it");
    check(parse_reported(&c, "[profile gamepad]\nrumble = off\ndevice = keyboard\n", reported, sizeof(reported)) == 1 &&
              ignored_lines(reported, 1, 2) && c.profiles[1].rumble,
          "and is invalid when that line makes the profile a keyboard one");
    check(parse_reported(&c, "[profile gamepad]\nlayer.a = pad:west\nextension = classic\nextension = nunchuk\n",
                         reported, sizeof(reported)) == 0 &&
              binds(&c, 1, "layer.a", "pad:west"),
          "a layered line is judged against the last extension line");
    check(parse_reported(&c, "[profile gamepad]\nlayer.a = pad:west\nextension = classic\n", reported,
                         sizeof(reported)) == 1 &&
              strstr(reported, "bindings line 2: ") && binds(&c, 1, "layer.a", ""),
          "and is invalid when an extension line below it selects the Classic Controller");
    check(host_config_parse(&c, "[active]\n2 = gamepad\n[profile gamepad]\nchannel = 2\n", NULL) == 0 &&
              c.active[1] == 1,
          "an active line is judged against a channel line below it");
    check(parse_reported(&c,
                         "[nosuch]\na = b\nlonely\n[profile keyboard]\none = key:J\n[profile keyboard]\n"
                         "one = key:K\nlonely\n",
                         reported, sizeof(reported)) == 2 &&
              ignored_lines(reported, 2, 1) && ignored_lines(reported, 2, 6) && binds(&c, 0, "one", "key:J"),
          "a refused section header is reported once and the lines under it are not");
    check(parse_reported(&c, "a = key:J\n[profile keyboard]\nlonely\nnosuch = 1\n", reported, sizeof(reported)) == 3 &&
              ignored_lines(reported, 3, 1) && ignored_lines(reported, 3, 3) && ignored_lines(reported, 3, 4),
          "a line outside any section, one without '=' and an unknown key give one report line each");
}

/** The exact report of refused section headers and [active] lines, in the order of the file, then of the check. */
static void test_section_reports(void) {
    HostConfig c;
    char reported[2048];
    check(parse_reported(&c,
                         "[gestures\n[gestures] x\n[ nosuch ]\n[profile a b]\n[profile ]\n"
                         "[profile p3]\r\n[profile p4]\n[profile p5]\n[profile p6]\n[profile p7]\n[profile p8]\n"
                         "[ profile  p9 ]\n[profile p3]\n[active]\n5 = p3\n2 = p3\n1 = p4\n1 = default\n"
                         "1 = nosuch\n[profile p8]\nextension = classic\n",
                         reported, sizeof(reported)) == 11 &&
              c.profile_count == HOST_PROFILES_MAX && c.active[0] == -1 && c.active[1] == -1,
          "refused section headers and active lines are counted");
    check(strcmp(reported, "[input] bindings line 1: not a section header: [gestures; line ignored\n"
                           "[input] bindings line 2: not a section header: [gestures] x; line ignored\n"
                           "[input] bindings line 3: unknown section: nosuch; line ignored\n"
                           "[input] bindings line 4: unknown section: profile a b; line ignored\n"
                           "[input] bindings line 5: unknown section: profile; line ignored\n"
                           "[input] bindings line 12: more than 8 profiles: p9; line ignored\n"
                           "[input] bindings line 13: a second section for the profile: p3; line ignored\n"
                           "[input] bindings line 20: a second section for the profile: p8; line ignored\n"
                           "[input] bindings line 15: not a channel 1 to 4: 5; line ignored\n"
                           "[input] bindings line 16: no profile of that name bound to the channel: p3; line ignored\n"
                           "[input] bindings line 19: no profile of that name bound to the channel: nosuch; line "
                           "ignored\n") == 0,
          "each with its line, reason and text");
    check(parse_reported(&c,
                         "[profile gamepad]\nextension = classic\n[profile new]\ndevice = gamepad\n"
                         "extension = classic\n",
                         reported, sizeof(reported)) == 0 &&
              strcmp(reported, "[input] a gamepad profile selects the Classic Controller; this game has no Classic "
                               "Controller support\n") == 0,
          "two gamepad profiles with the Classic Controller give one notice, which is no problem");
}

/** A binding line refused for the binding limit leaves every binding of the profile as it was. */
static void test_binding_limit(void) {
    static const char* const full[] = {"a", "b", "one", "two", "plus", "minus", "home", "up", "down"};
    static const char* const refused[] = {"left", "z", "roll.right", "layer.a"};
    HostConfig before, after;
    char text[2048], longer[4096], reported[512];
    size_t n = (size_t)snprintf(text, sizeof(text), "[profile keyboard]\nleft = key:J\n");
    for (size_t i = 0; i < sizeof(full) / sizeof(full[0]); i++)
        n += (size_t)snprintf(text + n, sizeof(text) - n,
                              "%s = key:1, key:2, key:3, key:4, key:5, key:6, key:7, key:8\n", full[i]);
    const uint32_t lines = 2u + (uint32_t)(sizeof(full) / sizeof(full[0]));
    check(host_config_parse(&before, text, NULL) == 0 && before.profiles[0].bind_count == 95u,
          "a keyboard profile with 95 bindings");
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        snprintf(longer, sizeof(longer), "%s%s = key:1, key:2, key:3, key:4, key:5, key:6, key:7\n", text, refused[i]);
        check(parse_reported(&after, longer, reported, sizeof(reported)) == 1 &&
                  ignored_lines(reported, 1, lines + 1u) && strstr(reported, "too many bindings"),
              "a binding line past the limit is reported once");
        check(same_binds(&before.profiles[0], &after.profiles[0]) && binds(&after, 0, "left", "key:J") &&
                  same_config(&before, &after),
              "a binding line past the limit leaves every target's bindings as they were");
    }
    snprintf(longer, sizeof(longer), "%sleft = key:1, key:2\n", text);
    check(host_config_parse(&after, longer, NULL) == 0 && after.profiles[0].bind_count == HOST_BINDS_MAX &&
              binds(&after, 0, "left", "key:1, key:2"),
          "a binding line that just reaches the limit is taken, its target's old bindings not counted");
}

/** Writes "[section]", valid and head + blanks + tail as a line of length characters into out. */
static void long_line(char* out, size_t size, const char* section, const char* valid, const char* head,
                      const char* tail, int length) {
    const int blanks = length - (int)strlen(head) - (int)strlen(tail);
    snprintf(out, size, "[%s]\n%s\n%s%*s%s\n", section, valid, head, blanks, "", tail);
}

/** A line of 512 characters or more is invalid as a whole and never cut; one of 511 is taken. */
static void test_long_lines(void) {
    HostConfig c;
    char text[2048], reported[512];
    long_line(text, sizeof(text), "profile keyboard", "a = key:J", "a = key:K", ", key:L", 600);
    check(parse_reported(&c, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
              strstr(reported, "longer than 511 characters") && binds(&c, 0, "a", "key:J"),
          "an over-long binding line is reported once and changes nothing");
    long_line(text, sizeof(text), "profile keyboard", "roll_max = 120", "roll_max =", "60", 512);
    check(parse_reported(&c, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
              c.profiles[0].roll_max_deg == 120.0f,
          "a setting line of 512 characters is reported once and changes nothing");
    long_line(text, sizeof(text), "profile keyboard", "roll_max = 120", "roll_max =", "60", 511);
    check(host_config_parse(&c, text, NULL) == 0 && c.profiles[0].roll_max_deg == 60.0f,
          "a setting line of 511 characters is taken");
    long_line(text, sizeof(text), "active", "1 = gamepad", "1 =", "keyboard", 600);
    check(parse_reported(&c, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
              c.active[0] == 1,
          "an over-long active line is reported once and changes nothing");
    long_line(text, sizeof(text), "nosuch", "x = 1", "a = key:K", ", key:L", 600);
    check(host_config_parse(&c, text, NULL) == 1, "an over-long line of a refused section is not reported");
    long_line(text, sizeof(text), "profile keyboard", "a = key:J", "# a comment", "end", 600);
    check(host_config_parse(&c, text, NULL) == 0, "a comment may have any length");
}

/** The file written on first start, the Classic selection and the order of an extension line. */
static void test_written_file(void) {
    char dir[] = "/tmp/alchemilla-host-input-XXXXXX";
    if (!mkdtemp(dir)) {
        test_fail("a scratch folder");
        return;
    }
    char path[256];
    snprintf(path, sizeof(path), "%s/input.ini", dir);
    HostConfig c, d;
    host_config_defaults(&d);
    check(host_config_load(&c, path, NULL) == 0, "a missing bindings file is written with the defaults");
    check(access(path, R_OK) == 0, "the file exists");

    static char written[FILE_MAX], uncommented[FILE_MAX], again[FILE_MAX];
    FILE* f = fopen(path, "r");
    check(f != NULL, "the written file opens");
    if (!f)
        return;
    slurp(f, written, sizeof(written));
    fclose(f);
    bool inactive = true;
    size_t n = 0;
    for (const char* line = written; *line;) {
        const char* end = strchr(line, '\n');
        const size_t len = end ? (size_t)(end - line) + 1u : strlen(line);
        inactive = inactive && (*line == '#' || *line == '\n');
        const size_t skip = line[0] == '#' && line[1] != ' ' ? 1u : 0u;
        memcpy(uncommented + n, line + skip, len - skip);
        n += len - skip;
        line += len;
    }
    uncommented[n] = 0;
    check(inactive, "the written file has no active setting");
    check(count_of(written, "\n#roll_hold = on\n") == 2 && count_of(written, "\n#roll.center = key:\\\n") == 1 &&
              count_of(written, "\n#layer.roll.center = pad:dpleft\n") == 1,
          "the written file names roll hold and both default bindings of roll.center");
    check(count_of(written, "\n#tilt = key:Left Ctrl\n") == 1 &&
              count_of(written, "\n#layer.pitch = pad:righty\n") == 1 && strstr(written, "pitch.up") &&
              strstr(written, "pitch.down"),
          "the written file names the new targets and their default bindings");
    check(strstr(written, "An invalid line is reported and ignored") && !strstr(written, "keeps the default"),
          "the note in the written file does not promise the default");

    FILE* report = tmpfile();
    check(host_config_load(&c, path, report) == 0 && same_config(&c, &d), "it reads back as the defaults");
    check(*slurp(report, again, sizeof(again)) == 0, "and no problem or line is reported");
    fclose(report);
    check(host_config_parse(&c, uncommented, NULL) == 0 && same_config(&c, &d),
          "every commented line, uncommented, is a valid setting at its default");
    check(host_config_parse(&c, "#[profile gamepad]\n[profile gamepad]\nrumble = off\n", NULL) == 0 &&
              !c.profiles[1].rumble && binds(&c, 1, "a", "pad:south"),
          "one header and one line uncommented change that setting alone");

    f = fopen(path, "w");
    fputs("[profile gamepad]\nrumble = off\n", f);
    fclose(f);
    check(host_config_load(&c, path, NULL) == 0 && !c.profiles[1].rumble, "an existing file's lines are used");
    f = fopen(path, "r");
    check(strcmp(slurp(f, again, sizeof(again)), "[profile gamepad]\nrumble = off\n") == 0,
          "an existing file is never rewritten");
    fclose(f);
    remove(path);
    rmdir(dir);

    report = tmpfile();
    check(host_config_parse(&c,
                            "[profile gamepad]\nclassic.a = pad:south\nextension = classic\n[profile second]\n"
                            "device = gamepad\nextension = classic\n",
                            report) == 0,
          "selecting the Classic Controller is not a problem");
    check(count_of(slurp(report, again, sizeof(again)), "no Classic Controller support") == 1 &&
              count_of(again, "\n") == 1,
          "and writes the one Classic line");
    check(c.profiles[1].pointer == HOST_POINTER_MOUSE && !c.profiles[1].has_layer &&
              binds(&c, 1, "classic.b", "pad:south") && binds(&c, 1, "classic.zr", "pad:rshoulder") &&
              binds(&c, 1, "layer.gesture.pull", ""),
          "the one-to-one bindings, the mouse pointer and no gesture layer");
    check(binds(&c, 1, "classic.a", "pad:south"), "an extension line after a binding line keeps that binding");
    check(host_config_parse(&c, "[profile gamepad]\nextension = classic\nlayer = pad:south\nlayer.a = pad:south\n",
                            NULL) == 2,
          "a Classic gamepad profile takes no gesture layer");
    fclose(report);
}

/** Running out of memory while the bindings are read is reported and the defaults are used. */
static void test_out_of_memory(void) {
    HostConfig c, d;
    host_config_defaults(&d);
    FILE* report = tmpfile();
    char text[512];
    g_fail_calloc = true;
    const uint32_t parsed = host_config_parse(&c, "[profile gamepad]\nrumble = off\n", report);
    g_fail_calloc = false;
    check(parsed == 1 && same_config(&c, &d), "a parse without memory is one problem and the defaults");
    check(strstr(slurp(report, text, sizeof(text)), "out of memory") != NULL, "and says so");
    fclose(report);

    char path[] = "/tmp/alchemilla-host-input-oom-XXXXXX";
    const int fd = mkstemp(path);
    check(fd >= 0, "a scratch file");
    if (fd < 0)
        return;
    close(fd);
    report = tmpfile();
    static char buffer[65536u * 2u];
    setvbuf(report, buffer, _IOFBF, sizeof(buffer));
    g_fail_malloc = true;
    const uint32_t loaded = host_config_load(&c, path, report);
    g_fail_malloc = false;
    check(loaded == 1 && strstr(slurp(report, text, sizeof(text)), "out of memory") != NULL,
          "a load without memory says so too");
    fclose(report);
    remove(path);
}

/** Takes one sample of channel 1 n times and returns the last. */
static KpadHostSample samples(HostInput* in, int n) {
    KpadHostSample s;
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < n; i++)
        host_input_sample(in, 0, &s);
    return s;
}

/** Starts input in the window mode with config (NULL for the defaults) and one gamepad. */
static void start_pad(HostInput* in, const HostConfig* config) {
    host_input_init(in, config);
    host_input_set_live(in, true);
    host_input_pad_added(in, PAD_ID);
    host_input_advance(in, DT);
}

/** Returns the set of gestures whose binding is held on channel 1. */
static uint32_t held_gestures(const HostInput* in) {
    uint32_t mask = 0;
    for (uint32_t g = 0; g < HOST_GESTURE_INPUTS; g++)
        if (in->ch[0].gestures[g].held)
            mask |= 1u << g;
    return mask;
}

/** Each mouse button's name is what the parser takes for that button and what the writer prints; others are safe. */
static void test_mouse_names(void) {
    static const char* const expected[HOST_MOUSE_BUTTON_COUNT] = {"left", "right", "middle", "x1", "x2"};
    static char written[FILE_MAX];
    char help[128] = "mouse:<";
    for (int i = 0; i < HOST_MOUSE_BUTTON_COUNT; i++) {
        const HostMouseButton button = (HostMouseButton)i;
        const char* name = host_mouse_button_name(button);
        check(strcmp(name, expected[i]) == 0, "a mouse button has its name");
        const size_t used = strlen(help);
        snprintf(help + used, sizeof(help) - used, "%s%s", name, i + 1 < HOST_MOUSE_BUTTON_COUNT ? "|" : ">");

        char text[128], source[64], line[64];
        snprintf(source, sizeof(source), "mouse:%s", name);
        snprintf(text, sizeof(text), "[profile keyboard]\none = %s\n", source);
        HostConfig c;
        check(host_config_parse(&c, text, NULL) == 0 && binds(&c, 0, "one", source),
              "the parser takes a mouse button's name and the binding reads back as it");
        FILE* f = tmpfile();
        if (!f) {
            test_fail("a file for the written bindings");
            return;
        }
        host_config_write(&c, f);
        slurp(f, written, sizeof(written));
        fclose(f);
        snprintf(line, sizeof(line), "\n#one = %s\n", source);
        check(count_of(written, line) == 1, "the writer prints a mouse button's name");

        HostInput in;
        host_input_init(&in, &c);
        host_input_set_live(&in, true);
        host_input_mouse_button(&in, button, true);
        const bool pressed = samples(&in, 1).buttons & 0x0200u;
        host_input_mouse_button(&in, button, false);
        for (int other = 0; other < HOST_MOUSE_BUTTON_COUNT; other++)
            if (other != i)
                host_input_mouse_button(&in, (HostMouseButton)other, true);
        check(pressed && !(samples(&in, 1).buttons & 0x0200u), "a mouse button's name binds that button only");
    }
    check(strstr(written, help) != NULL, "the written file's help names every mouse button");

    static const int outside[] = {HOST_MOUSE_BUTTON_COUNT, HOST_MOUSE_BUTTON_COUNT + 1, 255, -1};
    for (size_t i = 0; i < sizeof(outside) / sizeof(outside[0]); i++)
        check(strcmp(host_mouse_button_name((HostMouseButton)outside[i]), "?") == 0,
              "a mouse button out of range has the name ?");
    HostConfig c;
    check(host_config_parse(&c, "[profile keyboard]\none = mouse:?\n", NULL) == 1, "the parser refuses the name ?");
}

/** Every base input of the default gamepad profile gives exactly its function. */
static void test_default_pad(void) {
    static const struct {
        HostPadButton button;
        uint16_t buttons;
    } base[] = {
        {HOST_PAD_SOUTH, 0x0800},     {HOST_PAD_EAST, 0},        {HOST_PAD_WEST, 0x0200},   {HOST_PAD_NORTH, 0x0100},
        {HOST_PAD_LSHOULDER, 0x4000}, {HOST_PAD_START, 0x0010},  {HOST_PAD_BACK, 0x1000},   {HOST_PAD_GUIDE, 0x8000},
        {HOST_PAD_DPUP, 0x0008},      {HOST_PAD_DPDOWN, 0x0004}, {HOST_PAD_DPLEFT, 0x0001}, {HOST_PAD_DPRIGHT, 0x0002},
        {HOST_PAD_LSTICK, 0},         {HOST_PAD_RSTICK, 0},      {HOST_PAD_RSHOULDER, 0},
    };
    HostInput in;
    start_pad(&in, NULL);
    for (size_t i = 0; i < sizeof(base) / sizeof(base[0]); i++) {
        host_input_pad_button(&in, PAD_ID, base[i].button, true);
        KpadHostSample s = samples(&in, 1);
        const uint32_t gestures = base[i].button == HOST_PAD_LSTICK ? 1u << HOST_GESTURE_SHAKE
                                  : base[i].button == HOST_PAD_EAST ? 1u << HOST_GESTURE_SHOVE
                                                                    : 0u;
        check(s.buttons == base[i].buttons && held_gestures(&in) == gestures && s.stick[0] == 0 && s.stick[1] == 0 &&
                  s.classic_buttons == 0,
              "a base button gives exactly its function");
        host_input_pad_button(&in, PAD_ID, base[i].button, false);
        samples(&in, 30);
    }
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LTRIGGER, 0.5f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RTRIGGER, 0.5f);
    KpadHostSample s = samples(&in, 1);
    check(s.buttons == 0, "a trigger at half travel does not count");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LTRIGGER, 0.6f);
    s = samples(&in, 1);
    check(s.buttons == 0x2000u, "the left trigger past half travel is Z");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RTRIGGER, 0.6f);
    s = samples(&in, 1);
    check(s.buttons == (0x2000u | 0x0400u), "the right trigger past half travel is B");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, -0.5f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, -0.25f);
    s = samples(&in, 1);
    check(near(s.stick[0], -0.5f) && near(s.stick[1], 0.25f), "the left stick is the Nunchuk stick");
}

/** The roll and the pointer under the layer, with config text whose profiles hold the roll or not. */
static void check_layer_roll(const char* config_text, bool holds) {
    HostConfig c;
    HostInput in;
    host_config_parse(&c, config_text, NULL);
    start_pad(&in, &c);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    KpadHostSample s = samples(&in, 200);
    check(!s.pointer && near(s.roll, HALF_PI), "the right stick turns the roll; an unused pointer stays off");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.4f);
    s = samples(&in, 10);
    const float x = s.pos[0];
    check(s.pointer && x > 0, "without the layer the right stick moves the pointer");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, -1.0f);
    s = samples(&in, 200);
    check(s.pointer && s.pos[0] == x && near(s.roll, -HALF_PI),
          "under the layer the pointer keeps its position and on state while the roll turns");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, true);
    s = samples(&in, 1);
    check(s.pointer && s.pos[0] == x, "the right stick click under the layer does not recenter");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, false);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);
    s = samples(&in, 40);
    check(s.roll == (holds ? -HALF_PI : 0), "after release the roll stays with roll hold and returns to 0 without");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_DPLEFT, true);
    s = samples(&in, 1);
    check(s.buttons == 0, "D-pad left under the layer gives no D-pad button");
    s = samples(&in, 40);
    check(s.buttons == 0 && s.roll == 0, "and levels the roll");
}

/** The gesture layer of the default gamepad profile. */
static void test_layer(void) {
    static const struct {
        HostPadButton button;
        HostGesture gesture;
    } layered[] = {
        {HOST_PAD_SOUTH, HOST_GESTURE_PULL},       {HOST_PAD_EAST, HOST_GESTURE_RIGHT},
        {HOST_PAD_WEST, HOST_GESTURE_LEFT},        {HOST_PAD_NORTH, HOST_GESTURE_PUSH},
        {HOST_PAD_DPUP, HOST_GESTURE_GRAB},        {HOST_PAD_DPDOWN, HOST_GESTURE_DOWN},
        {HOST_PAD_LSHOULDER, HOST_GESTURE_REPEAT}, {HOST_PAD_RSTICK, HOST_GESTURE_TWIST},
    };
    HostInput in;
    start_pad(&in, NULL);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    KpadHostSample s = samples(&in, 1);
    check(is_rest(&s, 0), "the layer input has no function of its own");
    for (size_t i = 0; i < sizeof(layered) / sizeof(layered[0]); i++) {
        const uint64_t fired = in.ch[0].gestures_fired;
        host_input_pad_button(&in, PAD_ID, layered[i].button, true);
        s = samples(&in, 60);
        check(s.buttons == 0 && held_gestures(&in) == 1u << layered[i].gesture,
              "a layered input gives its gesture and no base button");
        check(in.ch[0].gestures_fired == fired + 1u, "once per press");
        host_input_pad_button(&in, PAD_ID, layered[i].button, false);
        s = samples(&in, 40);
        check(held_gestures(&in) == 0, "released, the gesture ends");
    }
    host_input_pad_button(&in, PAD_ID, HOST_PAD_LSHOULDER, true);
    float low = 0, high = 0;
    for (int i = 0; i < 100; i++) {
        s = samples(&in, 1);
        low = fminf(low, s.acc[1] + 1.0f);
        high = i >= 50 ? fmaxf(high, s.acc[1] + 1.0f) : high;
    }
    check(low < -1.0f && high > 1.0f, "the repeated motion goes on while held");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_LSHOULDER, false);

    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0.5f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LTRIGGER, 1.0f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RTRIGGER, 1.0f);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_LSTICK, true);
    s = samples(&in, 1);
    check(near(s.stick[0], 0.5f) && s.buttons == (0x2000u | 0x0400u) && held_gestures(&in) == 1u << HOST_GESTURE_SHAKE,
          "the left stick, Z, B and the left stick click still act under the layer");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LTRIGGER, 0);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RTRIGGER, 0);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_LSTICK, false);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);

    check_layer_roll("", true);
    check_layer_roll(HOLD_OFF, false);

    start_pad(&in, NULL);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    s = samples(&in, 2);
    check(s.buttons == 0x0800u && held_gestures(&in) == 0, "a button pressed before the layer stays its base one");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, false);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);
    s = samples(&in, 2);
    uint16_t buttons = 0, classic = 0;
    host_input_buttons_now(&in, 0, &buttons, &classic);
    check(s.buttons == 0 && buttons == 0 && held_gestures(&in) == 1u << HOST_GESTURE_PULL,
          "one pressed under the layer never gives the base button after the layer is released");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, false);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    s = samples(&in, 1);
    check(s.buttons == 0x0800u, "the next press is the base one again");

    HostConfig c;
    host_config_parse(&c, "[profile gamepad]\nlayer = pad:south\n", NULL);
    start_pad(&in, &c);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    s = samples(&in, 1);
    check(is_rest(&s, 0), "an input chosen as the layer input loses its own bindings");
}

/** The right stick pointer is off until first used. */
static void test_stick_pointer(void) {
    HostInput in;
    start_pad(&in, NULL);
    KpadHostSample s = samples(&in, 5);
    check(!s.pointer, "off before any input");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.1f);
    s = samples(&in, 5);
    check(!s.pointer, "a deflection inside the dead zone leaves it off");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.5f);
    s = samples(&in, 10);
    check(s.pointer && near(s.pos[0], 0.1f) && s.pos[1] == 0, "beyond it, on, starting from the centre");
    const float x = s.pos[0];
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    s = samples(&in, 50);
    check(s.pointer && s.pos[0] == x, "released, it stays on at the same position");
    check(in.ch[0].pointer_samples == 60u, "the pointer-on host samples are counted");
    start_pad(&in, NULL);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, true);
    s = samples(&in, 1);
    check(s.pointer && s.pos[0] == 0 && s.pos[1] == 0, "recenter alone turns it on at (0, 0)");
}

/** The active profile rule, the combining of devices, ignored inputs, the motor and the rumble setting. */
static void test_profiles(void) {
    HostInput in;
    host_input_init(&in, NULL);
    host_input_advance(&in, DT);
    uint32_t type = 99;
    check(!host_input_presence(&in, 0, &type), "without live devices nothing is present");
    host_input_set_live(&in, true);
    check(host_input_presence(&in, 0, &type) && type == KPAD_DEV_NUNCHUK, "keyboard and mouse: Remote with Nunchuk");
    check(strcmp(host_input_active_name(&in, 0), "keyboard") == 0, "the keyboard profile is active");
    check(!host_input_presence(&in, 1, &type) && !host_input_active_name(&in, 1), "no profile on channel 2");
    check(host_input_mouse_pointer(&in, 0) && !host_input_mouse_pointer(&in, 1), "the mouse is its pointer source");
    check(host_input_pad_added(&in, PAD_ID) == 0 && host_input_pad_added(&in, PAD_ID) == 0, "the gamepad takes slot 0");
    check(host_input_presence(&in, 0, &type) && type == KPAD_DEV_NUNCHUK &&
              strcmp(host_input_active_name(&in, 0), "gamepad") == 0,
          "a connected gamepad's profile is active, with a Nunchuk");

    HostConfig c;
    host_config_parse(&c, "[profile gamepad]\nextension = classic\n", NULL);
    start_pad(&in, &c);
    check(host_input_presence(&in, 0, &type) && type == KPAD_DEV_CLASSIC, "a Classic gamepad profile");
    host_input_key(&in, "space", true);
    host_input_mouse_button(&in, HOST_MOUSE_RIGHT, true);
    host_input_key(&in, "Q", true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_EAST, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0.5f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, -0.5f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LTRIGGER, 1.0f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RTRIGGER, 0.5f);
    KpadHostSample s;
    host_input_sample(&in, 0, &s);
    check(s.buttons == 0x0C00, "buttons of every device are combined (keyboard A, mouse B)");
    uint16_t buttons = 0, classic = 0;
    host_input_buttons_now(&in, 0, &buttons, &classic);
    check(buttons == 0x0C00 && classic == (0x0010u | 0x2000u),
          "the buttons held now, the Classic Controller's included, without side effects");
    check(s.classic_buttons == (0x0010u | 0x2000u), "Classic a from the gamepad, L at full pull");
    check(near(s.classic_left[0], 0.5f) && near(s.classic_left[1], 0.5f), "the left stick, y up");
    check(s.classic_trigger[0] == 1.0f && s.classic_trigger[1] == 0.5f, "the triggers");
    check(in.ch[0].ignored == 1, "the Nunchuk Z key is ignored while the Classic Controller is presented");
    host_input_sample(&in, 0, &s);
    check(in.ch[0].ignored == 1, "an ignored input is counted once per press");
    host_input_key(&in, "q", false);
    host_input_pad_removed(&in, PAD_ID);
    check(host_input_presence(&in, 0, &type) && type == KPAD_DEV_NUNCHUK,
          "unplugging the gamepad makes the keyboard profile active again");
    host_input_key(&in, "q", true);
    host_input_sample(&in, 0, &s);
    check((s.buttons & 0x2000u) && s.classic_buttons == 0, "the Nunchuk Z key counts with the Nunchuk presented");

    host_config_parse(&c, "[profile gamepad]\nextension = classic\n[active]\n1 = keyboard\n", NULL);
    start_pad(&in, &c);
    check(host_input_presence(&in, 0, &type) && type == KPAD_DEV_NUNCHUK, "the active line overrides the default rule");

    start_pad(&in, NULL);
    host_input_set_motor(&in, 0, true);
    check(host_input_pad_rumble(&in, 0), "the motor of the gamepad's channel rumbles it");
    check(!host_input_pad_rumble(&in, 1), "an empty slot never rumbles");
    host_input_set_motor(&in, 0, false);
    check(!host_input_pad_rumble(&in, 0), "a stopped motor stops the rumble");
    check(host_input_pad_added(&in, PAD_ID2) == 1, "a second gamepad takes slot 1");
    host_input_pad_removed(&in, PAD_ID);
    check(host_input_pad_slot(&in, PAD_ID2) == 1 && host_input_pad_added(&in, PAD_ID) == 0, "slots are reused");
    host_config_parse(&c, "[profile gamepad]\nrumble = off\n", NULL);
    start_pad(&in, &c);
    host_input_set_motor(&in, 0, true);
    check(!host_input_pad_rumble(&in, 0), "with rumble off the gamepad is not told to rumble");
}

/** A named active profile whose gamepad is absent is reported once each time that begins. */
static void test_fallback(void) {
    HostConfig c;
    host_config_parse(&c, "[active]\n1 = gamepad\n", NULL);
    HostInput in;
    host_input_init(&in, &c);
    FILE* report = tmpfile();
    char text[1024];
    host_input_log_fallback(&in, report);
    check(*slurp(report, text, sizeof(text)) == 0, "nothing without live devices");
    fseek(report, 0, SEEK_END);
    host_input_set_live(&in, true);
    for (int i = 0; i < 100; i++)
        host_input_log_fallback(&in, report);
    check(strcmp(host_input_active_name(&in, 0), "keyboard") == 0, "the default rule applies");
    check(count_of(slurp(report, text, sizeof(text)), "default rule") == 1, "one line, however many samples");
    fseek(report, 0, SEEK_END);
    host_input_pad_added(&in, PAD_ID);
    host_input_log_fallback(&in, report);
    check(strcmp(host_input_active_name(&in, 0), "gamepad") == 0, "the named profile is active again");
    host_input_pad_removed(&in, PAD_ID);
    for (int i = 0; i < 10; i++)
        host_input_log_fallback(&in, report);
    check(count_of(slurp(report, text, sizeof(text)), "default rule") == 2, "one more when it leaves again");
    fclose(report);
}

/** A key whose name holds the list separator is bound by its alias. */
static void test_comma_key(void) {
    HostConfig c;
    check(host_config_parse(&c, "[profile keyboard]\na = key:Comma, key:Keypad Comma\n", NULL) == 0,
          "the ',' keys can be bound");
    check(binds(&c, 0, "a", "key:Comma, key:Keypad Comma"), "and are written back the same way");
    HostInput in;
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, ",", true);
    KpadHostSample s = samples(&in, 1);
    check(s.buttons == 0x0800u, "the ',' key gives its binding");
    host_input_key(&in, ",", false);
    host_input_key(&in, "Keypad ,", true);
    s = samples(&in, 1);
    check(s.buttons == 0x0800u, "and so does the keypad's");
}

/** Pointer mapping, the pointer taken last, stick velocity and recenter. */
static void test_pointer(void) {
    HostInput in;
    host_input_init(&in, NULL);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    KpadHostSample s;
    host_input_mouse_move(&in, 500, 300, 100, 0, 800, 600);
    host_input_sample(&in, 0, &s);
    check(s.pointer && near(s.pos[0], 0) && near(s.pos[1], 0), "the picture's centre is (0, 0)");
    host_input_mouse_move(&in, 100, 0, 100, 0, 800, 600);
    host_input_sample(&in, 0, &s);
    check(s.pointer && near(s.pos[0], -1) && near(s.pos[1], -1), "the top left corner is (-1, -1)");
    host_input_mouse_move(&in, 700, 450, 100, 0, 800, 600);
    host_input_sample(&in, 0, &s);
    check(near(s.pos[0], 0.5f) && near(s.pos[1], 0.5f), "x grows to the right and y downwards");
    host_input_mouse_move(&in, 50, 300, 100, 0, 800, 600);
    host_input_sample(&in, 0, &s);
    check(!s.pointer, "outside the picture the pointer is off");

    host_input_pad_added(&in, PAD_ID);
    host_input_sample(&in, 0, &s);
    check(!s.pointer, "an idle gamepad points at nothing");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    for (int i = 0; i < 25; i++)
        host_input_sample(&in, 0, &s);
    check(s.pointer && near(s.pos[0], 0.5f) && near(s.pos[1], 0), "full deflection moves one picture width per second");
    for (int i = 0; i < 50; i++)
        host_input_sample(&in, 0, &s);
    check(near(s.pos[0], 1.0f), "the stick pointer is clamped to the range");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.0f);
    host_input_mouse_move(&in, 500, 150, 100, 0, 800, 600);
    host_input_sample(&in, 0, &s);
    check(near(s.pos[0], 0) && near(s.pos[1], -0.5f), "the pointer taken last counts (the mouse)");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, true);
    host_input_sample(&in, 0, &s);
    check(s.pointer && near(s.pos[0], 0) && near(s.pos[1], 0), "recenter puts the stick pointer at (0, 0) and wins");
}

/** Gestures and roll. */
static void test_gestures(void) {
    HostConfig c;
    HostInput in;
    host_config_parse(&c, HOLD_OFF, NULL);
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    KpadHostSample s;
    host_input_key(&in, "F", true);
    float peak = 0, low = 0;
    for (int i = 0; i < 80; i++) {
        host_input_sample(&in, 0, &s);
        peak = fmaxf(peak, s.acc[2]);
        low = fminf(low, s.acc[2]);
    }
    const double push_peak = in.config.gestures[HOST_GESTURE_PUSH].peak;
    check(near(peak, (float)(push_peak * wave(4, 20))), "push: an impulse along the pointing axis at the peak");
    check(near(low, (float)(push_peak * wave(14, 20))), "then one of half that size the other way");
    check(near(s.acc[2], 0) && in.ch[0].gestures_fired == 1, "held past its duration it fires once");
    host_input_key(&in, "F", false);
    host_input_sample(&in, 0, &s);
    host_input_key(&in, "F", true);
    host_input_sample(&in, 0, &s);
    check(in.ch[0].gestures_fired == 2, "each press fires again");
    host_input_key(&in, "F", false);
    for (int i = 0; i < 30; i++)
        host_input_sample(&in, 0, &s);

    host_input_key(&in, "C", true);
    float ext = 0;
    for (int i = 0; i < 40; i++) {
        host_input_sample(&in, 0, &s);
        ext = fmaxf(ext, fabsf(s.ext_acc[1] + 1.0f));
    }
    check(ext > 1.0f, "the Nunchuk shake moves the Nunchuk acceleration while held");
    host_input_key(&in, "C", false);
    host_input_sample(&in, 0, &s);
    check(is_rest(&s, 0), "released, the controller is at rest again");

    host_input_key(&in, "Tab", true);
    bool consistent = true;
    float roll = 0;
    for (int i = 0; i < 30; i++) {
        host_input_sample(&in, 0, &s);
        roll = fmaxf(roll, s.roll);
        consistent = consistent && near(s.acc[0], sinf(s.roll)) && near(s.acc[1], -cosf(s.roll));
    }
    check(roll > 0.7f && consistent, "twist turns the roll angle and the gravity direction together");
    host_input_key(&in, "Tab", false);

    host_input_key(&in, "]", true);
    for (int i = 0; i < 20; i++)
        host_input_sample(&in, 0, &s);
    check(near(s.roll, 0.4f), "a roll binding turns the roll angle at its rate");
    host_input_key(&in, "]", false);
    int back = 0;
    while (s.roll != 0 && back < 100) {
        host_input_sample(&in, 0, &s);
        back++;
    }
    check(back <= 7, "released without roll hold, the roll returns to 0 within a short time");
}

/** Parses config text into c and sets the roll hold of every profile to holds. */
static void parse_roll_config(HostConfig* c, const char* config_text, bool holds) {
    host_config_parse(c, config_text, NULL);
    for (uint32_t i = 0; i < c->profile_count; i++)
        c->profiles[i].roll_hold = holds;
}

/**
 * Starts the keyboard alone in the window mode with config text and roll hold as given, holds key for n samples and
 * returns the roll.
 */
static float key_roll(const char* config_text, bool holds, const char* key, int n) {
    HostConfig c;
    parse_roll_config(&c, config_text, holds);
    HostInput in;
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, key, true);
    return samples(&in, n).roll;
}

/**
 * Starts one gamepad with config text, roll hold as given and the layer held, deflects the right stick by axis for n
 * samples and returns the roll.
 */
static float layered_stick_roll(const char* config_text, bool holds, float axis, int n) {
    HostConfig c;
    parse_roll_config(&c, config_text, holds);
    HostInput in;
    start_pad(&in, &c);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, axis);
    return samples(&in, n).roll;
}

/**
 * Starts one gamepad with config text and roll hold as given, deflects the left stick axis bound directly to roll for n
 * samples and returns the roll.
 */
static float direct_stick_roll(const char* config_text, bool holds, float axis, int n) {
    HostConfig c;
    parse_roll_config(&c, config_text, holds);
    HostInput in;
    start_pad(&in, &c);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, axis);
    return samples(&in, n).roll;
}

/** The roll maximum, from the bindings file and by default. */
static void test_roll_max(void) {
    KpadHostSample s;
    HostConfig c;
    HostInput in;

    host_config_defaults(&c);
    check(c.profiles[0].roll_max_deg == 90.0f && c.profiles[1].roll_max_deg == 90.0f,
          "the default roll maximum of both profiles is 90 degrees");
    check(near_tight(key_roll("", true, "]", 300), HALF_PI) && near_tight(key_roll("", true, "[", 300), -HALF_PI),
          "with no setting a held roll binding stops at 90 degrees on either side");
    host_config_parse(&c, HOLD_OFF, NULL);
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    s = samples(&in, 300);
    check(near_tight(s.acc[0], 1.0f) && near_tight(s.acc[1], 0.0f) && s.acc[2] == 0,
          "the gravity direction at 90 degrees is (1, 0, 0)");
    host_input_key(&in, "]", false);
    host_input_key(&in, "[", true);
    s = samples(&in, 300);
    check(near_tight(s.acc[0], -1.0f) && near_tight(s.acc[1], 0.0f), "and (-1, 0, 0) on the other side");
    host_input_key(&in, "[", false);
    int back = 0;
    while (s.roll != 0 && back < 100) {
        host_input_sample(&in, 0, &s);
        back++;
    }
    check(s.roll == 0 && back <= 60, "release returns the angle from the maximum to 0");

    check(near_tight(key_roll("", false, "]", 300), HALF_PI) &&
              near_tight(key_roll("[profile keyboard]\nroll_max = 180\n", false, "[", 400), -DEG(180)) &&
              near_tight(key_roll("[profile keyboard]\nroll_max = 45.5\n", false, "]", 400), DEG(45.5)),
          "with roll hold off a held binding stops at the same maximum");
    check(near_tight(layered_stick_roll("", true, 1.0f, 300), HALF_PI) &&
              near_tight(layered_stick_roll("", true, -1.0f, 300), -HALF_PI) &&
              near_tight(direct_stick_roll("[profile gamepad]\nroll = pad:leftx\n", true, 1.0f, 300), HALF_PI),
          "with roll hold on a stick at full deflection stops at 90 degrees");
    check(near_tight(layered_stick_roll("[profile gamepad]\nroll_max = 180\n", true, 1.0f, 400), DEG(180)) &&
              near_tight(layered_stick_roll("[profile keyboard]\nroll_max = 45.5\n[profile gamepad]\nroll_max = 45.5\n",
                                            true, 1.0f, 400),
                         DEG(45.5)),
          "and at 180 and 45.5 degrees when set so");
    check(near_tight(layered_stick_roll("", false, 1.0f, 5), HALF_PI) &&
              near_tight(layered_stick_roll("", false, -1.0f, 5), -HALF_PI),
          "the default gamepad's right stick under the layer gives 90 degrees at full deflection");
    check(near_tight(layered_stick_roll("", false, 0.5f, 5), HALF_PI / 2.0f), "and 45 degrees at half deflection");
    check(near_tight(layered_stick_roll("", false, 0.06f, 5), 0.06f * HALF_PI),
          "a deflection just beyond the dead zone gives its share of the maximum, the dead zone not rescaled");
    check(layered_stick_roll("", false, 0.04f, 5) == 0, "inside the dead zone the angle stays 0");
    check(near_tight(direct_stick_roll("[profile gamepad]\nroll = pad:leftx\n", false, 1.0f, 5), HALF_PI) &&
              near_tight(direct_stick_roll("[profile gamepad]\nroll = pad:leftx\n", false, 0.5f, 5), HALF_PI / 2.0f),
          "a profile binding the roll axis directly gives 90 degrees and 45");

    check(near_tight(key_roll("[profile keyboard]\nroll_max = 180\n", true, "]", 400), DEG(180)) &&
              near_tight(key_roll("[profile keyboard]\nroll_max = 180\n", true, "[", 400), -DEG(180)),
          "with roll_max = 180 a held binding reaches 180 degrees on either side");
    check(near_tight(layered_stick_roll("[profile gamepad]\nroll_max = 180\n", false, 1.0f, 5), DEG(180)) &&
              near_tight(layered_stick_roll("[profile gamepad]\nroll_max = 180\n", false, 0.5f, 5), DEG(90)) &&
              near_tight(direct_stick_roll("[profile gamepad]\nroll_max = 180\nroll = pad:leftx\n", false, 1.0f, 5),
                         DEG(180)),
          "and a stick axis gives 180 at full deflection");
    check(near_tight(key_roll("[profile keyboard]\nroll_max = 45.5\n", true, "]", 400), DEG(45.5)) &&
              near_tight(layered_stick_roll("[profile keyboard]\nroll_max = 45.5\n[profile gamepad]\nroll_max = 45.5\n",
                                            false, 1.0f, 5),
                         DEG(45.5)),
          "a fractional maximum of 45.5 gives 45.5 degrees");
    check(near_tight(key_roll("[profile keyboard]\nroll_max = 1\n", true, "]", 400), DEG(1)),
          "the lowest maximum is 1 degree");

    host_config_parse(&c, "[profile keyboard]\nroll_max = 180\n", NULL);
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    s = samples(&in, 400);
    check(near_tight(s.acc[0], 0.0f) && near_tight(s.acc[1], 1.0f) && s.acc[2] == 0,
          "the gravity direction at 180 degrees is (0, 1, 0)");
    check(near_tight(cosf(s.roll), -1.0f) && near_tight(-sinf(s.roll), 0.0f),
          "host side: the roll fed to KPAD at 180 degrees gives (cos, -sin) = (-1, 0); KPAD itself is checked in "
          "the kpad test");

    static const char* const bad[] = {"0", "181", "-5", "word", "nan", "", "90x", "0.9", "0x2D", "inf"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char text[128], reported[256];
        snprintf(text, sizeof(text), "[profile keyboard]\nroll_max = %s\n", bad[i]);
        FILE* report = tmpfile();
        const uint32_t problems = host_config_parse(&c, text, report);
        slurp(report, reported, sizeof(reported));
        fclose(report);
        check(problems == 1 && strstr(reported, "line 2") && strstr(reported, "roll_max") &&
                  c.profiles[0].roll_max_deg == 90.0f,
              "an invalid roll maximum alone in the profile is reported once and 90 degrees is used");
        snprintf(text, sizeof(text), "[profile keyboard]\nroll_max = 120\nroll_max = %s\n", bad[i]);
        check(parse_reported(&c, text, reported, sizeof(reported)) == 1 && ignored_lines(reported, 1, 3) &&
                  c.profiles[0].roll_max_deg == 120.0f && near_tight(key_roll(text, true, "]", 400), DEG(120)),
              "after a valid line of 120 an invalid line is reported and 120 kept");
    }
    host_config_parse(&c, "[profile keyboard]\nroll_max = 0\n", NULL);
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    check(near_tight(samples(&in, 300).roll, HALF_PI), "the game still starts and the default applies");

    const char* two = "[profile keyboard]\nroll_max = 60\n[profile gamepad]\nroll_max = 120\n";
    parse_roll_config(&c, two, false);
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    check(near_tight(samples(&in, 300).roll, DEG(60)), "a keyboard profile alone stops at its 60 degrees");
    host_input_pad_added(&in, PAD_ID);
    check(near_tight(samples(&in, 300).roll, DEG(120)),
          "with the keyboard at 60 and a gamepad at 120 on one channel the combined angle stops at 120");
    host_input_pad_removed(&in, PAD_ID);
    check(near_tight(samples(&in, 1).roll, DEG(60)), "when the gamepad goes away the angle is bounded by 60 again");
    host_input_key(&in, "]", false);
    host_input_pad_added(&in, PAD_ID);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    check(near_tight(samples(&in, 5).roll, DEG(120)),
          "the stick of the 120 degree profile gives 120 although the keyboard is set to 60");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);

    host_config_parse(&c, "[profile keyboard]\nroll_max = 60\n[profile gamepad]\nchannel = 2\nroll_max = 120\n", NULL);
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    host_input_pad_added(&in, PAD_ID);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    check(near_tight(samples(&in, 300).roll, DEG(60)), "profiles on other channels do not raise the maximum");

    host_input_init(&in, NULL);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    samples(&in, 300);
    host_input_key(&in, "Tab", true);
    float top = 0;
    float base = 0;
    for (int i = 0; i < 40; i++) {
        host_input_sample(&in, 0, &s);
        top = fmaxf(top, s.roll);
        base = in.ch[0].angles[HOST_ROLL].value;
    }
    check(near_tight(base, HALF_PI) && top > HALF_PI + 0.7f && top <= HALF_PI + 0.8f + TIGHT,
          "a twist gesture at the maximum adds its motion on top of the maximum");
    check(near_tight(s.acc[0], sinf(s.roll)) && near_tight(s.acc[1], -cosf(s.roll)),
          "and the gravity direction follows the combined angle");

    host_input_init(&in, NULL);
    host_input_set_live(&in, true);
    host_input_advance(&in, DT);
    check(host_input_set_script(&in, "10:roll=3"), "a script with a large roll item parses");
    host_input_script_sample(&in, 15, 0, &s);
    check(s.roll == 3.0f, "the scripted controller's roll item keeps its own value above the maximum");

    HostConfig w;
    char written[FILE_MAX];
    FILE* f = tmpfile();
    host_config_defaults(&w);
    w.profiles[1].roll_max_deg = 135.5f;
    host_config_write(&w, f);
    slurp(f, written, sizeof(written));
    fclose(f);
    check(count_of(written, "#roll_max = 135.5\n") == 1 && count_of(written, "#roll_max = 90\n") == 1 &&
              strstr(written, "\nroll_max") == NULL,
          "the written file lists the roll maximum of every profile as a comment");
}

/** Samples channel 1 for one period, as the sampling clock does. */
static KpadHostSample period(HostInput* in) {
    KpadHostSample s;
    host_input_advance(in, DT);
    host_input_sample(in, 0, &s);
    return s;
}

/** Runs n periods and returns the last sample. */
static KpadHostSample periods(HostInput* in, int n) {
    KpadHostSample s = period(in);
    for (int i = 1; i < n; i++)
        s = period(in);
    return s;
}

/** Starts input in the window mode with config text and, with pad, one gamepad whose left stick x is the roll axis. */
static void start_roll(HostInput* in, const char* config_text, bool pad) {
    char text[512];
    HostConfig c;
    snprintf(text, sizeof(text), "[profile gamepad]\nroll = pad:leftx\n%s", config_text);
    check(host_config_parse(&c, text, NULL) == 0, "the configuration of a roll test is valid");
    host_input_init(in, &c);
    host_input_set_live(in, true);
    if (pad)
        host_input_pad_added(in, PAD_ID);
}

/** Holds key for n periods and releases it; returns the angle at the release. */
static float turn_by_key(HostInput* in, const char* key, int n) {
    host_input_key(in, key, true);
    const float roll = periods(in, n).roll;
    host_input_key(in, key, false);
    return roll;
}

/** Deflects the roll stick by axis for n periods and lets it go; returns the angle at the release. */
static float turn_by_stick(HostInput* in, float axis, int n) {
    host_input_pad_axis(in, PAD_ID, HOST_PAD_LEFTX, axis);
    const float roll = periods(in, n).roll;
    host_input_pad_axis(in, PAD_ID, HOST_PAD_LEFTX, 0);
    return roll;
}

/** With roll hold on the angle stays where it was left. */
static void test_roll_hold(void) {
    HostInput in;
    start_roll(&in, "", true);
    const float key = turn_by_key(&in, "]", 20);
    KpadHostSample s = periods(&in, 1000);
    check(near(key, 0.4f) && s.roll == key, "turned by a key and released, the angle stays");
    check(near(s.acc[0], sinf(key)) && near(s.acc[1], -cosf(key)) && s.acc[2] == 0,
          "the gravity direction matches the kept angle");
    check(near(cosf(s.roll), cosf(0.4f)) && near(-sinf(s.roll), -sinf(0.4f)),
          "host side: the roll fed to KPAD gives the horizon of the kept angle; KPAD itself is checked in the kpad "
          "test");
    const float stick = turn_by_stick(&in, -1.0f, 30);
    check(near(stick, -0.2f) && periods(&in, 1000).roll == stick,
          "a fully deflected stick turns at the speed of a key, and the angle stays");

    check(near_tight(turn_by_key(&in, "]", 300), HALF_PI) && near_tight(turn_by_key(&in, "[", 300), -HALF_PI),
          "a held key reaches the maximum on either side and stops there");
    check(near_tight(turn_by_stick(&in, 1.0f, 300), HALF_PI) && near_tight(turn_by_stick(&in, -1.0f, 300), -HALF_PI),
          "and so does a fully deflected stick");

    start_roll(&in, "", true);
    const float half = turn_by_stick(&in, 0.5f, 20);
    check(half > 0 && half < 0.4f - EPS, "half deflection turns slower than full");
    check(turn_by_stick(&in, 0, 1000) == half && turn_by_stick(&in, 0.1f, 1000) == half &&
              turn_by_stick(&in, -0.15f, 1000) == half,
          "a centred stick and one inside the dead zone leave the angle alone");
    float slower = 0;
    bool grows = true;
    for (int i = 16; i <= 100; i++) {
        start_roll(&in, "", true);
        const float faster = turn_by_stick(&in, (float)i / 100.0f, 1);
        grows = grows && faster > slower;
        slower = faster;
    }
    check(grows && near(slower, 0.02f), "the speed grows with the deflection up to that of a key");

    start_roll(&in, "", true);
    const float kept = turn_by_key(&in, "]", 20);
    host_input_key(&in, "[", true);
    check(turn_by_key(&in, "]", 100) == kept, "opposite keys leave the angle alone");
    check(turn_by_stick(&in, 1.0f, 100) == kept, "and so do a key and a stick that cancel out");
    host_input_key(&in, "[", false);
    turn_by_key(&in, "Backspace", 5);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, true);
    s = periods(&in, 100);
    check(s.pointer && s.roll == kept, "pointer recenter leaves the angle alone");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, false);
    host_input_key(&in, "Tab", true);
    check(periods(&in, 15).roll > kept + 0.7f, "a twist gesture adds to the kept angle");
    host_input_key(&in, "Tab", false);
    check(periods(&in, 100).roll == kept, "after a twist gesture the angle is what it was");
}

/** The binding roll.center brings a kept angle back to 0. */
static void test_roll_center(void) {
    HostInput in;
    start_roll(&in, "", true);
    turn_by_key(&in, "]", 30);
    float before = turn_by_key(&in, "\\", 1);
    check(near(before, 0.54f), "the backslash key starts a return at the speed of the return without hold");
    int steps = 1;
    bool falls = true;
    while (before != 0 && steps < 100) {
        const float now = period(&in).roll;
        falls = falls && now < before && now >= 0;
        before = now;
        steps++;
    }
    check(falls && steps >= 9 && steps <= 11, "a tap returns the angle to 0 over several samples");
    check(periods(&in, 1000).roll == 0, "and it stays there");

    turn_by_key(&in, "]", 30);
    host_input_key(&in, "\\", true);
    check(periods(&in, 30).roll == 0, "a held press returns the angle too");
    check(near(turn_by_key(&in, "]", 30), 0.6f) && near(periods(&in, 100).roll, 0.6f),
          "a press still held does not act again");
    host_input_key(&in, "\\", false);

    before = turn_by_key(&in, "\\", 3);
    const float after = turn_by_key(&in, "]", 5);
    check(near(after, before + 0.1f) && periods(&in, 100).roll == after,
          "a key pressed during the return takes over from the angle reached");
    before = turn_by_key(&in, "\\", 3);
    const float stick = turn_by_stick(&in, 1.0f, 5);
    check(near(stick, before + 0.1f) && periods(&in, 100).roll == stick, "and so does a stick");

    host_input_key(&in, "]", true);
    before = periods(&in, 5).roll;
    host_input_key(&in, "\\", true);
    check(near(periods(&in, 5).roll, before + 0.1f), "with a turning key already held the angle goes on turning");
    host_input_key(&in, "\\", false);
    host_input_key(&in, "]", false);
    check(near(periods(&in, 100).roll, before + 0.1f), "and stays after the release");

    host_input_key(&in, "]", true);
    host_input_key(&in, "[", true);
    turn_by_key(&in, "\\", 1);
    check(periods(&in, 100).roll == 0, "opposite keys held do not stop the return");
    host_input_key(&in, "]", false);
    host_input_key(&in, "[", false);

    turn_by_key(&in, "]", 30);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_DPLEFT, true);
    KpadHostSample s = periods(&in, 50);
    check(s.buttons == 0x0001u && near(s.roll, 0.6f), "D-pad left alone is still the D-pad");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_DPLEFT, false);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_DPLEFT, true);
    s = periods(&in, 50);
    check(s.buttons == 0 && s.roll == 0, "the layer with D-pad left levels the roll");

    start_roll(&in, "[profile keyboard]\nroll.center = none\n", false);
    before = turn_by_key(&in, "]", 30);
    check(turn_by_key(&in, "\\", 30) == before, "roll.center = none removes the default key");

    start_roll(&in, "", true);
    turn_by_key(&in, "]", 30);
    host_input_key(&in, "\\", true);
    host_input_key(&in, "\\", false);
    check(near(periods(&in, 10).roll, 0.6f), "a press released before the next sample does nothing");
}

/** What levels the angle at once and what does not. */
static void test_roll_reset(void) {
    HostInput in;
    start_roll(&in, "[profile keyboard]\nchannel = 2\n", true);
    turn_by_stick(&in, 1.0f, 30);
    host_input_pad_removed(&in, PAD_ID);
    host_input_advance(&in, DT);
    host_input_pad_added(&in, PAD_ID);
    host_input_advance(&in, DT);
    KpadHostSample s;
    host_input_sample(&in, 0, &s);
    check(s.roll == 0 && periods(&in, 10).roll == 0, "the angle is 0 after the device went away and came back");

    turn_by_stick(&in, 1.0f, 30);
    host_input_pad_removed(&in, PAD_ID);
    check(period(&in).roll == 0, "and in a sample taken while the device is away");

    start_roll(&in, "", false);
    turn_by_key(&in, "]", 30);
    host_input_advance(&in, DT);
    check(period(&in).roll == 0, "the angle is 0 after the game disconnected the channel");
    turn_by_key(&in, "]", 30);
    turn_by_key(&in, "\\", 2);
    host_input_advance(&in, DT);
    host_input_key(&in, "]", true);
    check(near(period(&in).roll, 0.02f), "and a running return has ended");
    host_input_key(&in, "]", false);

    turn_by_key(&in, "]", 30);
    host_input_set_live(&in, false);
    host_input_set_live(&in, true);
    check(period(&in).roll == 0, "the angle is 0 after live input started again");

    start_roll(&in, "", true);
    host_input_key(&in, "]", true);
    host_input_mouse_button(&in, HOST_MOUSE_LEFT, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 1.0f);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    const float held = periods(&in, 30).roll;
    host_input_key(&in, "]", false);
    host_input_mouse_button(&in, HOST_MOUSE_LEFT, false);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);
    host_input_mouse_move(&in, -1.0f, -1.0f, 0, 0, 0, 0);
    check(near(held, 0.6f) && periods(&in, 100).roll == held, "every input released at once keeps the angle");
}

/** Several profiles on one channel, the keyboard with roll hold on and the gamepad with it off or on. */
static void test_roll_profiles(void) {
    static const char* const pad_off = "roll_hold = off\n";
    static const char* const keyboard_off = "[profile keyboard]\nroll_hold = off\n";
    HostInput in;
    start_roll(&in, pad_off, true);
    host_input_key(&in, "]", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, -0.5f);
    check(near_tight(periods(&in, 10).roll, -HALF_PI / 2.0f),
          "a stick with hold off sets the angle while a hold-on key is held");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0);
    host_input_key(&in, "]", false);
    check(periods(&in, 100).roll == 0, "released together, the angle the stick set returns to 0");
    const float kept = turn_by_key(&in, "]", 20);
    check(near(kept, 0.4f) && periods(&in, 100).roll == kept, "after a turn by the hold-on profile it stays");
    check(near_tight(turn_by_stick(&in, 0.5f, 10), HALF_PI / 2.0f) && periods(&in, 100).roll == 0,
          "a hold-off stick deflected and released after it returns the angle to 0");

    start_roll(&in, keyboard_off, true);
    check(near(turn_by_key(&in, "]", 20), 0.4f) && periods(&in, 100).roll == 0,
          "after a turn by the hold-off profile alone the angle returns");
    turn_by_stick(&in, 1.0f, 20);
    check(turn_by_key(&in, "]", 20) > 0.7f && periods(&in, 100).roll == 0,
          "also when the hold-on profile turned it before");
    host_input_key(&in, "]", true);
    const float both = turn_by_stick(&in, 1.0f, 20);
    host_input_key(&in, "]", false);
    check(near(both, 0.4f) && periods(&in, 100).roll == both,
          "both together turn at the speed of one key, and the angle stays");
    host_input_key(&in, "[", true);
    check(turn_by_stick(&in, 1.0f, 20) == both, "inputs of two profiles that cancel out do not turn it");
    host_input_key(&in, "[", false);
    check(periods(&in, 100).roll == both, "nor change whether it is held");
    check(turn_by_key(&in, "\\", 1) < both && periods(&in, 100).roll == 0,
          "roll.center of a hold-off profile levels an angle the other one holds");

    const float left = turn_by_stick(&in, 1.0f, 20);
    host_input_pad_removed(&in, PAD_ID);
    check(near(left, 0.4f) && periods(&in, 100).roll == left,
          "the angle stays when the gamepad that turned it is unplugged beside the keyboard");

    start_roll(&in, "roll_max = 120\n[profile keyboard]\nroll_max = 60\n", true);
    check(near_tight(turn_by_stick(&in, 1.0f, 300), DEG(120)) && near_tight(periods(&in, 100).roll, DEG(120)),
          "the larger maximum bounds a kept angle");
    host_input_pad_removed(&in, PAD_ID);
    check(near_tight(period(&in).roll, DEG(60)) && near_tight(periods(&in, 100).roll, DEG(60)),
          "a kept angle of 120 becomes 60 at once when the profile with 120 goes away");
}

/** The settings roll_hold and roll.center in the bindings file. */
static void test_roll_hold_file(void) {
    HostConfig c;
    char reported[512];
    check(host_config_parse(&c, "[profile keyboard]\nroll_max = 90\n[profile second]\ndevice = gamepad\n", NULL) == 0 &&
              c.profiles[0].roll_hold && c.profiles[1].roll_hold && c.profiles[2].roll_hold &&
              binds(&c, 0, "roll.center", "key:\\") && binds(&c, 1, "layer.roll.center", "pad:dpleft"),
          "a file without the line gets roll hold and the default bindings of roll.center");
    check(host_config_parse(&c, "[profile keyboard]\nroll_hold = off\n", NULL) == 0 && !c.profiles[0].roll_hold &&
              c.profiles[1].roll_hold,
          "roll hold is set per profile");
    check(parse_reported(&c, "[profile keyboard]\nroll_hold = 1\n", reported, sizeof(reported)) == 1 &&
              ignored_lines(reported, 1, 2) && c.profiles[0].roll_hold,
          "an invalid roll_hold line is reported and ignored");
    check(parse_reported(&c, "[profile keyboard]\nroll_hold = off\nroll_hold = yes\n", reported, sizeof(reported)) ==
                  1 &&
              ignored_lines(reported, 1, 3) && !c.profiles[0].roll_hold,
          "after a valid line the valid value stays");
}

/** Starts input in the window mode with the bindings file text and no gamepad, and takes one sample. */
static void start_keyboard(HostInput* in, const char* text) {
    HostConfig c;
    check(host_config_parse(&c, text, NULL) == 0, "the test's bindings are valid");
    host_input_init(in, &c);
    host_input_set_live(in, true);
    period(in);
}

/** Returns whether s is at rest except for sample i of n of gesture at peak, on the Nunchuk too when hands is 2. */
static bool is_motion(const KpadHostSample* s, HostGesture gesture, double peak, uint32_t i, uint32_t n, int hands) {
    const double w = peak * wave(i, n);
    const bool sideways = gesture == HOST_GESTURE_LEFT || gesture == HOST_GESTURE_RIGHT;
    const float x = (float)(gesture == HOST_GESTURE_LEFT ? -w : gesture == HOST_GESTURE_RIGHT ? w : 0);
    const float z = (float)(sideways ? 0.75 * w : gesture == HOST_GESTURE_PULL ? -w : w);
    const float ex = hands == 2 ? x : 0;
    const float ez = hands == 2 ? z : 0;
    return near(s->acc[0], x) && s->acc[1] == -1.0f && near(s->acc[2], z) && near(s->ext_acc[0], ex) &&
           s->ext_acc[1] == -1.0f && near(s->ext_acc[2], ez) && s->roll == 0;
}

/** Returns whether s has the resting accelerations. */
static bool still(const KpadHostSample* s) {
    return s->acc[0] == 0 && s->acc[1] == -1.0f && s->acc[2] == 0 && s->ext_acc[0] == 0 && s->ext_acc[1] == -1.0f &&
           s->ext_acc[2] == 0;
}

/** Takes n samples and returns whether they are the whole of gesture with its default settings on both hands. */
static bool whole_motion(HostInput* in, HostGesture gesture) {
    const double peak = gesture == HOST_GESTURE_LEFT || gesture == HOST_GESTURE_RIGHT ? 2.6 : 2.0;
    bool good = true;
    for (uint32_t i = 0; i < 20u; i++) {
        const KpadHostSample s = period(in);
        good = is_motion(&s, gesture, peak, i, 20, 2) && good;
    }
    return good;
}

/** Takes n samples and returns whether all of them rest. */
static bool all_still(HostInput* in, int n) {
    bool good = true;
    for (int i = 0; i < n; i++) {
        const KpadHostSample s = period(in);
        good = still(&s) && good;
    }
    return good;
}

/** Presses and releases key between two samples of channel 1 and returns the first sample. */
static KpadHostSample tap(HostInput* in, const char* key) {
    host_input_key(in, key, true);
    const KpadHostSample s = period(in);
    host_input_key(in, key, false);
    return s;
}

/** Push, pull, left and right move both hands. */
static void test_both_hands(void) {
    static const struct {
        const char* name;
        HostGesture gesture;
    } moves[] = {{"push", HOST_GESTURE_PUSH},
                 {"pull", HOST_GESTURE_PULL},
                 {"left", HOST_GESTURE_LEFT},
                 {"right", HOST_GESTURE_RIGHT}};
    static const uint32_t lengths[] = {1, 2, 3, 12, 20, 21, 400};
    HostInput in;
    char text[256];
    for (size_t m = 0; m < sizeof(moves) / sizeof(moves[0]); m++) {
        for (size_t k = 0; k < sizeof(lengths) / sizeof(lengths[0]); k++) {
            for (int hands = 1; hands <= 2; hands++) {
                const uint32_t n = lengths[k];
                snprintf(text, sizeof(text),
                         "[profile keyboard]\nextension = %s\ngesture.%s = key:P\n[gestures]\n%s.samples = %u\n"
                         "%s.peak = 1.5\n",
                         hands == 2 ? "nunchuk" : "none", moves[m].name, moves[m].name, n, moves[m].name);
                start_keyboard(&in, text);
                check(all_still(&in, 5), "before a gesture the samples rest");
                host_input_key(&in, "P", true);
                bool good = true;
                bool wider = true;
                for (uint32_t i = 0; i < n; i++) {
                    const KpadHostSample s = period(&in);
                    good = is_motion(&s, moves[m].gesture, 1.5, i, n, hands) && good;
                    wider = fabsf(s.acc[0]) > fabsf(s.acc[2]) && wider;
                }
                check(good, hands == 2 ? "both hands move by the waveform in the same samples"
                                       : "without a Nunchuk the Remote alone moves");
                check(wider == (moves[m].gesture >= HOST_GESTURE_LEFT),
                      "left and right move more sideways than forward in every sample");
                check(all_still(&in, 30), "after it the samples rest, held or not");
            }
        }
    }
    host_input_init(&in, NULL);
    const HostGestureSetting* g = in.config.gestures;
    for (int i = HOST_GESTURE_PUSH; i <= HOST_GESTURE_RIGHT; i++)
        check(g[i].peak == (i >= HOST_GESTURE_LEFT ? 2.6f : 2.0f) && g[i].samples == 20u,
              "the default peaks and samples");
}

/** The other gestures keep their samples. */
static void test_other_gestures(void) {
    static const struct {
        const char* key;
        uint32_t samples;
    } others[] = {{"V", 20}, {"T", 20}, {"G", 45}, {"Tab", 30}};
    for (uint32_t k = 0; k < sizeof(others) / sizeof(others[0]); k++) {
        HostInput in;
        start_keyboard(&in, "");
        host_input_key(&in, others[k].key, true);
        bool good = true;
        for (uint32_t i = 0; i < others[k].samples; i++) {
            const KpadHostSample s = period(&in);
            const double once = sin(3.14159265358979 * (i + 0.5) / others[k].samples);
            const double turn = 2 * 3.14159265358979 * i * 0.01;
            const float down = (float)(k == 0 ? 2.0 * once : k == 2 ? 1.5 * sin(4 * turn) : 0);
            const float back = (float)(k == 1 ? -2.0 * once : 0);
            const float roll = (float)(k == 3 ? 0.8 * once : 0);
            good = good && near(s.acc[0], sinf(roll)) && near(s.acc[1], down - cosf(roll)) && near(s.acc[2], back) &&
                   s.ext_acc[0] == 0 && s.ext_acc[1] == -1.0f && s.ext_acc[2] == 0 && near(s.roll, roll);
        }
        check(good, "the other gestures give the samples they gave before");
        host_input_key(&in, others[k].key, false);
        check(all_still(&in, 3), "and end at rest");
    }
    HostInput in;
    start_keyboard(&in, "");
    host_input_key(&in, "R", true);
    host_input_key(&in, "V", true);
    period(&in);
    const KpadHostSample s = period(&in);
    check(s.acc[2] < -0.5f && s.ext_acc[2] < -0.5f && s.acc[1] > -0.8f && s.ext_acc[1] == -1.0f,
          "another gesture adds to a running pull, on the Remote alone");
}

/** Returns whether s is at rest except for sample i of a Nunchuk shake of peak and hz at 100 samples per second. */
static bool is_shake(const KpadHostSample* s, double peak, double hz, int i) {
    const double a = 2 * 3.14159265358979 * hz * i * 0.01;
    KpadHostSample rest = *s;
    memset(rest.ext_acc, 0, sizeof(rest.ext_acc));
    rest.ext_acc[1] = -1.0f;
    return is_rest(&rest, 0) && near(s->ext_acc[0], (float)(peak * sin(a))) &&
           near(s->ext_acc[1], (float)(peak * (0.775 + 0.175 * cos(2 * a)) - 1)) &&
           near(s->ext_acc[2], (float)(0.7 * peak * cos(a)));
}

/** The waveform of the Nunchuk shake, its start, its end and its settings. */
static void test_shake_wave(void) {
    static const struct {
        const char* text;
        double peak, hz;
    } cases[] = {{"", 2.0, 6.0}, {"[gestures]\nshake.peak = 1.2\nshake.hz = 2.5\nshake.samples = 3\n", 1.2, 2.5}};
    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        HostInput in;
        start_keyboard(&in, cases[k].text);
        for (int press = 0; press < 2; press++) {
            host_input_key(&in, "C", true);
            bool good = true;
            for (int i = 0; i < 53; i++) {
                const KpadHostSample s = period(&in);
                good = is_shake(&s, cases[k].peak, cases[k].hz, i) && good;
            }
            check(good, "held, the Nunchuk alone follows the waveform, each press from t = 0");
            host_input_key(&in, "C", false);
            const KpadHostSample s = period(&in);
            check(is_rest(&s, 0), "the first sample after the release is at rest");
        }
    }
    HostInput in;
    KpadHostSample s;
    start_keyboard(&in, "[profile keyboard]\nextension = none\n");
    host_input_key(&in, "C", true);
    check(all_still(&in, 40), "without a Nunchuk nothing moves");
    host_input_init(&in, NULL);
    check(host_input_set_script(&in, "0:ext=none,1:gesture=shake"), "a script shakes without a Nunchuk");
    bool rest = true;
    for (uint64_t i = 1; i <= 40; i++) {
        host_input_advance(&in, DT);
        host_input_script_sample(&in, i, 0, &s);
        rest = is_rest(&s, 0) && rest;
    }
    check(rest, "nor in a script");
}

/** At the defaults every held sample stays within the bounds of the shake waveform, whatever the sampling rate. */
static void test_shake_strength(void) {
    static const int rates[] = {60, 100, 200};
    for (size_t k = 0; k < sizeof(rates) / sizeof(rates[0]); k++) {
        HostInput in;
        start_keyboard(&in, "");
        host_input_key(&in, "C", true);
        const float peak = in.config.gestures[HOST_GESTURE_SHAKE].peak;
        bool strong = true, bounded = true;
        for (int i = 0; i < 2 * rates[k]; i++) {
            KpadHostSample s;
            host_input_advance(&in, 1.0f / (float)rates[k]);
            host_input_sample(&in, 0, &s);
            const float* e = s.ext_acc;
            const float up = e[1] + 1.0f;
            strong = strong && fabsf(e[0]) + fabsf(up) + fabsf(e[2]) >= (1.0f + 0.775f - 0.175f) * peak - EPS;
            bounded = bounded && fabsf(e[0]) <= peak + EPS && fabsf(e[2]) <= 0.7f * peak + EPS &&
                      up >= (0.775f - 0.175f) * peak - EPS && up <= (0.775f + 0.175f) * peak + EPS;
        }
        check(strong, "every held sample has at least the waveform's least sum over the three axes");
        check(bounded, "every axis stays within the waveform's range");
    }
}

/** Returns the gesture that a shove with the Nunchuk stick at (x, y) of a gamepad starts, HOST_GESTURE_COUNT for none.
 */
static HostGesture shoved(float x, float y) {
    HostInput in;
    start_pad(&in, NULL);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, x);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, -y);
    period(&in);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_EAST, true);
    const KpadHostSample s = period(&in);
    check(near(s.stick[0], x) && near(s.stick[1], y), "the stick keeps working as a stick");
    for (int g = 0; g < HOST_GESTURE_COUNT; g++)
        if (in.ch[0].fired_by[g] == 1 && in.ch[0].gestures_fired == 1)
            return (HostGesture)g;
    return HOST_GESTURE_COUNT;
}

/** The shove's direction. */
static void test_shove(void) {
    static const struct {
        float x, y;
        HostGesture gesture;
    } sticks[] = {
        {0, 0, HOST_GESTURE_PUSH},          {0.29f, 0, HOST_GESTURE_PUSH},     {0, -0.29f, HOST_GESTURE_PUSH},
        {-0.2f, -0.2f, HOST_GESTURE_PUSH},  {0.3f, 0, HOST_GESTURE_RIGHT},     {0.31f, 0, HOST_GESTURE_RIGHT},
        {-0.31f, 0, HOST_GESTURE_LEFT},     {0, -0.31f, HOST_GESTURE_PULL},    {0, 0.31f, HOST_GESTURE_PUSH},
        {-0.25f, -0.2f, HOST_GESTURE_LEFT}, {1, 0, HOST_GESTURE_RIGHT},        {-1, 0, HOST_GESTURE_LEFT},
        {0, 1, HOST_GESTURE_PUSH},          {0, -1, HOST_GESTURE_PULL},        {0.6f, -0.5f, HOST_GESTURE_RIGHT},
        {-0.6f, 0.5f, HOST_GESTURE_LEFT},   {0.5f, -0.6f, HOST_GESTURE_PULL},  {-0.5f, 0.6f, HOST_GESTURE_PUSH},
        {0.5f, 0.5f, HOST_GESTURE_PUSH},    {-0.5f, -0.5f, HOST_GESTURE_PULL},
    };
    for (size_t i = 0; i < sizeof(sticks) / sizeof(sticks[0]); i++)
        check(shoved(sticks[i].x, sticks[i].y) == sticks[i].gesture, "the stick chooses the shove's direction");

    HostInput in;
    start_keyboard(&in, "[gestures]\nright.peak = 3\nright.samples = 8\n");
    host_input_key(&in, "D", true);
    host_input_key(&in, "F", true);
    bool good = true;
    for (uint32_t i = 0; i < 8u; i++) {
        const KpadHostSample s = period(&in);
        good = is_motion(&s, HOST_GESTURE_RIGHT, 3, i, 8, 2) && good;
        host_input_key(&in, "D", false);
        host_input_key(&in, "S", true);
    }
    check(good, "with keys: the chosen gesture's settings, and its direction kept when the stick changes");
    check(all_still(&in, 5), "and nothing after it");

    start_pad(&in, NULL);
    period(&in);
    host_input_key(&in, "A", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, 0.5f);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_EAST, true);
    check(whole_motion(&in, HOST_GESTURE_LEFT), "the sticks of all devices count together");

    start_keyboard(&in, "[profile keyboard]\nextension = none\n");
    host_input_key(&in, "S", true);
    host_input_key(&in, "F", true);
    period(&in);
    check(in.ch[0].fired_by[HOST_GESTURE_PUSH] == 1, "without a Nunchuk there is no stick: a push");

    host_input_init(&in, NULL);
    check(host_input_set_script(&in, "10:stick=0/-1,10:gesture=shove,15:stick=1/0,15:release=shove,90:gesture=shove"),
          "a script takes shove");
    KpadHostSample s;
    good = true;
    for (uint32_t r = 0; r < 130u; r++) {
        host_input_advance(&in, DT);
        host_input_script_sample(&in, r, 0, &s);
        good = good && (r >= 10u && r < 30u    ? is_motion(&s, HOST_GESTURE_PULL, 2.0, r - 10u, 20, 2)
                        : r >= 90u && r < 110u ? is_motion(&s, HOST_GESTURE_RIGHT, 2.6, r - 90u, 20, 2)
                                               : still(&s));
    }
    check(good, "and shoves by its stick on both hands");
    host_input_init(&in, NULL);
    check(host_input_set_script(&in, "0:ext=none,0:stick=0/-1,1:gesture=shove"), "a script without a Nunchuk");
    host_input_script_sample(&in, 0, 0, &s);
    host_input_script_sample(&in, 1, 0, &s);
    check(is_motion(&s, HOST_GESTURE_PUSH, 2.0, 0, 20, 1), "a script without a Nunchuk pushes with the Remote");
    check(!host_input_set_script(&in, "10:gesture=flick"), "a script does not take the mouse flick");
}

/**
 * Takes the samples from first to 69 after the start of a motion of gesture with its default settings and returns
 * whether they are its waveform and then rest.
 */
static bool rest_of_interval(HostInput* in, HostGesture gesture, uint32_t first) {
    const double peak = gesture == HOST_GESTURE_LEFT || gesture == HOST_GESTURE_RIGHT ? 2.6 : 2.0;
    bool good = true;
    for (uint32_t i = first; i < 70u; i++) {
        const KpadHostSample s = period(in);
        good = (i < 20u ? is_motion(&s, gesture, peak, i, 20, 2) : still(&s)) && good;
    }
    return good;
}

/** A press at sample at after the start of a push starts then or, too early, 70 samples after that start. */
static void test_motion_interval(void) {
    static const uint32_t presses[] = {1, 10, 19, 20, 21, 40, 68, 69, 70, 71, 90};
    for (size_t k = 0; k < sizeof(presses) / sizeof(presses[0]); k++) {
        const uint32_t start = presses[k] < 70u ? 70u : presses[k];
        HostInput in;
        start_keyboard(&in, "[profile keyboard]\ngesture.push = key:P\n");
        bool good = true;
        for (uint32_t i = 0; i < start + 100u; i++) {
            const KpadHostSample s = i == 0 ? tap(&in, "P") : i == presses[k] ? tap(&in, "R") : period(&in);
            good = good && (i < 20u                         ? is_motion(&s, HOST_GESTURE_PUSH, 2.0, i, 20, 2)
                            : i >= start && i < start + 20u ? is_motion(&s, HOST_GESTURE_PULL, 2.0, i - start, 20, 2)
                                                            : still(&s));
        }
        check(good && in.ch[0].gestures_fired == 2,
              "the next motion starts at its press, but not before 70 samples from the last start");
    }

    HostInput in;
    start_keyboard(&in, "[profile keyboard]\ngesture.push = key:P\n[gestures]\npush.samples = 100\n");
    bool good = true;
    for (uint32_t i = 0; i < 100u; i++) {
        const KpadHostSample s = i == 0 ? tap(&in, "P") : i == 80u ? tap(&in, "R") : period(&in);
        good = is_motion(&s, HOST_GESTURE_PUSH, 2.0, i, 100, 2) && good;
    }
    check(good && whole_motion(&in, HOST_GESTURE_PULL), "after a motion longer than 70 the next starts at its end");
}

/** Presses that come too early, several at once, other gestures and disconnects. */
static void test_motion_queue(void) {
    static const char* const keys = "[profile keyboard]\ngesture.push = key:P\n";
    HostInput in;
    start_keyboard(&in, keys);
    tap(&in, "P");
    for (uint32_t i = 1; i < 70u; i++) {
        if (i == 5u || i == 9u || i == 50u)
            tap(&in, i == 5u ? "R" : i == 9u ? "Z" : "X");
        else
            period(&in);
    }
    check(whole_motion(&in, HOST_GESTURE_RIGHT), "of several early presses the last one runs");
    check(all_still(&in, 150) && in.ch[0].gestures_fired == 2 && in.ch[0].fired_by[HOST_GESTURE_PUSH] == 1 &&
              in.ch[0].fired_by[HOST_GESTURE_RIGHT] == 1,
          "once; the dropped ones are not counted");

    tap(&in, "P");
    host_input_key(&in, "S", true);
    tap(&in, "F");
    host_input_key(&in, "S", false);
    host_input_key(&in, "D", true);
    check(rest_of_interval(&in, HOST_GESTURE_PUSH, 2), "an early shove changes nothing yet");
    host_input_key(&in, "D", false);
    KpadHostSample s = tap(&in, "Z");
    check(is_motion(&s, HOST_GESTURE_PULL, 2.0, 0, 20, 2) && rest_of_interval(&in, HOST_GESTURE_PULL, 1),
          "a remembered shove keeps the direction of its press");
    check(whole_motion(&in, HOST_GESTURE_LEFT) && all_still(&in, 100),
          "a press in the sample a remembered motion starts in waits in its turn");

    static const struct {
        const char* keys[2];
        HostGesture gesture;
    } pairs[] = {{{"P", "F"}, HOST_GESTURE_PULL},
                 {{"R", "P"}, HOST_GESTURE_PUSH},
                 {{"Z", "R"}, HOST_GESTURE_PULL},
                 {{"X", "Z"}, HOST_GESTURE_LEFT}};
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        if (i == 0)
            host_input_key(&in, "S", true);
        host_input_key(&in, pairs[i].keys[0], true);
        host_input_key(&in, pairs[i].keys[1], true);
        check(whole_motion(&in, pairs[i].gesture) && all_still(&in, 150),
              "of two in one sample the first in order runs, the other is dropped; held, they run once");
        host_input_key(&in, pairs[i].keys[0], false);
        host_input_key(&in, pairs[i].keys[1], false);
        host_input_key(&in, "S", false);
        period(&in);
    }

    tap(&in, "P");
    for (uint32_t i = 1; i < 25u; i++)
        period(&in);
    const uint64_t downs = in.ch[0].fired_by[HOST_GESTURE_DOWN];
    s = tap(&in, "V");
    check(in.ch[0].fired_by[HOST_GESTURE_DOWN] == downs + 1u && s.acc[1] > -1.0f, "the other gestures are not delayed");
    for (int i = 0; i < 20; i++)
        period(&in);
    s = tap(&in, "V");
    check(s.acc[1] > -1.0f, "nor by each other");

    start_keyboard(&in, keys);
    tap(&in, "P");
    tap(&in, "R");
    host_input_advance(&in, DT);
    check(all_still(&in, 150), "a channel not sampled for a period (disconnected) forgets both motions");
    tap(&in, "P");
    host_input_advance(&in, DT);
    host_input_key(&in, "R", true);
    check(whole_motion(&in, HOST_GESTURE_PULL), "a press right after the reconnect starts at once");

    start_pad(&in, NULL);
    in.live = false;
    host_input_pad_button(&in, PAD_ID, HOST_PAD_EAST, true);
    period(&in);
    host_input_pad_removed(&in, PAD_ID);
    host_input_sample(&in, 0, &s);
    check(still(&s), "without a device the motion ends at once");
    host_input_pad_added(&in, PAD_ID);
    check(all_still(&in, 50), "and does not go on when it returns");
}

/** Moves the mouse to (x, y) in a window of 1600 x 1000 that the picture fills. */
static void mouse_to(HostInput* in, float x, float y) {
    host_input_mouse_move(in, x, y, 0, 0, 1600, 1000);
}

/** Starts the keyboard and mouse with the bindings text, puts the mouse at (800, 500) and lets it rest. */
static void start_mouse(HostInput* in, const char* text) {
    start_keyboard(in, text);
    mouse_to(in, 800, 500);
    for (int i = 0; i < 20; i++)
        period(in);
}

/** The mouse flick. */
static void test_flick(void) {
    static const struct {
        float x, y;
        int gesture;
    } sweeps[] = {{0, -100, HOST_GESTURE_PUSH},
                  {0, 100, HOST_GESTURE_PULL},
                  {-100, 0, HOST_GESTURE_LEFT},
                  {100, 0, HOST_GESTURE_RIGHT},
                  {60, -60, HOST_GESTURE_PUSH},
                  {-60, 60, HOST_GESTURE_PULL},
                  {81, 0, HOST_GESTURE_RIGHT},
                  {70, -50, HOST_GESTURE_RIGHT},
                  {79, 0, -1},
                  {0, 79, -1},
                  {-50, 50, -1}};
    HostInput in;
    for (size_t i = 0; i < sizeof(sweeps) / sizeof(sweeps[0]); i++) {
        start_mouse(&in, "");
        host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
        for (int k = 1; k <= 4; k++)
            mouse_to(&in, 800 + sweeps[i].x * (float)k / 4, 500 + sweeps[i].y * (float)k / 4);
        if (sweeps[i].gesture < 0)
            check(all_still(&in, 40), "under the distance nothing happens");
        else
            check(whole_motion(&in, (HostGesture)sweeps[i].gesture) && all_still(&in, 100),
                  "a quick movement gives one gesture in its direction");
    }

    start_mouse(&in, "");
    mouse_to(&in, 700, 500);
    mouse_to(&in, 800, 500);
    check(all_still(&in, 40), "without the flick input a movement is no gesture");
    mouse_to(&in, 740, 500);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 680, 500);
    check(all_still(&in, 1), "the movement counts from the press on");

    start_mouse(&in, "");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    bool rest = true;
    for (int i = 1; i <= 100; i++) {
        mouse_to(&in, 800 + 3.0f * (float)i, 500);
        rest = all_still(&in, 1) && rest;
    }
    check(rest, "a slow movement is no gesture");

    for (int late = 0; late < 2; late++) {
        start_mouse(&in, "");
        host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
        mouse_to(&in, 850, 500);
        rest = all_still(&in, 24 + late);
        mouse_to(&in, 900, 500);
        const KpadHostSample s = period(&in);
        check(rest && still(&s) == (late == 1), "the distance counts within 0.25 s, not later");
    }

    start_mouse(&in, "");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    for (int i = 1; i <= 60; i++) {
        mouse_to(&in, 800 - 40.0f * (float)i, 500);
        period(&in);
    }
    check(in.ch[0].gestures_fired == 1 && in.ch[0].fired_by[HOST_GESTURE_LEFT] == 1 && !in.ch[0].motion.waiting,
          "one sweep gives one gesture, also outside the picture");
    for (int i = 0; i < 10; i++)
        period(&in);
    mouse_to(&in, -1500, 500);
    period(&in);
    check(in.ch[0].gestures_fired == 1 && !in.ch[0].motion.waiting, "a rest under 0.12 s does not end the sweep");
    for (int i = 0; i < 11; i++)
        period(&in);
    mouse_to(&in, -1500, 400);
    check(whole_motion(&in, HOST_GESTURE_PUSH), "after a rest of 0.12 s the next one counts");

    start_mouse(&in, "");
    mouse_to(&in, 1200, 250);
    host_input_pad_added(&in, PAD_ID);
    KpadHostSample s = period(&in);
    check(s.pointer && near(s.pos[0], 0.5f) && near(s.pos[1], -0.5f), "the pointer before the press");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 400, 750);
    s = period(&in);
    check(s.pointer && near(s.pos[0], 0.5f) && near(s.pos[1], -0.5f), "held, the pointer keeps its position");
    mouse_to(&in, 400, 1200);
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    s = period(&in);
    check(s.pointer && near(s.pos[0], 0.5f), "also when the mouse leaves the picture and the window");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    s = period(&in);
    check(s.pointer && near(s.pos[0], 0.5f) && near(s.pos[1], -0.5f), "released, it waits for a mouse event");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    s = period(&in);
    check(s.pointer && near(s.pos[0], 0.5f), "a second press holds the same pointer");
    mouse_to(&in, 400, 750);
    s = period(&in);
    check(s.pointer && near(s.pos[0], -0.5f) && near(s.pos[1], 0.5f), "then it goes to the mouse");

    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    period(&in);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    const float before = period(&in).pos[0];
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 410, 750);
    check(before != -0.5f && period(&in).pos[0] == before, "a flick does not take the pointer from a stick");

    start_mouse(&in, "");
    mouse_to(&in, 800, 1100);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 800, 980);
    s = period(&in);
    check(!s.pointer && is_motion(&s, HOST_GESTURE_PUSH, 2.0, 0, 20, 2),
          "pressed with the pointer off, it stays off and the movement counts");

    start_mouse(&in, "");
    check(host_input_set_script(&in, "0:ptr=off"), "a script drives the channel");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1000, 500);
    host_input_script_sample(&in, 1, 0, &s);
    check(still(&s) && in.ch[0].gestures_fired == 0, "a script-driven channel takes no flick");
    host_input_set_script(&in, NULL);
    check(all_still(&in, 5), "nor later");

    start_mouse(&in, "[profile keyboard]\ngesture.flick = key:L\n");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1000, 500);
    check(all_still(&in, 40), "rebound, the default input does nothing");
    host_input_key(&in, "L", true);
    mouse_to(&in, 800, 500);
    check(whole_motion(&in, HOST_GESTURE_LEFT), "and the new one works");
    start_mouse(&in, "[profile keyboard]\ngesture.flick = none\n");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1000, 500);
    s = period(&in);
    check(still(&s) && near(s.pos[0], 0.25f), "with none there is no flick");
    start_mouse(&in, "[profile keyboard]\ngesture.flick = none\n[profile gamepad]\npointer = mouse\n"
                     "gesture.flick = key:L, pad:south\n");
    host_input_pad_added(&in, PAD_ID);
    host_input_key(&in, "L", true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    mouse_to(&in, 1000, 500);
    s = period(&in);
    check(still(&s) && near(s.pos[0], 0.25f), "a gamepad profile's flick never acts");

    start_mouse(&in, "");
    tap(&in, "R");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1000, 500);
    check(rest_of_interval(&in, HOST_GESTURE_PULL, 1) && whole_motion(&in, HOST_GESTURE_RIGHT),
          "a flick too early is remembered like a press");

    start_mouse(&in, "[profile keyboard]\ngesture.flick = key:L\n");
    host_input_key(&in, "L", true);
    mouse_to(&in, 10, 500);
    host_input_mouse_button(&in, HOST_MOUSE_LEFT, true);
    for (int i = 0; i < 100; i++)
        period(&in);
    const uint64_t fired = in.ch[0].gestures_fired;
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    mouse_to(&in, 1590, 500);
    check(all_still(&in, 80) && in.ch[0].gestures_fired == fired,
          "leaving the window at one edge and coming back at another is no movement");
    mouse_to(&in, 1490, 500);
    check(whole_motion(&in, HOST_GESTURE_LEFT), "the movement after it counts");
}

/** Lets 0.3 s pass and returns the last sample. */
static KpadHostSample pause_mouse(HostInput* in) {
    return periods(in, 30);
}

/** Starts both default profiles with a pad and the mouse at (800, 500), and moves the stick pointer to (0.1, 0). */
static void start_both(HostInput* in) {
    start_pad(in, NULL);
    mouse_to(in, 800, 500);
    host_input_pad_axis(in, PAD_ID, HOST_PAD_RIGHTX, 0.5f);
    periods(in, 10);
    host_input_pad_axis(in, PAD_ID, HOST_PAD_RIGHTX, 0);
    pause_mouse(in);
}

/** Returns whether the pointer is on at (x, y) in the next sample. */
static bool points_at(HostInput* in, float x, float y) {
    const KpadHostSample s = period(in);
    return s.pointer && near(s.pos[0], x) && near(s.pos[1], y);
}

/** What gives the mouse the pointer. */
static void test_mouse_takes(void) {
    static const float ways[][2] = {{50, 0}, {-50, 0}, {0, 50}, {0, -50}, {30, 40}, {-40, 30}};
    HostInput in;
    start_pad(&in, NULL);
    check(!period(&in).pointer, "no position, no pointer");
    mouse_to(&in, 1200, 250);
    check(points_at(&in, 0.5f, -0.5f), "before the stick is used a single position turns the pointer on");
    mouse_to(&in, 1201, 250);
    check(points_at(&in, 0.50125f, -0.5f), "and it follows without a threshold");

    start_both(&in);
    check(points_at(&in, 0.1f, 0), "the stick took the pointer");
    mouse_to(&in, 840, 500);
    check(points_at(&in, 0.1f, 0), "a movement of 0.04 leaves it there");
    pause_mouse(&in);
    mouse_to(&in, 840, 549);
    check(points_at(&in, 0.1f, 0), "one of 0.049 too");
    pause_mouse(&in);
    bool stays = true;
    for (int i = 1; i <= 40; i++) {
        mouse_to(&in, 840.0f - 10.0f * (float)i, 549);
        for (int k = 0; k < 7; k++)
            stays = points_at(&in, 0.1f, 0) && stays;
    }
    check(stays, "many of 0.01 at 0.07 s leave it there");
    pause_mouse(&in);
    for (int i = 0; i < 40; i++) {
        mouse_to(&in, i % 2 ? 440 : 480, 549);
        stays = points_at(&in, 0.1f, 0) && stays;
    }
    check(stays, "a wobble leaves it there");

    for (size_t i = 0; i < sizeof(ways) / sizeof(ways[0]); i++) {
        const float x = 800 + ways[i][0];
        const float y = 500 + ways[i][1];
        start_both(&in);
        mouse_to(&in, x, y);
        check(points_at(&in, x / 800 - 1, y / 500 - 1), "0.05 in one event gives it to the mouse where it is");
        start_both(&in);
        for (int k = 1; k <= 5; k++) {
            mouse_to(&in, 800 + ways[i][0] * (float)k / 5, 500 + ways[i][1] * (float)k / 5);
            check(k == 5 || points_at(&in, 0.1f, 0), "not before the sum reaches 0.05");
            periods(&in, k == 5 ? 1 : 4);
        }
        check(points_at(&in, x / 800 - 1, y / 500 - 1), "0.05 in several events within 0.25 s gives it too");
    }

    for (int late = 0; late < 2; late++) {
        start_both(&in);
        mouse_to(&in, 830, 500);
        periods(&in, 24 + late);
        mouse_to(&in, 860, 500);
        check(points_at(&in, late ? 0.1f : 0.075f, 0), "the movement counts within 0.25 s, not later");
    }

    start_both(&in);
    mouse_to(&in, 800, 1020);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.5f);
    period(&in);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    check(pause_mouse(&in).pointer, "the stick has it again, the mouse outside the picture");
    mouse_to(&in, 840, 1020);
    check(period(&in).pointer, "0.04 outside the picture leaves it with the stick");
    pause_mouse(&in);
    mouse_to(&in, 890, 1020);
    check(!period(&in).pointer, "0.05 outside the picture takes it, and it is off");

    start_both(&in);
    mouse_to(&in, 900, 500);
    check(points_at(&in, 0.125f, 0), "the mouse has it");
    mouse_to(&in, 900, 1001);
    check(!period(&in).pointer, "leaving the picture turns the mouse's pointer off, the stick does not get it");
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    check(!period(&in).pointer, "nor when it leaves the window");
}

/** What leaves the pointer with the stick, and how the stick takes it back. */
static void test_stick_keeps(void) {
    HostInput in;
    start_pad(&in, NULL);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.5f);
    periods(&in, 10);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    mouse_to(&in, 100, 900);
    check(points_at(&in, 0.1f, 0), "the first position known leaves the pointer with the stick");
    mouse_to(&in, 100, 900);
    mouse_to(&in, 100, 900);
    check(points_at(&in, 0.1f, 0), "so does a repeated position");
    host_input_mouse_button(&in, HOST_MOUSE_LEFT, true);
    check(points_at(&in, 0.1f, 0), "and a mouse button");
    host_input_mouse_button(&in, HOST_MOUSE_LEFT, false);
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    check(points_at(&in, 0.1f, 0), "and the mouse leaving the window");
    mouse_to(&in, 1500, 100);
    check(points_at(&in, 0.1f, 0), "and coming back elsewhere");
    pause_mouse(&in);
    mouse_to(&in, 1540, 100);
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    mouse_to(&in, 1540, 100);
    mouse_to(&in, 1580, 100);
    check(points_at(&in, 0.1f, 0), "movements before and after an absence do not add up");

    start_both(&in);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, 0.5f);
    host_input_key(&in, "W", true);
    const KpadHostSample before = period(&in);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, 0);
    host_input_key(&in, "W", false);
    host_input_mouse_move(&in, -1.0f, -1.0f, 0, 0, 0, 0);
    check(points_at(&in, before.pos[0], before.pos[1]), "the input taken away leaves the stick pointer on");
    mouse_to(&in, 800, 500);
    check(before.pointer && points_at(&in, before.pos[0], before.pos[1]), "and given back, at its place");

    start_both(&in);
    mouse_to(&in, 1200, 500);
    check(points_at(&in, 0.5f, 0), "the mouse has it");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.5f);
    check(points_at(&in, 0.11f, 0), "the stick takes it back with its next movement");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    mouse_to(&in, 1201, 500);
    check(points_at(&in, 0.11f, 0), "and a small movement right after does not take it again");
    mouse_to(&in, 800, 500);
    check(points_at(&in, 0, 0), "a real one does");
    mouse_to(&in, 1200, 500);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, true);
    check(points_at(&in, 0, 0), "recenter takes it back, at the centre");

    start_both(&in);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1200, 500);
    check(points_at(&in, 0.1f, 0) && in.ch[0].fired_by[HOST_GESTURE_RIGHT] == 1,
          "a flick with the stick in possession leaves the pointer there");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    mouse_to(&in, 1201, 500);
    check(points_at(&in, 0.1f, 0), "also after its release");
    mouse_to(&in, 1300, 500);
    check(points_at(&in, 0.625f, 0), "until the mouse really moves");
}

/** Replaces the configuration of in by the bindings file text. */
static void set_text(HostInput* in, const char* text) {
    HostConfig c;
    check(host_config_parse(&c, text, NULL) == 0, "the new configuration is valid");
    host_input_set_config(in, &c);
}

/** Every kind of setting acts from the next sample. */
static void test_set_config_acts(void) {
    HostInput in;
    start_pad(&in, NULL);
    period(&in);
    set_text(&in,
             "[profile keyboard]\na = key:J\n[profile gamepad]\npointer_speed = 2\nrumble = off\nroll = pad:leftx\n"
             "roll_hold = off\n[gestures]\npush.peak = 3\npush.samples = 10\n");
    check(in.pads[0].connected, "the pads stay");
    host_input_key(&in, "Space", true);
    check(period(&in).buttons == 0, "the old binding is gone");
    host_input_key(&in, "J", true);
    check(period(&in).buttons == 0x0800u, "the new one acts");
    host_input_key(&in, "J", false);
    host_input_key(&in, "Space", false);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    check(points_at(&in, 0.04f, 0), "the pointer speed");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    host_input_set_motor(&in, 0, true);
    check(!host_input_pad_rumble(&in, 0), "rumble off");
    set_text(&in, "");
    check(host_input_pad_rumble(&in, 0), "rumble on, the motor kept running");
    set_text(&in,
             "[profile gamepad]\nroll = pad:leftx\nroll_hold = off\n[gestures]\npush.peak = 3\npush.samples = 10\n");
    host_input_key(&in, "F", true);
    KpadHostSample s = period(&in);
    check(is_motion(&s, HOST_GESTURE_PUSH, 3.0, 0, 10, 2), "the settings of a gesture");
    host_input_key(&in, "F", false);
    periods(&in, 20);
    check(near(turn_by_stick(&in, 1.0f, 1), HALF_PI) && period(&in).roll < HALF_PI,
          "with roll hold off the stick sets the angle and it returns");
    set_text(&in, "");
    turn_by_key(&in, "]", 20);
    const float kept = period(&in).roll;
    check(kept > 0.3f && periods(&in, 20).roll == kept, "with it on the angle stays");
    set_text(&in, "[profile keyboard]\nroll_max = 10\n[profile gamepad]\nroll_max = 5\n");
    check(near(period(&in).roll, DEG(10)), "a smaller roll maximum brings a held angle to it");

    start_pad(&in, NULL);
    mouse_to(&in, 1200, 500);
    period(&in);
    set_text(&in, "[profile keyboard]\npointer = none\n");
    check(!period(&in).pointer && !host_input_mouse_pointer(&in, 0), "the pointer source: the mouse is none now");
    uint32_t type = 99;
    set_text(&in, "[profile gamepad]\nextension = none\n");
    check(host_input_presence(&in, 0, &type) && type == KPAD_DEV_CORE, "the extension of the active profile");
    set_text(&in, "[active]\n1 = keyboard\n");
    check(strcmp(host_input_active_name(&in, 0), "keyboard") == 0, "the active profile");
}

/** What outlives a new configuration, and what does not. */
static void test_set_config_keeps(void) {
    HostInput in;
    start_both(&in);
    turn_by_key(&in, "]", 20);
    const float angle = period(&in).roll;
    set_text(&in, "[profile other]\ndevice = keyboard\nchannel = 2\n[profile keyboard]\na = key:J\n"
                  "[profile gamepad]\npointer = lstick\n");
    KpadHostSample s = period(&in);
    check(angle > 0.3f && s.roll == angle && periods(&in, 50).roll == angle, "a held angle stays held");
    check(s.pointer && near(s.pos[0], 0.1f) && s.pos[1] == 0, "the stick pointer stays, on another stick too");
    mouse_to(&in, 840, 500);
    check(points_at(&in, 0.1f, 0), "and the stick still has the pointer");
    pause_mouse(&in);
    mouse_to(&in, 1200, 500);
    check(points_at(&in, 0.5f, 0), "the mouse has it");
    set_text(&in, "");
    check(points_at(&in, 0.5f, 0), "the pointer's age stays: the mouse still has it");
    set_text(&in, "[profile keyboard]\npointer = none\n");
    check(points_at(&in, 0.1f, 0), "without the mouse it is the stick's again, at its place");

    start_both(&in);
    set_text(&in, "[profile gamepad]\npointer = mouse\n");
    check(points_at(&in, 0, 0), "mouse as the only source has the pointer at once");
    set_text(&in, "[profile keyboard]\npointer = none\n");
    check(!period(&in).pointer, "a source that is newly a stick is unused, its old pointer is gone");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    check(points_at(&in, 0.02f, 0), "and starts at the centre");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);

    set_text(&in, "[profile keyboard]\npointer = none\n[profile gamepad]\npointer = mouse\n");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, true);
    period(&in);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSTICK, false);
    set_text(&in, "[profile keyboard]\npointer = none\n");
    check(!period(&in).pointer, "also when recenter was pressed with the mouse as its source");

    start_both(&in);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, -0.5f);
    periods(&in, 5);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, 0);
    HostConfig swapped;
    host_config_defaults(&swapped);
    const HostProfile first = swapped.profiles[0];
    swapped.profiles[0] = swapped.profiles[1];
    swapped.profiles[1] = first;
    host_input_set_config(&in, &swapped);
    check(points_at(&in, 0.1f, -0.05f), "the stick pointer follows the profile's name, on both axes");

    start_both(&in);
    set_text(&in, "[profile keyboard]\npointer = none\n[profile gamepad]\nchannel = 2\n[profile renamed]\n"
                  "device = gamepad\n");
    check(!period(&in).pointer, "a profile of another name does not get the stick pointer");

    start_pad(&in, NULL);
    period(&in);
    tap(&in, "R");
    set_text(&in, "[profile keyboard]\na = key:J\n");
    bool runs = true;
    for (uint32_t i = 1; i < 20u; i++) {
        s = period(&in);
        runs = is_motion(&s, HOST_GESTURE_PULL, 2.0, i, 20, 2) && runs;
    }
    check(runs, "a running gesture goes on");
    s = tap(&in, "Z");
    runs = still(&s);
    set_text(&in, "");
    runs = all_still(&in, 49) && runs;
    check(runs && whole_motion(&in, HOST_GESTURE_LEFT), "the 70 samples and a waiting gesture stay");
    check(in.ch[0].gestures_fired == 2, "the counters stay");
}

/** Flicks and inputs held at the call, and run-time state in the new configuration. */
static void test_set_config_held(void) {
    HostInput in;
    start_mouse(&in, "");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1200, 500);
    check(points_at(&in, 0, 0), "a flick holds the pointer");
    set_text(&in, "[profile keyboard]\ngesture.flick = none\n");
    check(points_at(&in, 0.5f, 0), "it ends");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    set_text(&in, "");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 800, 500);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    check(points_at(&in, 0.5f, 0), "a released flick waits for a mouse event");
    set_text(&in, "");
    check(points_at(&in, 0, 0), "and ends too");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1200, 500);
    set_text(&in, "");
    mouse_to(&in, 400, 500);
    check(points_at(&in, 0.5f, 0), "its input still held is a new flick from the mouse's present position");

    start_pad(&in, NULL);
    host_input_key(&in, "F", true);
    host_input_key(&in, "J", true);
    host_input_key(&in, "Backspace", true);
    check(whole_motion(&in, HOST_GESTURE_PUSH) && all_still(&in, 60), "a held key gives one push");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    periods(&in, 20);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    set_text(&in, "[profile keyboard]\ngesture.shove = none\ngesture.pull = key:F\nb = key:J\n"
                  "[profile gamepad]\npointer.recenter = pad:rstick, key:Backspace\n");
    KpadHostSample s = period(&in);
    check(is_motion(&s, HOST_GESTURE_PULL, 2.0, 0, 20, 2) && s.buttons == 0x0400u,
          "a held input is pressed at the call, with its new meaning");
    check(s.pointer && s.pos[0] == 0, "recenter too");
    periods(&in, 80);
    set_text(&in, "[profile keyboard]\ngesture.pull = key:F\ngesture.shove = none\n");
    check(whole_motion(&in, HOST_GESTURE_PULL) && all_still(&in, 80), "with the same meaning too, and once");

    start_pad(&in, NULL);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    const bool base = (period(&in).buttons & 0x0800u) != 0;
    HostConfig copy = in.config;
    host_input_set_config(&in, &copy);
    check(base && !(period(&in).buttons & 0x0800u) && held_gestures(&in) != 0,
          "a button held with the layer is pressed under the layer at the call");

    set_text(&in, "[profile gamepad]\npointer.recenter = pad:south\n");
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, false);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, false);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    period(&in);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 1.0f);
    const bool away = points_at(&in, 0.02f, 0);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0);
    copy = in.config;
    host_input_set_config(&in, &copy);
    check(away && points_at(&in, 0, 0), "a held recenter is pressed again, also with a used configuration");

    start_pad(&in, NULL);
    check(host_input_set_script(&in, "1:gesture=push"), "a script holds a gesture");
    for (int i = 0; i < 80; i++)
        host_input_script_sample(&in, 1, 0, &s);
    set_text(&in, "");
    host_input_script_sample(&in, 1, 0, &s);
    check(still(&s) && in.ch[0].gestures_fired == 1, "the script's held gesture is no new press");

    start_both(&in);
    host_input_key(&in, "Space", true);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    period(&in);
    HostConfig used = in.config;
    used.profiles[0].layer.was_on = true;
    for (uint32_t i = 0; i < used.profiles[0].bind_count; i++)
        used.profiles[0].binds[i].was_on = used.profiles[0].binds[i].under_layer = true;
    start_pad(&in, NULL);
    mouse_to(&in, 1200, 500);
    host_input_set_config(&in, &used);
    s = period(&in);
    check(s.buttons == 0 && s.pointer && near(s.pos[0], 0.5f), "run-time state in the new configuration is ignored");
    host_input_key(&in, "F", true);
    s = period(&in);
    check(is_motion(&s, HOST_GESTURE_PUSH, 2.0, 0, 20, 2), "and its presses are forgotten");
}

/** Returns the pitch of channel 1. */
static float pitch_of(const HostInput* in) {
    return in->ch[0].angles[HOST_PITCH].value;
}

/** Returns whether the channel's roll and pitch are r and p, and the sample's roll and gravity follow them. */
static bool turned(const HostInput* in, const KpadHostSample* s, float r, float p) {
    return near_tight(s->roll, r) && near_tight(pitch_of(in), p) && near_tight(s->acc[0], sinf(r) * cosf(p)) &&
           near_tight(s->acc[1], -cosf(r) * cosf(p)) && near_tight(s->acc[2], -sinf(p));
}

/** Runs one period and returns whether the hand is at roll r and pitch p, in degrees. */
static bool at(HostInput* in, float r, float p) {
    const KpadHostSample s = period(in);
    return turned(in, &s, DEG(r), DEG(p));
}

/** Holds key for n periods and releases it; returns the pitch at the release. */
static float pitch_by_key(HostInput* in, const char* key, int n) {
    turn_by_key(in, key, n);
    return pitch_of(in);
}

/** Deflects the left stick y by axis, up positive, for n periods and lets it go; returns the pitch at the release. */
static float pitch_by_stick(HostInput* in, float axis, int n) {
    host_input_pad_axis(in, PAD_ID, HOST_PAD_LEFTY, -axis);
    periods(in, n);
    host_input_pad_axis(in, PAD_ID, HOST_PAD_LEFTY, 0);
    return pitch_of(in);
}

/**
 * Starts as start_roll, with the left stick y as the pitch axis, the keys I and K as pitch.up and pitch.down, and more
 * lines for the gamepad and the keyboard profile.
 */
static void start_pitch(HostInput* in, const char* pad_lines, const char* keyboard_lines, bool pad) {
    char text[512];
    snprintf(text, sizeof(text), "pitch = pad:lefty\n%s[profile keyboard]\npitch.up = key:I\npitch.down = key:K\n%s",
             pad_lines, keyboard_lines);
    start_roll(in, text, pad);
    period(in);
}

/** The acceleration at a roll and a pitch, from the script. */
static void test_pitch_acc(void) {
    static const float angles[][2] = {{0, 45}, {0, -45}, {30, 60}, {90, 45}, {0, 90}, {180, 45}, {-70, -20}};
    char text[128];
    HostInput in;
    KpadHostSample s, level;
    host_input_init(&in, NULL);
    host_input_advance(&in, DT);
    for (size_t i = 0; i < sizeof(angles) / sizeof(angles[0]); i++) {
        const float r = DEG(angles[i][0]), p = DEG(angles[i][1]);
        snprintf(text, sizeof(text), "0:ptr=0.25/-0.5,0:roll=%.9g", (double)r);
        check(host_input_set_script(&in, text), "a script with a roll");
        host_input_script_sample(&in, 1, 0, &level);
        snprintf(text, sizeof(text), "0:ptr=0.25/-0.5,0:roll=%.9g,0:pitch=%.9g", (double)r, (double)p);
        check(host_input_set_script(&in, text), "a script with a roll and a pitch");
        for (uint64_t retrace = 1; retrace < 1000; retrace += 333) {
            host_input_script_sample(&in, retrace, 0, &s);
            check(near_tight(s.acc[0], sinf(r) * cosf(p)) && near_tight(s.acc[1], -cosf(r) * cosf(p)) &&
                      near_tight(s.acc[2], -sinf(p)),
                  "acc follows the roll and the pitch, and stays");
        }
        memcpy(s.acc, level.acc, sizeof(s.acc));
        check(memcmp(&s, &level, sizeof(s)) == 0, "the pitch changes nothing but acc");
    }
    check(host_input_set_script(&in, "0:roll=0.5,0:pitch=0"), "a script with a pitch of 0");
    host_input_script_sample(&in, 1, 0, &s);
    const float expected[3] = {sinf(0.5f), -1.0f + (1.0f - cosf(0.5f)), 0.0f};
    check(memcmp(s.acc, expected, sizeof(expected)) == 0, "at pitch 0 acc is as before bit for bit, z +0");
    check(host_input_set_script(&in, "0:pitch=0"), "a script with a pitch of 0 alone");
    host_input_script_sample(&in, 1, 0, &s);
    check(is_rest(&s, 0), "level is the rest sample bit for bit");

    check(host_input_set_script(&in, "5:pitch=0.5,20:pitch=-0.25"), "a script with two pitches");
    host_input_script_sample(&in, 4, 0, &s);
    check(is_rest(&s, 0), "the pitch is 0 before its first item");
    host_input_script_sample(&in, 19, 0, &s);
    check(near_tight(s.acc[1], -cosf(0.5f)) && near_tight(s.acc[2], -sinf(0.5f)) && s.roll == 0,
          "pitch=0.5 by the formula");
    host_input_script_sample(&in, 20, 0, &s);
    check(near_tight(s.acc[2], sinf(0.25f)), "a later item replaces it");
    check(host_input_set_script(&in, "0:pitch=1.5708,1:pitch=-1.5708"), "the limits of the item");
    static const char* const bad[] = {"0:pitch=1.6", "0:pitch=-1.6", "0:pitch=up", "0:pitch=", "0:pitch=nan"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        check(!host_input_set_script(&in, bad[i]), "a pitch out of range or no number makes the script invalid");
}

/** A twist at a pitch adds as at level. */
static void test_pitch_gestures(void) {
    HostInput in;
    start_pitch(&in, "", "", false);
    host_input_key(&in, "Left Ctrl", true);
    host_input_mouse_way(&in, 0, -DEG(60) / DEG(225) * 1000.0f, 1000);
    host_input_key(&in, "Left Ctrl", false);
    check(at(&in, 0, 60), "a pitch of 60 degrees");
    host_input_key(&in, "Tab", true);
    float top = 0;
    bool same = true;
    for (int i = 0; i < 30; i++) {
        const KpadHostSample s = period(&in);
        same = turned(&in, &s, s.roll, DEG(60)) && same;
        top = fmaxf(top, s.roll);
    }
    host_input_key(&in, "Tab", false);
    check(same && top > 0.7f && at(&in, 0, 60), "a twist turns the roll and leaves the pitch");
}

/** Turning the pitch, its limit and its dead zones. */
static void test_pitch_turn(void) {
    HostInput in;
    start_pitch(&in, "", "", true);
    const float up = pitch_by_key(&in, "I", 20);
    KpadHostSample s = periods(&in, 1000);
    check(near(up, 0.4f) && turned(&in, &s, 0, up) && pitch_of(&in) == up, "pitch.up raises the front and it stays");
    check(near(pitch_by_key(&in, "K", 30), -0.2f), "pitch.down lowers it");
    check(near(pitch_by_stick(&in, 1.0f, 20), 0.2f), "the stick up raises it at the speed of a key");
    const float half = pitch_by_stick(&in, 0.5f, 10);
    check(half > 0.2f && half < 0.4f - EPS && pitch_by_stick(&in, 0.15f, 500) == half,
          "half deflection turns slower, the dead zone not at all");
    host_input_key(&in, "I", true);
    check(pitch_by_key(&in, "K", 100) == half, "opposite keys leave it alone");
    host_input_key(&in, "I", false);

    static const struct {
        const char* max;
        float limit;
    } limits[] = {{"", 90}, {"roll_max = 180\n", 90}, {"roll_max = 45\n", 45}};
    for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
        char keyboard[64], pad[64];
        snprintf(keyboard, sizeof(keyboard), "%s", limits[i].max);
        start_pitch(&in, limits[i].max, keyboard, true);
        check(near_tight(pitch_by_key(&in, "I", 300), DEG(limits[i].limit)) &&
                  near_tight(pitch_by_stick(&in, -1.0f, 400), -DEG(limits[i].limit)),
              "the pitch stops at the roll maximum or 90 degrees");
        snprintf(pad, sizeof(pad), "%sroll_hold = off\n", limits[i].max);
        snprintf(keyboard, sizeof(keyboard), "%sroll_hold = off\n", limits[i].max);
        start_pitch(&in, pad, keyboard, true);
        check(near_tight(pitch_by_stick(&in, 0.5f, 1), DEG(limits[i].limit / 2)) &&
                  near_tight(pitch_by_stick(&in, -1.0f, 1), -DEG(limits[i].limit)),
              "without hold a stick sets the pitch, half deflection half the limit");
        periods(&in, 60);
        check(pitch_of(&in) == 0 && pitch_by_stick(&in, 0.05f, 5) == 0, "and it returns; the dead zone sets nothing");
        check(near(pitch_by_key(&in, "I", 10), 0.2f), "a key turns it");
        periods(&in, 10);
        check(pitch_of(&in) == 0, "and released it returns");
    }
}

/** One stick for both angles, and the other axis's binding. */
static void test_pitch_one_stick(void) {
    static const struct {
        float x, y;
        bool roll, pitch;
    } pushes[] = {{1.0f, 0.3f, true, false},  {0.3f, 1.0f, false, true},  {0.7f, 0.7f, true, true},
                  {-1.0f, 0.3f, true, false}, {0.3f, -1.0f, false, true}, {1.0f, 0.5f, true, true},
                  {0.5f, 1.0f, true, true},   {1.0f, 0.49f, true, false}};
    HostInput in;
    for (int hold = 0; hold < 2; hold++)
        for (size_t i = 0; i < sizeof(pushes) / sizeof(pushes[0]); i++) {
            start_pitch(&in, hold ? "" : "roll_hold = off\n", "", true);
            host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, pushes[i].x);
            host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, -pushes[i].y);
            const float roll = periods(&in, 5).roll;
            check((roll != 0) == pushes[i].roll && (pitch_of(&in) != 0) == pushes[i].pitch && roll * pushes[i].x >= 0 &&
                      pitch_of(&in) * pushes[i].y >= 0,
                  "the smaller deflection of one stick counts from half of the larger one on");
        }
    start_roll(&in, "", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0.4f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, 1.0f);
    check(periods(&in, 5).roll > 0 && pitch_of(&in) == 0, "an axis that turns nothing takes nothing away");
    start_roll(&in, "pitch = pad:righty\n", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0.4f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, -1.0f);
    check(periods(&in, 5).roll > 0 && pitch_of(&in) > 0, "two sticks do not disturb each other");
    start_roll(&in, "[profile second]\ndevice = gamepad\npitch = pad:lefty\n", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0.4f);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, -1.0f);
    check(periods(&in, 5).roll == 0 && pitch_of(&in) > 0, "the rule holds for one stick bound in two profiles");
}

/** Each angle for itself, and roll.center for both. */
static void test_pitch_independent(void) {
    HostInput in;
    start_pitch(&in, "", "", true);
    const float pitch = pitch_by_key(&in, "I", 30);
    const float roll = turn_by_key(&in, "]", 30);
    check(near(roll, 0.6f) && pitch_of(&in) == pitch, "turning the roll leaves a held pitch alone");
    pitch_by_key(&in, "K", 5);
    check(period(&in).roll == roll && near(pitch_of(&in), 0.5f), "and the other way round");
    turn_by_key(&in, "\\", 1);
    check(near(period(&in).roll, 0.48f) && near(pitch_of(&in), 0.38f), "roll.center starts the return of both");
    const float kept = pitch_by_key(&in, "I", 2);
    check(near(kept, 0.42f) && periods(&in, 50).roll == 0 && pitch_of(&in) == kept,
          "turning the pitch ends its own return only");
    turn_by_key(&in, "\\", 1);
    periods(&in, 50);
    check(pitch_of(&in) == 0, "roll.center levels the pitch alone too");
    pitch_by_key(&in, "I", 30);
    turn_by_key(&in, "]", 30);
    turn_by_key(&in, "\\", 1);
    const float taken = turn_by_key(&in, "]", 1);
    periods(&in, 50);
    check(period(&in).roll == taken && pitch_of(&in) == 0, "turning the roll ends its own return only");

    static const char* const none[] = {"layer.pitch = none\n", "layer.roll = none\n",
                                       "layer.roll = none\nlayer.pitch = none\n"};
    for (int i = 0; i < 3; i++) {
        HostConfig c;
        char text[128];
        snprintf(text, sizeof(text), "[profile gamepad]\n%s", none[i]);
        check(host_config_parse(&c, text, NULL) == 0, "the layered axes can be removed");
        start_pad(&in, &c);
        host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
        host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTX, 0.8f);
        host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, -0.8f);
        const KpadHostSample s = periods(&in, 10);
        check((s.roll > 0) == (i == 0) && (pitch_of(&in) > 0) == (i == 1) && s.pointer == (i == 2),
              "only without both layered axes the stick moves its pointer under the layer");
    }
}

/** The default layer turns the pitch with the right stick y. */
static void test_pitch_layer(void) {
    HostInput in;
    start_pad(&in, NULL);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, -0.5f);
    KpadHostSample s = periods(&in, 10);
    check(s.pointer && near(s.pos[1], -0.1f) && turned(&in, &s, 0, 0), "alone the right stick y moves the pointer");
    const float y = s.pos[1];
    host_input_pad_button(&in, PAD_ID, HOST_PAD_RSHOULDER, true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, -1.0f);
    s = periods(&in, 20);
    check(near(pitch_of(&in), 0.4f) && s.roll == 0 && s.pointer && s.pos[1] == y,
          "under the layer up raises the front end and the pointer stays");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, 1.0f);
    periods(&in, 40);
    check(near(pitch_of(&in), -0.4f), "and down lowers it");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_RIGHTY, 0);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_DPLEFT, true);
    periods(&in, 40);
    check(pitch_of(&in) == 0, "D-pad left under the layer levels the pitch");
}

/** What levels the pitch at once, what keeps it and what bounds it. */
static void test_pitch_reset(void) {
    HostInput in;
    start_pitch(&in, "", "", false);
    pitch_by_key(&in, "I", 30);
    turn_by_key(&in, "]", 30);
    host_input_advance(&in, DT);
    check(at(&in, 0, 0), "both angles are 0 after the game disconnected the channel");
    pitch_by_key(&in, "I", 30);
    turn_by_key(&in, "]", 30);
    host_input_set_live(&in, false);
    host_input_set_live(&in, true);
    check(at(&in, 0, 0), "and after live input started again");

    start_pitch(&in, "", "channel = 2\n", true);
    pitch_by_stick(&in, 1.0f, 30);
    host_input_pad_removed(&in, PAD_ID);
    KpadHostSample s = period(&in);
    check(pitch_of(&in) == 0 && s.acc[2] == 0, "and after the device went away");

    start_pitch(&in, "roll_max = 80\n", "", true);
    host_input_key(&in, "I", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, -1.0f);
    periods(&in, 30);
    host_input_key(&in, "I", false);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTY, 0);
    const float held = pitch_of(&in);
    host_input_mouse_move(&in, -1.0f, -1.0f, 0, 0, 0, 0);
    periods(&in, 100);
    check(near(held, 0.6f) && pitch_of(&in) == held, "every input released at once keeps the pitch");
    set_text(&in, "[profile keyboard]\na = key:J\n");
    periods(&in, 50);
    check(pitch_of(&in) == held, "and so does a replaced configuration");
    set_text(&in, "[profile keyboard]\nroll_max = 20\n[profile gamepad]\nroll_max = 30\n");
    period(&in);
    check(near_tight(pitch_of(&in), DEG(30)), "a smaller roll maximum brings the pitch to it");
    host_input_pad_removed(&in, PAD_ID);
    period(&in);
    check(near_tight(pitch_of(&in), DEG(20)), "also when the profile with the larger one goes away");
}

/** Several profiles on one channel, for the pitch. */
static void test_pitch_profiles(void) {
    HostInput in;
    start_pitch(&in, "roll_hold = off\n", "", true);
    host_input_key(&in, "I", true);
    check(near_tight(pitch_by_stick(&in, -0.5f, 10), DEG(-45)), "a stick with hold off sets the pitch over a key");
    host_input_key(&in, "I", false);
    periods(&in, 100);
    check(pitch_of(&in) == 0, "released, it returns");
    const float kept = pitch_by_key(&in, "I", 20);
    periods(&in, 100);
    check(near(kept, 0.4f) && pitch_of(&in) == kept, "after a turn by the hold-on profile it stays");
    pitch_by_stick(&in, 0.5f, 10);
    periods(&in, 100);
    check(pitch_of(&in) == 0, "a hold-off stick deflected and released after it returns the pitch");

    start_pitch(&in, "", "roll_hold = off\n", true);
    pitch_by_stick(&in, 1.0f, 20);
    pitch_by_key(&in, "I", 10);
    periods(&in, 100);
    check(pitch_of(&in) == 0, "after a turn by the hold-off profile alone it returns");
    host_input_key(&in, "I", true);
    const float both = pitch_by_stick(&in, 1.0f, 20);
    host_input_key(&in, "I", false);
    periods(&in, 100);
    check(near(both, 0.4f) && pitch_of(&in) == both, "both together turn at the speed of one key, and it stays");
    host_input_key(&in, "K", true);
    pitch_by_stick(&in, 1.0f, 20);
    host_input_key(&in, "K", false);
    periods(&in, 50);
    check(pitch_of(&in) == both, "inputs that cancel out change nothing");
    turn_by_key(&in, "\\", 1);
    periods(&in, 50);
    check(pitch_of(&in) == 0, "roll.center of a hold-off profile levels a held pitch");
    const float left = pitch_by_stick(&in, 1.0f, 20);
    host_input_pad_removed(&in, PAD_ID);
    periods(&in, 100);
    check(near(left, 0.4f) && pitch_of(&in) == left, "it stays when the gamepad that turned it is unplugged");
}

/** Moves the mouse by (x, y) picture heights, y down, as relative movement alone. */
static void way(HostInput* in, float x, float y) {
    host_input_mouse_way(in, x * 1000.0f, y * 1000.0f, 1000.0f);
}

/** Starts the keyboard and mouse with the bindings text, the mouse at rest at (1200, 250), and holds the tilt key. */
static void start_tilt(HostInput* in, const char* text) {
    start_mouse(in, text);
    mouse_to(in, 1200, 250);
    periods(in, 30);
    host_input_key(in, "Left Ctrl", true);
}

/** Returns whether two samples have the same accelerations of the Remote and the Nunchuk, bit for bit. */
static bool same_acc(const KpadHostSample* a, const KpadHostSample* b) {
    return memcmp(a->acc, b->acc, sizeof(a->acc)) == 0 && memcmp(a->ext_acc, b->ext_acc, sizeof(a->ext_acc)) == 0;
}

/** A both-hands motion runs with the gravity of a level Remote, live and by the script. */
static void test_tilted_motion(void) {
    static const float angles[][2] = {{0, 60}, {60, 0}, {30, -60}};
    static const char* const keys[] = {"F", "R", "Z", "X"};
    static const char* const names[] = {"shove", "pull", "left", "right"};
    for (size_t i = 0; i < sizeof(angles) / sizeof(angles[0]); i++)
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            const float r = DEG(angles[i][0]), p = DEG(angles[i][1]);
            HostInput level, in;
            start_pitch(&level, "", "", false);
            start_pitch(&in, "", "", false);
            host_input_key(&in, "Left Ctrl", true);
            host_input_mouse_way(&in, angles[i][0] / 225.0f, -angles[i][1] / 225.0f, 1.0f);
            host_input_key(&in, "Left Ctrl", false);
            check(at(&in, angles[i][0], angles[i][1]), "the gravity is tilted before the motion");
            KpadHostSample a = tap(&level, keys[k]);
            KpadHostSample b = tap(&in, keys[k]);
            bool same = !still(&a) && same_acc(&a, &b) && near_tight(b.roll, r);
            for (int n = 1; n < 20; n++) {
                a = period(&level);
                b = period(&in);
                same = same && !still(&a) && same_acc(&a, &b) && near_tight(b.roll, r) && near_tight(pitch_of(&in), p);
            }
            check(same, "a motion on a tilted Remote gives the samples of one on a level Remote, the roll stays");
            check(at(&in, angles[i][0], angles[i][1]), "and the gravity is tilted again after it");

            char text[128];
            HostInput plain;
            host_input_init(&plain, NULL);
            host_input_init(&in, NULL);
            snprintf(text, sizeof(text), "5:gesture=%s", names[k]);
            same = host_input_set_script(&plain, text);
            snprintf(text, sizeof(text), "0:roll=%.9g,0:pitch=%.9g,5:gesture=%s", (double)r, (double)p, names[k]);
            same = host_input_set_script(&in, text) && same;
            for (uint64_t retrace = 4; retrace <= 25; retrace++) {
                host_input_script_sample(&plain, retrace, 0, &a);
                host_input_script_sample(&in, retrace, 0, &b);
                const bool runs = retrace >= 5 && retrace < 25;
                same = same && near_tight(b.roll, r) && still(&a) == !runs &&
                       (runs ? same_acc(&a, &b)
                             : near_tight(b.acc[0], sinf(r) * cosf(p)) && near_tight(b.acc[1], -cosf(r) * cosf(p)) &&
                                   near_tight(b.acc[2], -sinf(p)));
            }
            check(same, "and so by the script");
        }

    HostInput in;
    start_tilt(&in, "");
    way(&in, 0, -0.2f);
    period(&in);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1300, 250);
    const KpadHostSample s = period(&in);
    check(is_motion(&s, HOST_GESTURE_RIGHT, 2.6, 0, 20, 2) && near_tight(pitch_of(&in), DEG(45)),
          "a flick on a tilted Remote runs with level gravity too");
}

/** How far a movement turns the hand. */
static void test_tilt_way(void) {
    static const struct {
        float x, y, roll, pitch;
    } moves[] = {{0.2f, 0, 45, 0},  {-0.2f, 0, -45, 0},       {0, -0.2f, 0, 45},
                 {0, 0.2f, 0, -45}, {0.1f, 0.2f, 22.5f, -45}, {0.004f, 0, 0.9f, 0}};
    HostInput in;
    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); i++)
        for (int kind = 0; kind < 4; kind++) {
            const int parts = kind ? 20 : 1;
            start_tilt(&in, "");
            for (int k = 0; k < parts; k++) {
                way(&in, moves[i].x / (float)parts, moves[i].y / (float)parts);
                if (kind >= 2)
                    periods(&in, kind == 2 ? 1 : 3);
            }
            const KpadHostSample s = period(&in);
            check(near(s.roll, DEG(moves[i].roll)) && near(pitch_of(&in), DEG(moves[i].pitch)),
                  "the way turns the hand by 225 degrees per height, however it is split");
        }
    start_tilt(&in, "");
    host_input_mouse_way(&in, 100, -50, 500);
    check(at(&in, 45, 22.5f), "the same in heights at another picture height");

    start_tilt(&in, "");
    static const float bad[][3] = {{100, 100, 0},  {100, 100, -1000},   {100, 100, NAN},      {NAN, 0, 1000},
                                   {0, NAN, 1000}, {INFINITY, 0, 1000}, {0, -INFINITY, 1000}, {1e30f, 0, 1e-30f}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        host_input_mouse_way(&in, bad[i][0], bad[i][1], bad[i][2]);
    check(at(&in, 0, 0), "no height and no finite movement turn nothing");
    way(&in, 0.1f, 0);
    check(at(&in, 22.5f, 0), "and spoil nothing");

    start_tilt(&in, "");
    way(&in, 0, -1);
    check(at(&in, 0, 90), "one height up reaches the limit");
    way(&in, 0, 0.1f);
    check(at(&in, 0, 67.5f), "what went beyond is lost");
    way(&in, 0, -1);
    way(&in, 0, 0.1f);
    check(at(&in, 0, 90), "the limit applies once per sample, to the sum");
    way(&in, 0.1f, 0);
    way(&in, -0.1f, 0);
    check(at(&in, 0, 90), "to and fro in one sample is no turn");
}

/** The mouse pointer while tilt is held and after it. */
static void test_tilt_pointer(void) {
    HostInput in;
    start_tilt(&in, "");
    mouse_to(&in, 400, 750);
    KpadHostSample s = period(&in);
    check(s.pointer && near(s.pos[0], 0.5f) && near(s.pos[1], -0.5f) && turned(&in, &s, 0, 0),
          "held, the pointer keeps its position; positions alone turn nothing");
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    check(points_at(&in, 0.5f, -0.5f), "also when the mouse leaves the window");
    way(&in, 0.1f, 0);
    host_input_key(&in, "Left Ctrl", false);
    check(points_at(&in, 0.5f, -0.5f), "released, it waits for a mouse event");
    mouse_to(&in, 400, 750);
    check(points_at(&in, -0.5f, 0.5f), "then it goes to the mouse");

    start_mouse(&in, "");
    mouse_to(&in, 800, 1100);
    host_input_key(&in, "Left Ctrl", true);
    mouse_to(&in, 800, 500);
    check(!period(&in).pointer, "pressed with the pointer off, it stays off");
    host_input_key(&in, "Left Ctrl", false);
    mouse_to(&in, 801, 500);
    check(period(&in).pointer, "until the release");

    start_both(&in);
    host_input_key(&in, "Left Ctrl", true);
    for (int i = 1; i <= 10; i++) {
        mouse_to(&in, 800 + 40.0f * (float)i, 500);
        way(&in, 0.04f, 0);
    }
    s = period(&in);
    check(s.pointer && near(s.pos[0], 0.1f) && near_tight(s.roll, HALF_PI),
          "a stick that has the pointer keeps it, the roll turns");
    host_input_key(&in, "Left Ctrl", false);
    mouse_to(&in, 1201, 500);
    check(points_at(&in, 0.1f, 0), "also after the release");

    start_tilt(&in, "[profile second]\npointer = none\n[profile keyboard]\ntilt = none\n");
    mouse_to(&in, 400, 750);
    check(points_at(&in, 0.5f, -0.5f), "the tilt of another profile holds the channel's mouse pointer");
    start_tilt(&in, "[profile second]\nchannel = 2\n[profile keyboard]\ntilt = none\n");
    mouse_to(&in, 400, 750);
    check(points_at(&in, -0.5f, 0.5f), "one of another channel does not");
}

/** Held and idle angles, and the pause of a return. */
static void test_tilt_hold(void) {
    HostInput in;
    start_tilt(&in, "");
    way(&in, 0.1f, -0.1f);
    host_input_key(&in, "Left Ctrl", false);
    check(at(&in, 22.5f, 22.5f), "movement before the release still counts");
    periods(&in, 200);
    check(at(&in, 22.5f, 22.5f), "with roll hold the angles stay after the release");
    way(&in, 0.1f, 0);
    check(at(&in, 22.5f, 22.5f), "without tilt the mouse turns nothing");
    host_input_key(&in, "Left Ctrl", true);
    periods(&in, 5);
    host_input_key(&in, "Left Ctrl", false);
    check(at(&in, 22.5f, 22.5f), "nor does a press without movement");

    start_tilt(&in, "[profile keyboard]\nroll_hold = off\n");
    way(&in, 0.1f, 0.1f);
    periods(&in, 100);
    check(at(&in, 22.5f, -22.5f), "without roll hold they stay while tilt is held");
    host_input_key(&in, "Left Ctrl", false);
    const float back = period(&in).roll;
    check(near(back, DEG(22.5) - 0.06f), "and return after the release");
    host_input_key(&in, "Left Ctrl", true);
    check(periods(&in, 100).roll == back, "a return under way pauses at the press");
    host_input_key(&in, "Left Ctrl", false);
    check(near(period(&in).roll, back - 0.06f) && periods(&in, 20).roll == 0 && pitch_of(&in) == 0,
          "and goes on after the release");

    start_tilt(&in, "[profile keyboard]\nroll_hold = off\n[profile second]\ntilt = none\nroll.right = key:M\n"
                    "roll.left = none\nroll.center = none\n");
    way(&in, 0.1f, -0.1f);
    host_input_key(&in, "M", true);
    const float both = period(&in).roll;
    host_input_key(&in, "M", false);
    host_input_key(&in, "Left Ctrl", false);
    check(near(both, DEG(22.5) + 0.02f) && periods(&in, 50).roll == both && pitch_of(&in) == 0,
          "held when any profile that turned the angle holds it, each angle for itself");

    start_tilt(&in, "[profile keyboard]\nroll_hold = off\n[profile second]\n");
    way(&in, 0.1f, 0);
    check(at(&in, 22.5f, 0), "two profiles holding tilt count the movement once");
    host_input_key(&in, "Left Ctrl", false);
    periods(&in, 50);
    check(at(&in, 22.5f, 0), "and one with roll hold keeps the angle");
}

/** The binding roll.center with the mouse tilt. */
static void test_tilt_center(void) {
    HostInput in;
    start_tilt(&in, "");
    way(&in, 0.2f, -0.2f);
    period(&in);
    host_input_key(&in, "\\", true);
    float roll = period(&in).roll;
    check(near(roll, DEG(45) - 0.06f), "roll.center acts while tilt is held");
    way(&in, 0.005f, 0);
    check(near(period(&in).roll, roll - 0.06f), "a short way does not stop the return");
    way(&in, 0, 0.004f);
    way(&in, -0.005f, 0);
    check(near(period(&in).roll, roll - 0.12f), "nor do several whose sum is short");
    host_input_key(&in, "\\", false);
    way(&in, 0.05f, 0);
    roll = period(&in).roll;
    check(roll > DEG(45) - 0.18f + 0.15f, "a longer one ends it");
    periods(&in, 50);
    check(period(&in).roll == roll && pitch_of(&in) == 0, "on its axis only");
    way(&in, 0.001f, 0);
    check(near_tight(period(&in).roll, roll + DEG(0.225)), "with both returns over every way counts again");

    start_tilt(&in, "");
    way(&in, 0.2f, 0);
    period(&in);
    turn_by_key(&in, "\\", 1);
    periods(&in, 50);
    way(&in, 0.001f, 0);
    check(at(&in, 0.225f, 0), "also when no way was made during them");

    start_tilt(&in, "");
    way(&in, 0.2f, 0);
    period(&in);
    way(&in, 0.02f, 0);
    turn_by_key(&in, "\\", 1);
    check(near(periods(&in, 1).roll, DEG(49.5) - 0.12f) && periods(&in, 50).roll == 0,
          "a way made before the press is applied and does not stop the return");
    way(&in, 0.2f, 0);
    period(&in);
    host_input_key(&in, "\\", true);
    way(&in, 0.02f, 0);
    host_input_key(&in, "\\", false);
    way(&in, 0.02f, 0);
    period(&in);
    way(&in, 0.001f, 0);
    check(period(&in).roll > DEG(45), "the way is counted from the press on, later movement counts in full");

    start_tilt(&in, "");
    way(&in, 0.2f, 0);
    period(&in);
    turn_by_key(&in, "\\", 1);
    host_input_key(&in, "Left Ctrl", false);
    host_input_key(&in, "Left Ctrl", true);
    check(periods(&in, 50).roll == 0, "press and release without movement end no return");

    start_tilt(&in, "[profile keyboard]\nroll_hold = off\n");
    way(&in, 0.2f, 0);
    periods(&in, 10);
    turn_by_key(&in, "\\", 1);
    check(periods(&in, 50).roll == 0, "roll.center returns an angle that is not held, also while tilt is held");
}

/** Mouse tilt together with keys, sticks and flicks. */
static void test_tilt_mixed(void) {
    HostInput in;
    start_tilt(&in, "");
    host_input_key(&in, "]", true);
    way(&in, 0.1f, 0);
    check(near(period(&in).roll, DEG(22.5) + 0.02f), "a held key and the way add");
    way(&in, 1.0f, 0);
    check(at(&in, 90, 0), "and then the limit applies");
    host_input_key(&in, "]", false);

    start_pitch(&in, "roll_hold = off\n", "", true);
    host_input_key(&in, "Left Ctrl", true);
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0.5f);
    way(&in, 0.1f, -0.1f);
    check(at(&in, 45, 22.5f), "a hold-off stick wins on its angle");
    check(at(&in, 45, 22.5f), "and nothing is left over");
    host_input_pad_axis(&in, PAD_ID, HOST_PAD_LEFTX, 0);
    check(at(&in, 45, 22.5f), "nor after it");

    for (int channel = 1; channel <= 2; channel++) {
        char text[128];
        snprintf(text, sizeof(text), "[profile keyboard]\ngesture.flick = none\n[profile second]\nchannel = %d\n",
                 channel);
        start_tilt(&in, text);
        host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
        way(&in, 0.1f, 0);
        check(at(&in, channel == 1 ? 0 : 22.5f, 0), "a flick on the same channel takes the movement");
    }

    start_tilt(&in, "");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    mouse_to(&in, 1300, 250);
    way(&in, 0.1f, 0);
    KpadHostSample s = period(&in);
    check(s.roll == 0 && in.ch[0].fired_by[HOST_GESTURE_RIGHT] == 1, "the flick makes its gesture");
    host_input_key(&in, "Left Ctrl", false);
    mouse_to(&in, 1301, 250);
    check(points_at(&in, 0.5f, -0.5f), "the pointer is held with the flick alone");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    mouse_to(&in, 400, 750);
    check(points_at(&in, -0.5f, 0.5f), "until both are released");

    start_tilt(&in, "[profile keyboard]\ngesture.flick = none\n[profile second]\ntilt = none\n");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    host_input_key(&in, "Left Ctrl", false);
    mouse_to(&in, 400, 750);
    check(points_at(&in, 0.5f, -0.5f), "also with the flick in another profile");
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, false);
    mouse_to(&in, 401, 750);
    check(!points_at(&in, 0.5f, -0.5f), "and it goes after that one too");

    static const char* const split = "[profile keyboard]\ngesture.flick = none\n[profile second]\npointer = none\n";
    start_tilt(&in, split);
    host_input_mouse_button(&in, HOST_MOUSE_MIDDLE, true);
    host_input_key(&in, "Left Ctrl", false);
    set_text(&in, split);
    mouse_to(&in, 400, 750);
    check(points_at(&in, -0.5f, 0.5f), "a new configuration forgets that tilt was held");
}

/** What drops the waiting movement and what keeps it, and the query. */
static void test_tilt_channel(void) {
    HostInput in;
    KpadHostSample s;
    start_tilt(&in, "");
    check(host_input_tilting(&in), "the query is true while tilt is held");
    way(&in, 0.1f, 0);
    host_input_advance(&in, DT);
    host_input_advance(&in, DT);
    check(!host_input_tilting(&in), "false on a channel that is not connected");
    way(&in, 0.1f, 0);
    host_input_sample(&in, 0, &s);
    check(s.roll == 0 && host_input_tilting(&in), "a disconnect drops the movement");
    way(&in, 0.1f, 0);
    host_input_set_live(&in, false);
    check(!host_input_tilting(&in), "the query is false without live input");
    host_input_set_live(&in, true);
    check(at(&in, 0, 0), "a start of live input drops it");
    way(&in, 0.1f, 0);
    check(host_input_set_script(&in, "0:ptr=off"), "a script takes the channel");
    check(!host_input_tilting(&in), "the query is false on a script-driven channel");
    way(&in, 0.1f, 0);
    host_input_advance(&in, DT);
    host_input_script_sample(&in, 1, 0, &s);
    host_input_set_script(&in, NULL);
    check(is_rest(&s, 0) && at(&in, 0, 0), "a script drops the movement and takes none");

    host_input_key(&in, "Left Ctrl", false);
    host_input_mouse_move(&in, -1, -1, 0, 0, 0, 0);
    way(&in, 0.1f, 0);
    check(!host_input_tilting(&in) && at(&in, 0, 0), "with the input taken away nothing turns");

    start_tilt(&in, "");
    mouse_to(&in, 400, 750);
    way(&in, 0.1f, 0);
    set_text(&in, "[profile keyboard]\nroll_hold = off\n");
    s = period(&in);
    check(turned(&in, &s, DEG(22.5), 0) && s.pointer && near(s.pos[0], -0.5f) && near(s.pos[1], 0.5f),
          "a new configuration applies the waiting way and holds the pointer at the mouse's present position");
    mouse_to(&in, 800, 500);
    check(points_at(&in, -0.5f, 0.5f) && host_input_tilting(&in), "tilt counts as pressed at the call");
    host_input_key(&in, "Left Ctrl", false);
    periods(&in, 50);
    check(at(&in, 22.5f, 0), "the roll hold counts as it was at the movement");
    set_text(&in, "[profile keyboard]\ntilt = none\n");
    host_input_key(&in, "Left Ctrl", true);
    way(&in, 0.1f, 0);
    mouse_to(&in, 1200, 500);
    check(!host_input_tilting(&in) && points_at(&in, 0.5f, 0) && at(&in, 22.5f, 0), "tilt = none: Left Ctrl is idle");

    HostConfig c;
    check(host_config_parse(&c, "[profile gamepad]\ntilt = pad:south, key:L\n", NULL) == 0 &&
              binds(&c, 1, "tilt", "pad:south, key:L"),
          "a gamepad profile accepts a tilt line");
    start_pad(&in, &c);
    period(&in);
    host_input_key(&in, "L", true);
    host_input_pad_button(&in, PAD_ID, HOST_PAD_SOUTH, true);
    way(&in, 0.1f, 0);
    check(!host_input_tilting(&in) && at(&in, 0, 0), "and it never acts");
}

/** Gives in the synthetic input of period i: stick pointer, mouse, keys, layer and gestures, all released at times. */
static void made_up_events(HostInput* in, int i) {
    static const char* const keys[] = {"F", "R", "Z", "W", "]", "[", "Space", "\\", "V", "T"};
    const int phase = i % 100;
    const char* key = keys[i / 100 % 10];
    if (phase == 5)
        host_input_key(in, key, true);
    if (phase == 25)
        host_input_key(in, key, false);
    if (phase == 10)
        host_input_pad_axis(in, PAD_ID, HOST_PAD_RIGHTX, i / 100 % 2 ? 0.7f : -0.6f);
    if (phase == 30)
        host_input_pad_axis(in, PAD_ID, HOST_PAD_RIGHTX, 0);
    if (phase == 12)
        host_input_pad_button(in, PAD_ID, HOST_PAD_RSHOULDER, true);
    if (phase == 14)
        host_input_pad_button(in, PAD_ID, HOST_PAD_WEST, true);
    if (phase == 18)
        host_input_pad_button(in, PAD_ID, HOST_PAD_WEST, false);
    if (phase == 20)
        host_input_pad_button(in, PAD_ID, HOST_PAD_RSHOULDER, false);
    if (phase >= 50 && phase < 60)
        mouse_to(in, 600.0f + (float)(phase * (i / 100 % 7)), 400.0f + (float)phase);
    if (phase == 62)
        host_input_mouse_button(in, HOST_MOUSE_MIDDLE, true);
    if (phase == 63)
        mouse_to(in, 500, 300.0f + (float)(i / 100 % 5) * 90.0f);
    if (phase == 66)
        host_input_mouse_button(in, HOST_MOUSE_MIDDLE, false);
    if (phase == 67)
        mouse_to(in, 510, 300);
}

/** An equal configuration given while nothing is held changes no sample. */
static void test_set_config_equal(void) {
    HostInput plain, replaced;
    HostConfig fresh;
    host_config_defaults(&fresh);
    start_pad(&plain, NULL);
    start_pad(&replaced, NULL);
    bool same = true, pointer = false, roll = false, motion = false;
    for (int i = 0; i < 6000; i++) {
        made_up_events(&plain, i);
        made_up_events(&replaced, i);
        const int phase = i % 100;
        if (phase == 2 || phase == 32 || phase == 45 || phase == 55 || phase == 68 || phase == 90) {
            const HostConfig copy = replaced.config;
            host_input_set_config(&replaced, i / 100 % 2 ? &copy : &fresh);
        }
        const KpadHostSample a = period(&plain);
        const KpadHostSample b = period(&replaced);
        same = same && memcmp(&a, &b, sizeof(a)) == 0;
        pointer = pointer || a.pointer;
        roll = roll || a.roll != 0;
        motion = motion || !still(&a);
    }
    check(same && pointer && roll && motion && plain.ch[0].gestures_fired == replaced.ch[0].gestures_fired,
          "an equal configuration changes no sample");
}

/** The default bindings, a file from before, and the report line. */
static void test_push_defaults(void) {
    HostConfig c;
    host_config_defaults(&c);
    check(binds(&c, 0, "gesture.shove", "key:F") && binds(&c, 0, "gesture.flick", "mouse:middle") &&
              binds(&c, 0, "gesture.push", "") && binds(&c, 0, "gesture.pull", "key:R") &&
              binds(&c, 0, "gesture.left", "key:Z") && binds(&c, 0, "gesture.right", "key:X"),
          "the keyboard's gestures");
    check(binds(&c, 1, "gesture.shove", "pad:east") && binds(&c, 1, "b", "pad:rtrigger") &&
              binds(&c, 1, "gesture.flick", "") && binds(&c, 1, "layer.gesture.right", "pad:east") &&
              binds(&c, 1, "layer.gesture.push", "pad:north"),
          "the gamepad's gestures");
    FILE* report = tmpfile();
    char text[4096];
    check(host_config_parse(&c, "[profile keyboard]\ngesture.push = key:F\n", report) == 0 &&
              *slurp(report, text, sizeof(text)) == 0,
          "a file that sets gesture.push = key:F loads without a report");
    fclose(report);
    check(binds(&c, 0, "gesture.push", "key:F") && binds(&c, 0, "gesture.shove", "key:F"), "F then gives both");
    HostInput in;
    host_input_init(&in, &c);
    host_input_set_live(&in, true);
    period(&in);
    tap(&in, "F");
    check(in.ch[0].gestures_fired == 1, "which is one push");
    check(host_config_parse(&c, "[gestures]\nshove.peak = 2\nflick.samples = 9\n", NULL) == 2,
          "shove and flick have no settings");
    for (int i = 0; i < 30; i++)
        period(&in);
    tap(&in, "V");
    report = tmpfile();
    host_input_report(&in, report);
    check(strstr(slurp(report, text, sizeof(text)), " 2 gestures fired (push 1, down 1), 0 inputs ignored (bound"),
          "the report counts a shove as the gesture it became");
    fclose(report);
    host_input_init(&in, NULL);
    host_input_set_live(&in, true);
    period(&in);
    report = tmpfile();
    host_input_report(&in, report);
    check(strcmp(slurp(report, text, sizeof(text)),
                 "input ch0     : 1 host samples, 0 pointer-on, 0 gestures fired, 0 inputs ignored (bound to an "
                 "extension not presented)\n") == 0,
          "the report line without gestures is as before");
    fclose(report);
}

/** Returns how many gestures channel 0 has started after samples of the script at retrace. */
static uint64_t fired_at(HostInput* in, uint64_t retrace, uint32_t samples) {
    KpadHostSample s;
    for (uint32_t i = 0; i < samples; i++) {
        host_input_advance(in, 0.01f);
        host_input_script_sample(in, retrace, 0, &s);
    }
    return in->ch[0].gestures_fired;
}

static void test_script_seek(void) {
    HostInput in;
    host_input_init(&in, NULL);
    host_input_script_seek(&in, 100);
    check(in.ch[0].gestures_fired == 0, "a seek without a script does nothing");
    check(host_input_set_script(&in, "10:gesture=push,20:release=push,30:gesture=shake,40:gesture=down"),
          "a script with gestures");
    host_input_script_seek(&in, 15);
    check(fired_at(&in, 15, 2) == 0, "a gesture of an earlier retrace does not run after a seek");
    host_input_script_seek(&in, 10);
    check(fired_at(&in, 10, 1) == 1, "one of the retrace sought starts");
    host_input_script_seek(&in, 5);
    check(fired_at(&in, 5, 1) == 1 && fired_at(&in, 10, 1) == 2, "after a seek backwards a later one starts in time");
    host_input_script_seek(&in, 35);
    KpadHostSample s;
    host_input_script_sample(&in, 35, 0, &s);
    host_input_script_sample(&in, 35, 0, &s);
    check(in.ch[0].gestures_fired == 2 && s.ext_acc[1] != -1.0f, "a held shake goes on without a new start");
    check(fired_at(&in, 40, 1) == 3, "the next gesture starts in time");
}

int main(void) {
    test_script_compat();
    test_script_items();
    test_script_limits();
    test_script_text_limit();
    test_bindings();
    test_invalid_after_valid();
    test_items_and_numbers();
    test_line_reports();
    test_section_reports();
    test_binding_limit();
    test_long_lines();
    test_written_file();
    test_out_of_memory();
    test_mouse_names();
    test_profiles();
    test_default_pad();
    test_layer();
    test_stick_pointer();
    test_fallback();
    test_comma_key();
    test_pointer();
    test_gestures();
    test_roll_max();
    test_roll_hold();
    test_roll_center();
    test_roll_reset();
    test_roll_profiles();
    test_roll_hold_file();
    test_both_hands();
    test_other_gestures();
    test_shake_wave();
    test_shake_strength();
    test_shove();
    test_motion_interval();
    test_motion_queue();
    test_flick();
    test_mouse_takes();
    test_stick_keeps();
    test_set_config_acts();
    test_set_config_keeps();
    test_set_config_held();
    test_set_config_equal();
    test_pitch_acc();
    test_pitch_gestures();
    test_tilted_motion();
    test_pitch_turn();
    test_pitch_one_stick();
    test_pitch_independent();
    test_pitch_layer();
    test_pitch_reset();
    test_pitch_profiles();
    test_tilt_way();
    test_tilt_pointer();
    test_tilt_hold();
    test_tilt_center();
    test_tilt_mixed();
    test_tilt_channel();
    test_push_defaults();
    test_script_seek();
    return test_finish("host input test passed");
}
