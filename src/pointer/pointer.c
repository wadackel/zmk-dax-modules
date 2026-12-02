/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The dax pointer processor. The order of the steps and the rotation are adapted from cormoran's
 * zmk-module-runtime-input-processor (MIT), without its inertia, axis snap and temporary-config
 * behaviors. Each processor is a pointer mode: it applies while its condition holds or a key
 * calls it. It changes a report's direction only; the speed step (speed.c) sets how fast it goes.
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
#include <zmk/event_manager.h>
#include <zmk/events/layer_state_changed.h>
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

/*
 * When each mode came on, by a call and by its own condition: a count that grows with every mode
 * that comes on, 0 while it is off. Kept as things happen rather than worked out on each report,
 * since two modes that come on between two reports must still keep their order.
 */
static struct k_spinlock rank_lock;
static uint32_t on_count;
static uint32_t called_since[DAX_POINTER_COUNT];
static uint32_t condition_since[DAX_POINTER_COUNT];

static void note_on(uint32_t *since, bool on) {
    if (!on) {
        *since = 0;
    } else if (*since == 0) {
        *since = ++on_count;
    }
}

static void update_called(uint16_t slot) {
    bool called = dax_pointer_mode_called(slot);
    K_SPINLOCK(&rank_lock) { note_on(&called_since[slot], called); }
}

/* In slot order, so modes that are on from the start rank by their place in the list. */
static void update_conditions(void) {
    for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
        struct pointer_data *data = pointers[slot]->data;
        struct dax_pointer_values values;
        K_SPINLOCK(&data->lock) { values = data->values; }
        bool on = !values.called_only && on_active_layer(values.layers);
        K_SPINLOCK(&rank_lock) { note_on(&condition_since[slot], on); }
    }
}

uint32_t dax_pointer_mode_rank(uint16_t slot) {
    uint32_t rank = 0;
    if (slot >= DAX_POINTER_COUNT) {
        return 0;
    }
    K_SPINLOCK(&rank_lock) {
        rank = called_since[slot] != 0 ? BIT(31) | called_since[slot] : condition_since[slot];
    }
    return rank;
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
    update_called(slot);
    dax_mouse_layer_calls_changed();
}

void dax_pointer_mode_toggle(uint16_t slot) {
    if (slot >= DAX_POINTER_COUNT) {
        return;
    }
    atomic_xor(&toggled, BIT(slot));
    update_called(slot);
    dax_mouse_layer_calls_changed();
}

static int pointer_handle_event(const struct device *dev, struct input_event *event,
                                uint32_t param1, uint32_t param2,
                                struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    ARG_UNUSED(state);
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
    bool on = values.called_only ? false : on_active_layer(values.layers);
    if (!on && !dax_pointer_mode_called(cfg->slot)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    bool is_x = x_index >= 0;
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
    update_conditions();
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
    CHECK_RANGE(n, rotation_degrees, -360, 360);                                                   \
    CHECK_RANGE(n, active_layers, 0, INT32_MAX);                                                   \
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
                .rotation = DT_INST_PROP(n, rotation_degrees),                                     \
                .xy_swap = DT_INST_PROP(n, xy_swap),                                               \
                .x_invert = DT_INST_PROP(n, x_invert),                                             \
                .y_invert = DT_INST_PROP(n, y_invert),                                             \
                .xy_to_scroll = DT_INST_PROP(n, xy_to_scroll),                                     \
                .layers = DT_INST_PROP(n, active_layers),                                          \
                .called_only = DT_INST_PROP(n, called_only),                                       \
            },                                                                                     \
    };                                                                                             \
    static struct pointer_data pointer_data_##n;                                                   \
    DEVICE_DT_INST_DEFINE(n, pointer_init, NULL, &pointer_data_##n, &pointer_config_##n,           \
                          POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &pointer_driver_api);

DT_INST_FOREACH_STATUS_OKAY(POINTER_INST)

static int pointer_layer_listener(const zmk_event_t *eh) {
    ARG_UNUSED(eh);
    update_conditions();
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dax_pointer_layers, pointer_layer_listener);
ZMK_SUBSCRIPTION(dax_pointer_layers, zmk_layer_state_changed);
