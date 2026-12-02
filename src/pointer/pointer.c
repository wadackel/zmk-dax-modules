/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The dax pointer processor. The order of the steps and the rotation are adapted from cormoran's
 * zmk-module-runtime-input-processor (MIT), without its inertia, axis snap and temporary-config
 * behaviors. Each processor is a pointer mode: it applies while its condition holds or a key
 * calls it.
 */

#define DT_DRV_COMPAT dax_input_processor_pointer

#include <math.h>

#include <drivers/input_processor.h>
#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <dax/pointer.h>
#include <zmk/keymap.h>

#include "pointer_internal.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

struct pointer_config {
    uint16_t slot;
    /* NULL for a slot that a settings app names. */
    const char *name;
    const uint16_t *x_codes;
    const uint16_t *y_codes;
    size_t codes_len;
    struct dax_pointer_values defaults;
};

/* Longer than this between two reports is a device that stopped: the next report starts from rest.
 * A sensor reports every few to some tens of milliseconds while it moves. */
#define ACCEL_IDLE_US 100000
/* The shortest time a speed is measured over. Reports that arrive in a burst, as over a BLE split
 * link that batches them, would otherwise measure as far faster than the device moved. */
#define ACCEL_MIN_GAP_US 4000
/* 1 in the fixed point the curve is computed in. */
#define ACCEL_ONE 65536

/* The speed of one pair of codes (an X code and the Y code at its index), which a report moves on.
 * A report is the events up to a sync. It is the processor's, so the listeners a processor is in
 * share it, its remainders included. */
struct accel_state {
    /* When the last two reports began, the latest first, once `started`. */
    int64_t starts_us[2];
    bool started;
    /* Whether a report is in progress: its first event sets the factor, and which axes it moved. */
    bool in_report;
    bool seen_x;
    bool seen_y;
    /* The factor, in percent, every event of the report in progress is scaled by. */
    int32_t factor;
    /* The movement of the report in progress and of the one before it, by axis. */
    int32_t current_x;
    int32_t current_y;
    int32_t previous_x;
    int32_t previous_y;
    /* What scaling with acceleration leaves over, X then Y by the axis an event came in on, and the
     * divisor it was left by: one left by another divisor is dropped. The input listener's 16-bit
     * remainder cannot hold a divisor 100 times the scale divisor. */
    int32_t remainders[2];
    int32_t remainders_divisor;
};

struct pointer_data {
    struct k_spinlock lock;
    /* Under `lock`: written by dax_pointer_apply, read by each report. */
    struct dax_pointer_values values;
    int32_t cos_1000;
    int32_t sin_1000;

    /* The input thread's own: rotation pairs an X report with the Y report next to it. */
    int32_t last_x;
    int32_t last_y;
    bool has_x;
    bool has_y;

    /* The input thread's own: the speed acceleration goes by, by code pair, kept even while the
     * mode is off so that it is current when the mode comes on. */
    struct accel_state *accel;
};

#define POINTER_DEVICE(n) DEVICE_DT_INST_GET(n),
static const struct device *const pointers[] = {DT_INST_FOREACH_STATUS_OKAY(POINTER_DEVICE)};

BUILD_ASSERT(ARRAY_SIZE(pointers) == DAX_POINTER_COUNT, "one slot per pointer processor");
BUILD_ASSERT(DAX_POINTER_COUNT <= 32, "a toggle is one bit of a 32-bit mask");

/* Bit n: the toggle of slot n is on. */
static atomic_t toggled;
/* How many holds of each slot are pressed. */
static atomic_t holds[DAX_POINTER_COUNT];

static int32_t cos_1000_of(int32_t degrees) {
    return (int32_t)lround(cos((double)degrees * 3.14159265358979 / 180.0) * 1000.0);
}

static int32_t sin_1000_of(int32_t degrees) {
    return (int32_t)lround(sin((double)degrees * 3.14159265358979 / 180.0) * 1000.0);
}

static int code_index(uint16_t code, const uint16_t *codes, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (codes[i] == code) {
            return i;
        }
    }
    return -ENODEV;
}

