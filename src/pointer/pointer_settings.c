/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The pointer modes' values as typed dax settings of the `dax_pointer` owner, one slot per
 * processor, and the mouse layer's and the base speed curves', one slot each. The devicetree values
 * are the defaults, and the keys and their forms are listed in proto/dax/settings/settings.proto.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <dax/pointer.h>
#include <dax/settings.h>
#include <zmk/event_manager.h>
#include <zmk/keymap.h>

#include "pointer_internal.h"

static int put_int32(int32_t value, uint8_t *buf, size_t size) {
    if (size < sizeof(int32_t)) {
        return -ENOSPC;
    }
    sys_put_le32(value, buf);
    return sizeof(int32_t);
}

static int put_bool(bool value, uint8_t *buf, size_t size) {
    if (size < 1) {
        return -ENOSPC;
    }
    buf[0] = value;
    return 1;
}

#define VALUE_DEFAULT(name, put, field)                                                            \
    static int name(uint16_t slot, uint8_t *buf, size_t size) {                                    \
        struct dax_pointer_values defaults;                                                        \
        dax_pointer_defaults(slot, &defaults);                                                     \
        return put(defaults.field, buf, size);                                                     \
    }

VALUE_DEFAULT(rotation_default, put_int32, rotation)
VALUE_DEFAULT(xy_swap_default, put_bool, xy_swap)
VALUE_DEFAULT(x_invert_default, put_bool, x_invert)
VALUE_DEFAULT(y_invert_default, put_bool, y_invert)
VALUE_DEFAULT(xy_to_scroll_default, put_bool, xy_to_scroll)
VALUE_DEFAULT(layers_default, put_int32, layers)
VALUE_DEFAULT(called_only_default, put_bool, called_only)

/* The mouse layer has no devicetree node: it is off until a settings app turns it on. */
static const struct dax_mouse_layer_values mouse_layer_defaults = {
    .on = false, .layer = 0, .after_ms = 100, .back_ms = 500};

#define MOUSE_LAYER_DEFAULT(name, put, field)                                                      \
    static int name(uint16_t slot, uint8_t *buf, size_t size) {                                    \
        ARG_UNUSED(slot);                                                                          \
        return put(mouse_layer_defaults.field, buf, size);                                         \
    }

MOUSE_LAYER_DEFAULT(mouse_layer_on_default, put_bool, on)
MOUSE_LAYER_DEFAULT(mouse_layer_default, put_int32, layer)
MOUSE_LAYER_DEFAULT(mouse_layer_after_ms_default, put_int32, after_ms)
MOUSE_LAYER_DEFAULT(mouse_layer_back_ms_default, put_int32, back_ms)

/* A free slot has no name until a settings app gives it one: then it is a mode. */
static int name_default(uint16_t slot, uint8_t *buf, size_t size) {
    const char *name = dax_pointer_name(slot);
    if (name == NULL) {
        return -ENOENT;
    }
    size_t len = strlen(name);
    if (len > size) {
        return -ENOSPC;
    }
    memcpy(buf, name, len);
    return len;
}

static int validate_name(uint16_t slot, const uint8_t *data, size_t len);

#define NUMBER_TYPE(name, _min, _max, _default)                                                    \
    static const struct dax_setting_type name = {                                                  \
        .kind = DAX_SETTING_INT32, .min = _min, .max = _max, .default_value = _default}
#define FLAG_TYPE(name, _default)                                                                  \
    static const struct dax_setting_type name = {.kind = DAX_SETTING_BOOL,                        \
                                                 .default_value = _default}

NUMBER_TYPE(rotation_type, -360, 360, rotation_default);
FLAG_TYPE(xy_swap_type, xy_swap_default);
FLAG_TYPE(x_invert_type, x_invert_default);
FLAG_TYPE(y_invert_type, y_invert_default);
FLAG_TYPE(xy_to_scroll_type, xy_to_scroll_default);
NUMBER_TYPE(layers_type, 0, INT32_MAX, layers_default);
FLAG_TYPE(called_only_type, called_only_default);
FLAG_TYPE(mouse_layer_on_type, mouse_layer_on_default);
NUMBER_TYPE(mouse_layer_type, 0, ZMK_KEYMAP_LAYERS_LEN - 1, mouse_layer_default);
NUMBER_TYPE(mouse_layer_after_ms_type, 0, 60000, mouse_layer_after_ms_default);
NUMBER_TYPE(mouse_layer_back_ms_type, 0, 60000, mouse_layer_back_ms_default);
static const struct dax_setting_type name_type = {
    .kind = DAX_SETTING_BYTES, .default_value = name_default, .validate = validate_name};

#define POINTER_SETTING(name, key, size, type)                                                     \
    DAX_SETTING_DEFINE_TYPED_SLOTS(name, DAX_POINTER_SUBSYSTEM_ID, key, DAX_POINTER_COUNT, size,  \
                                   &type)

