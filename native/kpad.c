// SPDX-License-Identifier: GPL-3.0-or-later
#include "kpad.h"

#include <math.h>
#include <string.h>

#define NUNCHUK_BUTTONS 0x6000u

static bool valid_channel(uint32_t channel) {
    return channel < KPAD_CHANNELS;
}

uint32_t kpad_format_for(uint32_t device_type) {
    switch (device_type) {
    case KPAD_DEV_NUNCHUK:
        return 5u;
    case KPAD_DEV_CLASSIC:
        return 8u;
    default:
        return 2u;
    }
}

KpadStatus kpad_rest_status(uint32_t device_type, uint32_t format) {
    KpadStatus s;
    memset(&s, 0, sizeof(s));
    s.acc[1] = -1.0f;
    s.acc_value = 1.0f;
    s.horizon[0] = 1.0f;
    s.dist = 1.0f;
    s.acc_vertical[0] = 1.0f;
    s.device_type = (uint8_t)device_type;
    s.format = (uint8_t)format;
    return s;
}

/** Puts a channel's KPAD state (queue, record, buttons, smoothing) at its start values; the connection stays. */
static void reset_channel(KpadChannel* c) {
    c->head = 0;
    c->pending = 0;
    c->last = kpad_rest_status(c->device_type, c->format);
    c->last_hold = 0;
    c->last_classic_hold = 0;
    c->read_hold = 0;
    c->read_classic_hold = 0;
    c->last_valid = false;
    c->fresh = true;
    c->read_before = false;
    c->read_device = KPAD_DEVICE_NONE;
    c->last_bad = 0;
    c->radius = 0.0f;
    c->sensitivity = 1.0f;
    c->revise = 0;
    c->aiming = false;
}

void kpad_core_reset(KpadCore* core) {
    memset(core, 0, sizeof(*core));
    kpad_tuning_generic(&core->tuning);
    for (uint32_t i = 0; i < KPAD_CHANNELS; i++)
        reset_channel(&core->ch[i]);
}

bool kpad_core_init(KpadCore* core) {
    if (core->initialised)
        return false;
    core->initialised = true;
    for (uint32_t i = 0; i < KPAD_CHANNELS; i++)
        reset_channel(&core->ch[i]);
    return true;
}

void kpad_core_set_tuning(KpadCore* core, const KpadTuning* tuning) {
    core->tuning = *tuning;
}

void kpad_core_connect(KpadCore* core, uint32_t channel, uint32_t device_type) {
    if (!valid_channel(channel))
        return;
    KpadChannel* c = &core->ch[channel];
    c->connected = true;
    c->device_type = device_type;
    c->head = 0;
    c->pending = 0;
    c->last_hold = 0;
    c->last_classic_hold = 0;
    c->read_hold = 0;
    c->read_classic_hold = 0;
    c->last_valid = false;
    c->fresh = true;
    c->last.vec[0] = c->last.vec[1] = 0.0f;
    c->last.speed = 0.0f;
    c->last.horizon_vec[0] = c->last.horizon_vec[1] = 0.0f;
    c->last.horizon_speed = 0.0f;
    c->last.dist_vec = 0.0f;
    c->last.dist_speed = 0.0f;
    c->last.acc_speed = 0.0f;
    c->last.ext_acc_speed = 0.0f;
}

void kpad_core_disconnect(KpadCore* core, uint32_t channel) {
    if (!valid_channel(channel))
        return;
    KpadChannel* c = &core->ch[channel];
    c->connected = false;
    c->head = 0;
    c->pending = 0;
    c->last_valid = false;
}

void kpad_core_device_change(KpadCore* core, uint32_t channel, uint32_t device_type) {
    if (valid_channel(channel))
        core->ch[channel].device_type = device_type;
}

void kpad_core_format_set(KpadCore* core, uint32_t channel, uint32_t format) {
    if (valid_channel(channel))
        core->ch[channel].format = format;
}