static bool on_active_layer(uint32_t layers) {
    if (layers == 0) {
        return true;
    }
    for (zmk_keymap_layer_index_t index = 0; index < ZMK_KEYMAP_LAYERS_LEN; index++) {
        zmk_keymap_layer_id_t id = zmk_keymap_layer_index_to_id(index);
        if (id < 32 && (layers & BIT(id)) && zmk_keymap_layer_active(id)) {
            return true;
        }
    }
    return false;
}

bool dax_pointer_mode_called(uint16_t slot) {
    if (slot >= DAX_POINTER_COUNT) {
        return false;
    }
    return atomic_test_bit(&toggled, slot) || atomic_get(&holds[slot]) > 0;
}

bool dax_pointer_any_mode_called(void) {
    for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
        if (dax_pointer_mode_called(slot)) {
            return true;
        }
    }
    return false;
}

void dax_pointer_mode_hold(uint16_t slot, bool pressed) {
    if (slot >= DAX_POINTER_COUNT) {
        return;
    }
    if (pressed) {
        atomic_inc(&holds[slot]);
    } else if (atomic_dec(&holds[slot]) <= 0) {
        /* A release without its press must not leave the count below zero. */
        atomic_set(&holds[slot], 0);
    }
    dax_mouse_layer_calls_changed();
}

void dax_pointer_mode_toggle(uint16_t slot) {
    if (slot >= DAX_POINTER_COUNT) {
        return;
    }
    atomic_xor(&toggled, BIT(slot));
    dax_mouse_layer_calls_changed();
}

/* In 32 bits a remainder up to the divisor and a value that an earlier processor took past
 * 16 bits would overflow; the result is saturated instead. */
static void scale(struct input_event *event, int32_t mul, int32_t div,
                  struct zmk_input_processor_state *state) {
    int64_t value = (int64_t)event->value * mul;
    if (state && state->remainder) {
        value += *state->remainder;
    }
    int64_t scaled = value / div;
    if (state && state->remainder) {
        *state->remainder = (int16_t)(value - scaled * div);
    }
    event->value = CLAMP(scaled, INT16_MIN, INT16_MAX);
}

static bool accel_on(const struct dax_pointer_values *values) {
    return values->accel_min != DAX_POINTER_ACCEL_OFF || values->accel_max != DAX_POINTER_ACCEL_OFF;
}

/* The factor, in percent, at a speed in counts per second: accel_min at rest, accel_max at
 * accel_speed and above, and between them t = speed / accel_speed itself on a linear curve, or
 * 3t^2 - 2t^3 (smoothstep) on a smooth one, of the way. Rounded to the nearest. */
static int32_t accel_factor(const struct dax_pointer_values *values, int64_t speed) {
    if (speed >= values->accel_speed) {
        return values->accel_max;
    }
    int64_t t = speed * ACCEL_ONE / values->accel_speed;
    int64_t curve = values->accel_curve == DAX_POINTER_ACCEL_CURVE_LINEAR
                        ? t
                        : t * t * (3 * ACCEL_ONE - 2 * t) / ((int64_t)ACCEL_ONE * ACCEL_ONE);
    int64_t rise = (int64_t)(values->accel_max - values->accel_min) * curve;
    rise += rise < 0 ? -ACCEL_ONE / 2 : ACCEL_ONE / 2;
    return values->accel_min + (int32_t)(rise / ACCEL_ONE);
}

/* The integer square root, rounded down. In integers, as the input thread may not use the FPU:
 * a build without CONFIG_FPU_SHARING lets only one thread use it. */