POINTER_SETTING(dax_pointer_name_setting, "name", DAX_POINTER_NAME_SIZE, name_type);
POINTER_SETTING(dax_pointer_rotation, "rotation", sizeof(int32_t), rotation_type);
POINTER_SETTING(dax_pointer_xy_swap, "xy_swap", 1, xy_swap_type);
POINTER_SETTING(dax_pointer_x_invert, "x_invert", 1, x_invert_type);
POINTER_SETTING(dax_pointer_y_invert, "y_invert", 1, y_invert_type);
POINTER_SETTING(dax_pointer_xy_to_scroll, "xy_to_scroll", 1, xy_to_scroll_type);
POINTER_SETTING(dax_pointer_layers, "layers", sizeof(int32_t), layers_type);
POINTER_SETTING(dax_pointer_called_only, "called_only", 1, called_only_type);

#define MOUSE_LAYER_SETTING(name, key, size, type)                                                 \
    DAX_SETTING_DEFINE_TYPED(name, DAX_POINTER_SUBSYSTEM_ID, key, size, &type)

MOUSE_LAYER_SETTING(dax_mouse_layer_on, "mouse_layer_on", 1, mouse_layer_on_type);
MOUSE_LAYER_SETTING(dax_mouse_layer, "mouse_layer", sizeof(int32_t), mouse_layer_type);
MOUSE_LAYER_SETTING(dax_mouse_layer_after_ms, "mouse_layer_after_ms", sizeof(int32_t),
                    mouse_layer_after_ms_type);
MOUSE_LAYER_SETTING(dax_mouse_layer_back_ms, "mouse_layer_back_ms", sizeof(int32_t),
                    mouse_layer_back_ms_type);

#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_SPEED)
static int validate_pointer_curve(uint16_t slot, const uint8_t *data, size_t len) {
    ARG_UNUSED(slot);
    return dax_curve_is_valid(data, len, &dax_curve_pointer_limits) ? 0 : -EINVAL;
}

static int validate_scroll_curve(uint16_t slot, const uint8_t *data, size_t len) {
    ARG_UNUSED(slot);
    return dax_curve_is_valid(data, len, &dax_curve_scroll_limits) ? 0 : -EINVAL;
}

static int base_pointer_curve_default(uint16_t slot, uint8_t *buf, size_t size) {
    ARG_UNUSED(slot);
    return dax_pointer_base_curve_default(DAX_CURVE_POINTER, buf, size);
}

static int base_scroll_curve_default(uint16_t slot, uint8_t *buf, size_t size) {
    ARG_UNUSED(slot);
    return dax_pointer_base_curve_default(DAX_CURVE_SCROLL, buf, size);
}

/* A mode's curve has no default: an unset one is "unchanged", and a reset puts that back. */
static const struct dax_setting_type pointer_curve_type = {.kind = DAX_SETTING_BYTES,
                                                           .validate = validate_pointer_curve};
static const struct dax_setting_type scroll_curve_type = {.kind = DAX_SETTING_BYTES,
                                                          .validate = validate_scroll_curve};
static const struct dax_setting_type base_pointer_curve_type = {
    .kind = DAX_SETTING_BYTES,
    .default_value = base_pointer_curve_default,
    .validate = validate_pointer_curve};
static const struct dax_setting_type base_scroll_curve_type = {
    .kind = DAX_SETTING_BYTES,
    .default_value = base_scroll_curve_default,
    .validate = validate_scroll_curve};

POINTER_SETTING(dax_pointer_pointer_curve, "pointer_curve", DAX_CURVE_MAX_SIZE, pointer_curve_type);
POINTER_SETTING(dax_pointer_scroll_curve, "scroll_curve", DAX_CURVE_MAX_SIZE, scroll_curve_type);
DAX_SETTING_DEFINE_TYPED(dax_pointer_base_pointer_curve, DAX_POINTER_SUBSYSTEM_ID,
                         "base_pointer_curve", DAX_CURVE_MAX_SIZE, &base_pointer_curve_type);
DAX_SETTING_DEFINE_TYPED(dax_pointer_base_scroll_curve, DAX_POINTER_SUBSYSTEM_ID,
                         "base_scroll_curve", DAX_CURVE_MAX_SIZE, &base_scroll_curve_type);

/* A curve the setting holds, or one of length 0 for an unset slot without a default. */
static void read_curve(const struct dax_setting *setting, uint16_t slot,
                       const struct dax_curve_limits *limits, struct dax_curve *curve) {
    uint8_t bytes[DAX_CURVE_MAX_SIZE];
    int len = dax_setting_read(setting, slot, bytes, sizeof(bytes), NULL);
    dax_curve_decode(curve, bytes, MAX(len, 0), limits);
}