void kpad_core_push(KpadCore* core, uint32_t channel, const KpadHostSample* host, bool pointer_on) {
    if (!valid_channel(channel) || !core->ch[channel].connected)
        return;
    KpadChannel* c = &core->ch[channel];
    KpadQueued* q = &c->ring[c->head];
    q->host = *host;
    q->pointer_on = pointer_on;
    q->format = (uint8_t)c->format;
    c->head = (c->head + 1u) % KPAD_RING;
    c->pending++;
    c->samples++;
    if ((int32_t)host->device_type != c->read_device)
        c->last_bad = c->samples;
}

uint32_t kpad_core_available(const KpadCore* core, uint32_t channel, int32_t count) {
    if (!valid_channel(channel) || count <= 0)
        return 0;
    const KpadChannel* c = &core->ch[channel];
    if (!c->connected || !c->read_before || c->pending < 2u)
        return 0;
    const uint64_t n = c->pending - 1u;
    uint64_t k = n < (uint64_t)count ? n : (count > 1 ? (uint64_t)count - 1u : 1u);
    if (k > KPAD_RING - 1u)
        k = KPAD_RING - 1u;
    return (uint32_t)k;
}

static double length2(double x, double y) {
    return sqrt(x * x + y * y);
}

static double length3(const float v[3]) {
    return sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
}

/** Limits each component of in to -limit..limit into out; an infinite limit leaves them as they are. */
static void limit_axes(const float in[3], float limit, float out[3]) {
    for (uint32_t i = 0; i < 3u; i++) {
        float v = in[i];
        if (isfinite(limit)) {
            if (v > limit)
                v = limit;
            else if (v < -limit)
                v = -limit;
        }
        out[i] = v;
    }
}

void kpad_map_stick(double x, double y, double dead, double upper, float out[2]) {
    const double len = length2(x, y);
    out[0] = out[1] = 0.0f;
    if (len <= dead)
        return;
    double scale = 1.0;
    if (len < upper)
        scale = (len - dead) / (upper - dead);
    out[0] = (float)(x / len * scale);
    out[1] = (float)(y / len * scale);
}

float kpad_map_trigger(double counts, double dead, double upper) {
    const double v = (counts - dead) / (upper - dead);
    if (v <= 0.0)
        return 0.0f;
    if (v >= 1.0)
        return 1.0f;
    return (float)v;
}

/** Moves the acc vertical value of last towards the tilt of acc (5.3), with the follow rate f1. */
static void follow_vertical(const float last[2], const float acc[3], float value, float f1, float out[2]) {
    out[0] = last[0];
    out[1] = last[1];
    const double tx = length2(acc[0], acc[1]);
    const double ty = -(double)acc[2];
    const double tl = length2(tx, ty);
    if (tl == 0.0)
        return;
    double off = fabs((double)value - 1.0);
    if (off > 1.0)
        off = 1.0;
    const double w = (double)f1 * (1.0 - off) * (1.0 - off);
    const double nx = last[0] + w * (tx / tl - last[0]);
    const double ny = last[1] + w * (ty / tl - last[1]);
    const double nl = length2(nx, ny);
    if (nl == 0.0)
        return;
    out[0] = (float)(nx / nl);
    out[1] = (float)(ny / nl);
}

/** Moves pos towards the host position with the channel's pair and revise mode (5.4) into out. */
static void smooth(const KpadChannel* c, const float pos[2], const float host[2], float out[2]) {
    const double dx = (double)host[0] - pos[0];
    const double dy = (double)host[1] - pos[1];
    const double d = length2(dx, dy);
    const double r = c->radius;
    const double s = c->sensitivity;
    double k = 0.0;
    if (c->revise == 1) {
        if (d > r && d > 0.0)
            k = s * (d - r) / d;
    } else if (d >= r) {
        k = s;
    } else {
        const double q = d / r;
        k = s * q * q * q * q;
    }
    out[0] = (float)(pos[0] + k * dx);
    out[1] = (float)(pos[1] + k * dy);
}