static uint64_t isqrt(uint64_t value) {
    uint64_t root = 0;
    uint64_t bit = (uint64_t)1 << 62;
    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

/* Each square fits 63 bits for any int32, and their sum 64 bits unsigned. */
static int64_t distance(int64_t x, int64_t y) {
    return (int64_t)isqrt((uint64_t)(x * x) + (uint64_t)(y * y));
}

static void accel_end_report(struct accel_state *accel) {
    accel->previous_x = accel->current_x;
    accel->previous_y = accel->current_y;
    accel->current_x = 0;
    accel->current_y = 0;
    accel->in_report = false;
}

/* Begins a report with its first event and sets the factor it is scaled by, from the speed the
 * binding's accel-speed describes. Of this report only the event's own axis is known yet: the
 * other axis is taken from the report before. */
static void accel_begin_report(struct accel_state *accel, const struct dax_pointer_values *values,
                               bool is_x, int32_t value, int64_t now_us) {
    if (!accel->started || now_us - accel->starts_us[0] > ACCEL_IDLE_US) {
        accel->previous_x = 0;
        accel->previous_y = 0;
        accel->starts_us[0] = now_us - ACCEL_IDLE_US;
        accel->starts_us[1] = now_us - ACCEL_IDLE_US;
        accel->started = true;
    }
    int32_t across = is_x ? accel->previous_y : accel->previous_x;
    int64_t moved = distance(value, across) + distance(accel->previous_x, accel->previous_y);
    int64_t window_us = MAX(now_us - accel->starts_us[1], ACCEL_MIN_GAP_US);
    accel->factor = accel_factor(values, moved * 1000000 / window_us);

    accel->starts_us[1] = accel->starts_us[0];
    accel->starts_us[0] = now_us;
    accel->in_report = true;
    accel->seen_x = false;
    accel->seen_y = false;
}

/* Takes one event as it came in, before any step changes it, and returns the factor its report is
 * scaled by. Every event of a report moves by the factor its first event set, so a diagonal keeps
 * its direction. A report ends at a sync, and also at a second event on an axis it already moved
 * on or once the device would have stopped, for a device whose sync this processor does not see. */
static int32_t accel_track(struct accel_state *accel, const struct dax_pointer_values *values,
                           bool is_x, int32_t value, bool sync) {
    int64_t now_us = k_ticks_to_us_floor64(k_uptime_ticks());
    if (accel->in_report && ((is_x ? accel->seen_x : accel->seen_y) ||
                             now_us - accel->starts_us[0] > ACCEL_IDLE_US)) {
        accel_end_report(accel);
    }
    if (!accel->in_report) {
        accel_begin_report(accel, values, is_x, value, now_us);
    }

    /* A report has at most one event on each axis: a second one began a new report above. */
    if (is_x) {
        accel->current_x = value;
        accel->seen_x = true;
    } else {
        accel->current_y = value;
        accel->seen_y = true;
    }
    int32_t factor = accel->factor;
    if (sync) {
        accel_end_report(accel);
    }
    return factor;
}

/* scale() by the acceleration factor, in percent, with the remainder of the code pair, which the
 * input listener keeps none of without track-remainders. */
static void scale_accel(struct input_event *event, int32_t mul, int32_t div, int32_t factor,
                        struct accel_state *accel, bool is_x, bool track) {
    int32_t divisor = div * 100;
    if (accel->remainders_divisor != divisor) {
        accel->remainders[0] = 0;
        accel->remainders[1] = 0;
        accel->remainders_divisor = divisor;
    }
    int32_t *remainder = &accel->remainders[is_x ? 0 : 1];
    int64_t value = (int64_t)event->value * mul * factor + (track ? *remainder : 0);
    int64_t scaled = value / divisor;
    if (track) {
        *remainder = (int32_t)(value - scaled * divisor);
    }
    event->value = CLAMP(scaled, INT16_MIN, INT16_MAX);
}

/* Whether the slot's processor applies now: on one of its layers, or called by a key. */
static bool slot_on(uint16_t slot, const struct dax_pointer_values *values) {
    bool on = values->called_only ? false : on_active_layer(values->layers);
    return on || dax_pointer_mode_called(slot);
}

/* Whether a mode other than the slot's, on any listener, turns movement into scrolling now. A
 * mode's acceleration waits while one does, so that a mode before the scrolling one accelerates the
 * pointer only: the scrolling mode accelerates scrolling with its own. */
static bool other_scrolling_on(uint16_t slot) {
    for (uint16_t other = 0; other < DAX_POINTER_COUNT; other++) {
        if (other == slot) {
            continue;
        }
        struct pointer_data *data = pointers[other]->data;
        struct dax_pointer_values values = {0};
        K_SPINLOCK(&data->lock) {
            values.xy_to_scroll = data->values.xy_to_scroll;
            values.layers = data->values.layers;
            values.called_only = data->values.called_only;
        }
        if (values.xy_to_scroll && slot_on(other, &values)) {
            return true;
        }
    }
    return false;
}

static int pointer_handle_event(const struct device *dev, struct input_event *event,
                                uint32_t param1, uint32_t param2,
                                struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    const struct pointer_config *cfg = dev->config;
    struct pointer_data *data = dev->data;

    if (event->type != INPUT_EV_REL) {
        return ZMK_INPUT_PROC_CONTINUE;
    }
    int x_index = code_index(event->code, cfg->x_codes, cfg->codes_len);
    int y_index = code_index(event->code, cfg->y_codes, cfg->codes_len);
    if (x_index < 0 && y_index < 0) {
        return ZMK_INPUT_PROC_CONTINUE;
    }
    if (event->value != 0) {
        dax_mouse_layer_moved();
    }

    struct dax_pointer_values values;
    int32_t cos_1000 = 1000;
    int32_t sin_1000 = 0;
    K_SPINLOCK(&data->lock) {
        values = data->values;
        cos_1000 = data->cos_1000;
        sin_1000 = data->sin_1000;
    }
    bool is_x = x_index >= 0;
    struct accel_state *accel = &data->accel[is_x ? x_index : y_index];
    int32_t factor = accel_track(accel, &values, is_x, event->value, event->sync);

    if (!slot_on(cfg->slot, &values)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (values.xy_to_scroll) {
        event->code = is_x ? INPUT_REL_HWHEEL : INPUT_REL_WHEEL;
    } else if (values.xy_swap) {
        /* To the other axis of the same pair, so a swap keeps scrolling scrolling. */
        event->code = is_x ? cfg->y_codes[x_index] : cfg->x_codes[y_index];
    }

    if (values.rotation != 0) {
        int32_t value = event->value;
        if (is_x) {
            data->last_x = value;
            data->has_x = true;
            event->value = data->has_y ? (int32_t)(((int64_t)data->last_x * cos_1000 -
                                                    (int64_t)data->last_y * sin_1000) /
                                                   1000)
                                       : 0;
            data->has_y = false;
        } else {
            data->last_y = value;
            data->has_y = true;
            event->value = data->has_x ? (int32_t)(((int64_t)data->last_x * sin_1000 +
                                                    (int64_t)data->last_y * cos_1000) /
                                                   1000)
                                       : 0;
            data->has_x = false;
        }
    }

    if (is_x ? values.x_invert : values.y_invert) {
        event->value = -event->value;
    }

    if (accel_on(&values) && (values.xy_to_scroll || !other_scrolling_on(cfg->slot))) {
        scale_accel(event, values.scale_mul, values.scale_div, factor, accel, is_x,
                    state && state->remainder);
    } else {
        scale(event, values.scale_mul, values.scale_div, state);
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api pointer_driver_api = {
    .handle_event = pointer_handle_event,
};

void dax_pointer_defaults(uint16_t slot, struct dax_pointer_values *values) {
    const struct pointer_config *cfg = pointers[slot]->config;
    *values = cfg->defaults;
}

const char *dax_pointer_name(uint16_t slot) {
    const struct pointer_config *cfg = pointers[slot]->config;
    return cfg->name;
}

void dax_pointer_apply(uint16_t slot, const struct dax_pointer_values *values) {
    struct pointer_data *data = pointers[slot]->data;

    int32_t cos_1000 = cos_1000_of(values->rotation);
    int32_t sin_1000 = sin_1000_of(values->rotation);

    K_SPINLOCK(&data->lock) {
        data->values = *values;
        data->cos_1000 = cos_1000;
        data->sin_1000 = sin_1000;
    }
}

static int pointer_init(const struct device *dev) {
    const struct pointer_config *cfg = dev->config;
    struct pointer_data *data = dev->data;

    /* settings_load() runs later, from main(), and reports can come first. */
    data->values = cfg->defaults;
    data->cos_1000 = cos_1000_of(cfg->defaults.rotation);
    data->sin_1000 = sin_1000_of(cfg->defaults.rotation);
    return 0;
}

#define CHECK_RANGE(n, prop, min, max)                                                             \
    BUILD_ASSERT(DT_INST_PROP(n, prop) >= (min) && DT_INST_PROP(n, prop) <= (max),                 \
                 #prop " is out of range")

#define POINTER_NAME(n)                                                                            \
    COND_CODE_1(DT_INST_NODE_HAS_PROP(n, display_name), (DT_INST_PROP(n, display_name)), (NULL))

#define POINTER_INST(n)                                                                            \
    BUILD_ASSERT(DT_INST_PROP_LEN(n, x_codes) == DT_INST_PROP_LEN(n, y_codes),                     \
                 "x-codes and y-codes need the same length");                                      \
    BUILD_ASSERT(sizeof(DT_INST_PROP_OR(n, display_name, "")) - 1 <= DAX_POINTER_NAME_SIZE,        \
                 "display-name must fit DAX_POINTER_NAME_SIZE");                                   \
    CHECK_RANGE(n, scale_multiplier, 1, 65535);                                                    \
    CHECK_RANGE(n, scale_divisor, 1, 32767);                                                       \
    CHECK_RANGE(n, rotation_degrees, -360, 360);                                                   \
    CHECK_RANGE(n, active_layers, 0, INT32_MAX);                                                   \
    CHECK_RANGE(n, accel_min, DAX_POINTER_ACCEL_FACTOR_MIN, DAX_POINTER_ACCEL_FACTOR_MAX);         \
    CHECK_RANGE(n, accel_max, DAX_POINTER_ACCEL_FACTOR_MIN, DAX_POINTER_ACCEL_FACTOR_MAX);         \
    CHECK_RANGE(n, accel_speed, 0, DAX_POINTER_ACCEL_SPEED_MAX);                                   \
    static const uint16_t pointer_x_codes_##n[] = DT_INST_PROP(n, x_codes);                        \
    static const uint16_t pointer_y_codes_##n[] = DT_INST_PROP(n, y_codes);                        \
    static const struct pointer_config pointer_config_##n = {                                      \
        .slot = n,                                                                                 \
        .name = POINTER_NAME(n),                                                                   \
        .x_codes = pointer_x_codes_##n,                                                            \
        .y_codes = pointer_y_codes_##n,                                                            \
        .codes_len = DT_INST_PROP_LEN(n, x_codes),                                                 \
        .defaults =                                                                                \
            {                                                                                      \
                .scale_mul = DT_INST_PROP(n, scale_multiplier),                                    \
                .scale_div = DT_INST_PROP(n, scale_divisor),                                       \
                .rotation = DT_INST_PROP(n, rotation_degrees),                                     \
                .xy_swap = DT_INST_PROP(n, xy_swap),                                               \
                .x_invert = DT_INST_PROP(n, x_invert),                                             \
                .y_invert = DT_INST_PROP(n, y_invert),                                             \
                .xy_to_scroll = DT_INST_PROP(n, xy_to_scroll),                                     \
                .layers = DT_INST_PROP(n, active_layers),                                          \
                .called_only = DT_INST_PROP(n, called_only),                                       \
                .accel_min = DT_INST_PROP(n, accel_min),                                           \
                .accel_max = DT_INST_PROP(n, accel_max),                                           \
                .accel_speed = DT_INST_PROP(n, accel_speed),                                       \
                .accel_curve = DT_INST_ENUM_IDX(n, accel_curve),                                   \
            },                                                                                     \
    };                                                                                             \
    static struct accel_state pointer_accel_##n[DT_INST_PROP_LEN(n, x_codes)];                     \
    static struct pointer_data pointer_data_##n = {.accel = pointer_accel_##n};                    \
    DEVICE_DT_INST_DEFINE(n, pointer_init, NULL, &pointer_data_##n, &pointer_config_##n,           \
                          POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &pointer_driver_api);

DT_INST_FOREACH_STATUS_OKAY(POINTER_INST)