static void refresh_curves(void) {
    struct dax_curve curves[DAX_CURVE_KINDS];
    for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
        read_curve(&dax_pointer_pointer_curve, slot, &dax_curve_pointer_limits,
                   &curves[DAX_CURVE_POINTER]);
        read_curve(&dax_pointer_scroll_curve, slot, &dax_curve_scroll_limits,
                   &curves[DAX_CURVE_SCROLL]);
        dax_pointer_speed_set_mode(slot, curves);
    }
    read_curve(&dax_pointer_base_pointer_curve, 0, &dax_curve_pointer_limits,
               &curves[DAX_CURVE_POINTER]);
    read_curve(&dax_pointer_base_scroll_curve, 0, &dax_curve_scroll_limits,
               &curves[DAX_CURVE_SCROLL]);
    dax_pointer_speed_set_base(curves);
    dax_pointer_speed_curves_done();
}
#endif

/* The name a slot shows, read without checking it, so that checking one name never reads
 * another through its own check. The length, or 0 when the slot has none. */
static size_t shown_name(uint16_t slot, uint8_t *buf, size_t size) {
    int len = dax_setting_get(&dax_pointer_name_setting, slot, buf, size);
    if (len < 0) {
        len = name_default(slot, buf, size);
    }
    return len < 0 ? 0 : len;
}

/* A name is 1 to DAX_POINTER_NAME_SIZE bytes without a NUL, and no other slot shows it or has it
 * from the devicetree, so a reset to a devicetree name never repeats one. */
static int validate_name(uint16_t slot, const uint8_t *data, size_t len) {
    if (len == 0 || len > DAX_POINTER_NAME_SIZE || memchr(data, '\0', len) != NULL) {
        return -EINVAL;
    }
    for (uint16_t other = 0; other < DAX_POINTER_COUNT; other++) {
        if (other == slot) {
            continue;
        }
        uint8_t name[DAX_POINTER_NAME_SIZE];
        size_t name_len = shown_name(other, name, sizeof(name));
        const char *given = dax_pointer_name(other);
        if ((name_len == len && memcmp(name, data, len) == 0) ||
            (given != NULL && strlen(given) == len && memcmp(given, data, len) == 0)) {
            return -EINVAL;
        }
    }
    return 0;
}

/* An unset slot, or one whose stored value its type refuses, reads as its default. */
static void read_slot(uint16_t slot, struct dax_pointer_values *values) {
    struct dax_pointer_values d;
    dax_pointer_defaults(slot, &d);
    *values = (struct dax_pointer_values){
        .rotation = dax_setting_read_int32(&dax_pointer_rotation, slot, d.rotation),
        .xy_swap = dax_setting_read_bool(&dax_pointer_xy_swap, slot, d.xy_swap),
        .x_invert = dax_setting_read_bool(&dax_pointer_x_invert, slot, d.x_invert),
        .y_invert = dax_setting_read_bool(&dax_pointer_y_invert, slot, d.y_invert),
        .xy_to_scroll = dax_setting_read_bool(&dax_pointer_xy_to_scroll, slot, d.xy_to_scroll),
        .layers = dax_setting_read_int32(&dax_pointer_layers, slot, d.layers),
        .called_only = dax_setting_read_bool(&dax_pointer_called_only, slot, d.called_only),
    };
}

static void read_mouse_layer(struct dax_mouse_layer_values *values) {
    const struct dax_mouse_layer_values *d = &mouse_layer_defaults;
    *values = (struct dax_mouse_layer_values){
        .on = dax_setting_read_bool(&dax_mouse_layer_on, 0, d->on),
        .layer = dax_setting_read_int32(&dax_mouse_layer, 0, d->layer),
        .after_ms = dax_setting_read_int32(&dax_mouse_layer_after_ms, 0, d->after_ms),
        .back_ms = dax_setting_read_int32(&dax_mouse_layer_back_ms, 0, d->back_ms),
    };
}

static void refresh_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
        struct dax_pointer_values values;
        read_slot(slot, &values);
        dax_pointer_apply(slot, &values);
    }
    struct dax_mouse_layer_values mouse_layer;
    read_mouse_layer(&mouse_layer);
    dax_mouse_layer_apply(&mouse_layer);
#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_SPEED)
    refresh_curves();
#endif
}

static K_WORK_DEFINE(refresh_work, refresh_work_handler);

static int pointer_settings_listener(const zmk_event_t *eh) {
    const struct dax_setting_changed *changed = as_dax_setting_changed(eh);

    /* Settings are read from the work queue: this listener runs inside the write that raised it. */
    if (changed == NULL || strcmp(changed->owner, DAX_POINTER_SUBSYSTEM_ID) == 0) {
        k_work_submit(&refresh_work);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dax_pointer_settings, pointer_settings_listener);
ZMK_SUBSCRIPTION(dax_pointer_settings, dax_setting_changed);
ZMK_SUBSCRIPTION(dax_pointer_settings, dax_settings_loaded);