/** Computes the record of a good sample from the channel's last record; the buttons are set by the read. */
static KpadStatus compute(const KpadCore* core, const KpadChannel* c, const KpadQueued* q, uint32_t* hold,
                          uint32_t* classic_hold) {
    const KpadTuning* t = &core->tuning;
    const KpadHostSample* h = &q->host;
    const KpadStatus* last = &c->last;
    const uint32_t dev = h->device_type;
    KpadStatus r;
    memset(&r, 0, sizeof(r));
    r.device_type = (uint8_t)dev;
    r.format = (uint8_t)kpad_format_for(dev);
    r.ext_kind = (uint8_t)(dev <= KPAD_DEV_CLASSIC ? dev : KPAD_DEV_CORE);
    *hold = dev == KPAD_DEV_NUNCHUK ? h->buttons : (uint32_t)(h->buttons & ~NUNCHUK_BUTTONS);
    *classic_hold = dev == KPAD_DEV_CLASSIC ? h->classic_buttons : 0u;

    limit_axes(h->acc, t->l1, r.acc);
    r.acc_value = (float)length3(r.acc);
    if (!c->fresh) {
        const float d[3] = {r.acc[0] - last->acc[0], r.acc[1] - last->acc[1], r.acc[2] - last->acc[2]};
        r.acc_speed = (float)length3(d);
    }
    follow_vertical(last->acc_vertical, r.acc, r.acc_value, t->f1, r.acc_vertical);

    const bool valid = h->pointer && q->pointer_on;
    if (valid) {
        r.pointer_valid = 2;
        r.horizon[0] = (float)cos((double)h->roll);
        r.horizon[1] = (float)-sin((double)h->roll);
        r.dist = h->dist;
        if (!c->last_valid) {
            r.pos[0] = h->pos[0];
            r.pos[1] = h->pos[1];
        } else {
            if (h->direct) {
                r.pos[0] = h->pos[0];
                r.pos[1] = h->pos[1];
            } else {
                smooth(c, last->pos, h->pos, r.pos);
            }
            r.vec[0] = r.pos[0] - last->pos[0];
            r.vec[1] = r.pos[1] - last->pos[1];
            r.speed = (float)length2(r.vec[0], r.vec[1]);
            r.horizon_vec[0] = r.horizon[0] - last->horizon[0];
            r.horizon_vec[1] = r.horizon[1] - last->horizon[1];
            r.horizon_speed = (float)length2(r.horizon_vec[0], r.horizon_vec[1]);
            r.dist_vec = r.dist - last->dist;
            r.dist_speed = fabsf(r.dist_vec);
        }
    } else {
        r.pointer_valid = 0;
        memcpy(r.pos, last->pos, sizeof(r.pos));
        memcpy(r.vec, last->vec, sizeof(r.vec));
        r.speed = last->speed;
        memcpy(r.horizon, last->horizon, sizeof(r.horizon));
        memcpy(r.horizon_vec, last->horizon_vec, sizeof(r.horizon_vec));
        r.horizon_speed = last->horizon_speed;
        r.dist = last->dist;
        r.dist_vec = last->dist_vec;
        r.dist_speed = last->dist_speed;
    }

    if (dev == KPAD_DEV_NUNCHUK) {
        kpad_map_stick((double)h->stick[0] * t->n2, (double)h->stick[1] * t->n2, t->n1, t->n2, r.stick);
        limit_axes(h->ext_acc, t->l2, r.ext_acc);
        r.ext_acc_value = (float)length3(r.ext_acc);
        if (!c->fresh && last->ext_kind == KPAD_DEV_NUNCHUK) {
            const float d[3] = {r.ext_acc[0] - last->ext_acc[0], r.ext_acc[1] - last->ext_acc[1],
                                r.ext_acc[2] - last->ext_acc[2]};
            r.ext_acc_speed = (float)length3(d);
        }
    } else if (dev == KPAD_DEV_CLASSIC) {
        kpad_map_stick((double)h->classic_left[0] * t->c2, (double)h->classic_left[1] * t->c2, t->c1, t->c2,
                       r.classic_left);
        kpad_map_stick((double)h->classic_right[0] * t->c2, (double)h->classic_right[1] * t->c2, t->c1, t->c2,
                       r.classic_right);
        r.classic_trigger_left = kpad_map_trigger((double)h->classic_trigger[0] * t->t2, t->t1, t->t2);
        r.classic_trigger_right = kpad_map_trigger((double)h->classic_trigger[1] * t->t2, t->t1, t->t2);
    }
    return r;
}

uint32_t kpad_core_read(KpadCore* core, uint32_t channel, KpadStatus* out, int32_t count) {
    const uint32_t k = kpad_core_available(core, channel, count);
    if (!valid_channel(channel))
        return 0;
    KpadChannel* c = &core->ch[channel];
    if (c->connected && !c->read_before) {
        c->read_before = true;
        c->discarded += c->pending;
        c->pending = 0;
        return 0;
    }
    if (k == 0)
        return 0;
    const uint64_t readable = c->pending - 1u;
    const KpadQueued* held = &c->ring[(c->head + KPAD_RING - 1u) % KPAD_RING];
    const uint32_t device = c->ring[(c->head + KPAD_RING - 2u) % KPAD_RING].host.device_type;
    uint32_t holds[KPAD_RING];
    uint32_t classic_holds[KPAD_RING];
    for (uint32_t i = 0; i < k; i++) {
        const uint32_t index = (c->head + KPAD_RING * 2u - 1u - k + i) % KPAD_RING;
        const KpadQueued* q = &c->ring[index];
        const bool format_error = c->samples - k + i <= c->last_bad;
        KpadStatus r;
        if (format_error || q->host.error) {
            r = c->last;
            if (format_error) {
                r.error = KPAD_ERROR_FORMAT;
                c->format_records++;
            } else {
                r.error = q->host.error;
            }
            holds[i] = c->last_hold;
            classic_holds[i] = c->last_classic_hold;
        } else {
            r = compute(core, c, q, &holds[i], &classic_holds[i]);
            c->last = r;
            c->last_hold = holds[i];
            c->last_classic_hold = classic_holds[i];
            c->last_valid = r.pointer_valid == 2;
            c->fresh = false;
            if (c->last_valid)
                c->pointer_records++;
        }
        r.device_type = (uint8_t)device;
        r.format = q->format;
        out[k - 1u - i] = r;
    }
    const uint32_t hold = holds[k - 1u];
    const uint32_t classic_hold = classic_holds[k - 1u];
    const uint32_t trigger = hold & ~c->read_hold;
    const uint32_t release = c->read_hold & ~hold;
    const uint32_t classic_trigger = classic_hold & ~c->read_classic_hold;
    const uint32_t classic_release = c->read_classic_hold & ~classic_hold;
    for (uint32_t i = 0; i < k; i++) {
        out[i].hold = hold;
        out[i].trigger = trigger;
        out[i].release = release;
        if (out[i].ext_kind == KPAD_DEV_CLASSIC) {
            out[i].classic_hold = classic_hold;
            out[i].classic_trigger = classic_trigger;
            out[i].classic_release = classic_release;
        }
    }
    if (trigger)
        c->presses++;
    c->read_hold = hold;
    c->read_classic_hold = classic_hold;
    c->discarded += readable - k;
    c->pending = 1;
    c->read_device = (int32_t)device;
    if (held->host.device_type != device)
        c->last_bad = c->samples;
    c->reads++;
    c->records += k;
    return k;
}

void kpad_core_set_pos_param(KpadCore* core, uint32_t channel, float radius, float sensitivity) {
    if (!valid_channel(channel))
        return;
    core->ch[channel].radius = radius;
    core->ch[channel].sensitivity = sensitivity;
}

void kpad_core_set_revise(KpadCore* core, uint32_t channel, int32_t mode) {
    if (mode != 0 && mode != 1) {
        uint32_t i = 0;
        while (i < core->revise_value_count && core->revise_values[i] != mode)
            i++;
        if (i < KPAD_REVISE_VALUES_MAX) {
            if (i == core->revise_value_count) {
                core->revise_values[i] = mode;
                core->revise_counts[i] = 0;
                core->revise_value_count++;
            }
            core->revise_counts[i]++;
        } else {
            core->revise_other++;
        }
    }
    if (!valid_channel(channel))
        return;
    core->ch[channel].revise = mode == 1 ? 1 : 0;
}

void kpad_core_enable_aiming(KpadCore* core, uint32_t channel) {
    if (valid_channel(channel))
        core->ch[channel].aiming = true;
}

/** Returns true when the indexes, counts and device type of c are in range. */
static bool channel_valid(const KpadChannel* c) {
    return c->head < KPAD_RING && c->pending <= c->samples && c->last_bad <= c->samples &&
           c->device_type <= KPAD_DEV_CLASSIC;
}

void kpad_core_state(KpadCore* core, StateIo* io) {
    bool initialised = core->initialised;
    state_begin(io, "kpad", 1);
    STATE_VALUE(io, initialised);
    STATE_VALUE(io, core->ch);
    STATE_VALUE(io, core->revise_values);
    STATE_VALUE(io, core->revise_counts);
    STATE_VALUE(io, core->revise_value_count);
    STATE_VALUE(io, core->revise_other);
    state_end(io);
    bool valid = initialised == core->initialised && core->revise_value_count <= KPAD_REVISE_VALUES_MAX;
    for (uint32_t i = 0; i < KPAD_CHANNELS; i++)
        valid = valid && channel_valid(&core->ch[i]);
    if (!valid)
        state_fail(io);
}

static void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void putf(uint8_t* p, float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    put32(p, bits);
}

static void putfs(uint8_t* p, const float* f, uint32_t n) {
    for (uint32_t i = 0; i < n; i++)
        putf(p + i * 4u, f[i]);
}

void kpad_encode_status(const KpadStatus* s, uint8_t out[KPAD_RECORD_SIZE]) {
    memset(out, 0, KPAD_RECORD_SIZE);
    put32(out + 0x00, s->hold);
    put32(out + 0x04, s->trigger);
    put32(out + 0x08, s->release);
    putfs(out + 0x0C, s->acc, 3);
    putf(out + 0x18, s->acc_value);
    putf(out + 0x1C, s->acc_speed);
    putfs(out + 0x20, s->pos, 2);
    putfs(out + 0x28, s->vec, 2);
    putf(out + 0x30, s->speed);
    putfs(out + 0x34, s->horizon, 2);
    putfs(out + 0x3C, s->horizon_vec, 2);
    putf(out + 0x44, s->horizon_speed);
    putf(out + 0x48, s->dist);
    putf(out + 0x4C, s->dist_vec);
    putf(out + 0x50, s->dist_speed);
    putfs(out + 0x54, s->acc_vertical, 2);
    out[0x5C] = s->device_type;
    out[0x5D] = (uint8_t)s->error;
    out[0x5E] = (uint8_t)s->pointer_valid;
    out[0x5F] = s->format;
    if (s->ext_kind == KPAD_DEV_NUNCHUK) {
        putfs(out + 0x60, s->stick, 2);
        putfs(out + 0x68, s->ext_acc, 3);
        putf(out + 0x74, s->ext_acc_value);
        putf(out + 0x78, s->ext_acc_speed);
    } else if (s->ext_kind == KPAD_DEV_CLASSIC) {
        put32(out + 0x60, s->classic_hold);
        put32(out + 0x64, s->classic_trigger);
        put32(out + 0x68, s->classic_release);
        putfs(out + 0x6C, s->classic_left, 2);
        putfs(out + 0x74, s->classic_right, 2);
        putf(out + 0x7C, s->classic_trigger_left);
        putf(out + 0x80, s->classic_trigger_right);
    }
}
