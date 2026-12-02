/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The mouse layer: a layer held while the pointing device moves, one setting of the whole
 * `dax_pointer` owner. The rules for which key ends it are adapted from cormoran's
 * zmk-module-runtime-input-processor (MIT).
 *
 * CMakeLists.txt links this file after the combo engines, so that its position listener sees only
 * the keys that did not make a combo; a combo reports itself through dax_pointer_combo_pressed.
 */

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <dax/pointer.h>
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/hid.h>
#include <zmk/keymap.h>
#include <zmk/keys.h>

#include "pointer_internal.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

static struct k_spinlock lock;
/* Under `lock`: written by dax_mouse_layer_apply, read on every report. Off until settings load. */
static struct dax_mouse_layer_values values = {.after_ms = 100, .back_ms = 500};

/* Milliseconds since boot, truncated to 32 bits: differences stay right across the wrap. */
static atomic_t last_keypress_ms;
static atomic_t last_move_ms;
/* Read by the input thread; changed only on the system work queue, as is `active_layer_id`. */
static atomic_t layer_active;
/* The id switched on, so the same layer goes off even if the setting changed since. */
static zmk_keymap_layer_id_t active_layer_id;

static uint32_t now_ms(void) { return k_uptime_get_32(); }

static struct dax_mouse_layer_values current(void) {
    struct dax_mouse_layer_values copy;
    K_SPINLOCK(&lock) { copy = values; }
    return copy;
}

static void layer_off(void) {
    if (!atomic_get(&layer_active)) {
        return;
    }
    atomic_set(&layer_active, false);
    int ret = zmk_keymap_layer_deactivate(active_layer_id, false);
    if (ret < 0) {
        LOG_WRN("Mouse layer %u could not go off: %d", active_layer_id, ret);
    }
}

static void deactivate_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(deactivate_work, deactivate_work_handler);

/* Goes off `back_ms` after the last movement, unless a mode is called: fine positioning pauses to
 * aim, and a click after the pause must still land on the layer. The end of the call reschedules
 * this. */
static void deactivate_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    if (!atomic_get(&layer_active) || dax_pointer_any_mode_called()) {
        return;
    }
    uint32_t back_ms = current().back_ms;
    uint32_t since = now_ms() - (uint32_t)atomic_get(&last_move_ms);
    if (since < back_ms) {
        k_work_reschedule(&deactivate_work, K_MSEC(back_ms - since));
        return;
    }
    layer_off();
}

static bool layer_in_keymap(zmk_keymap_layer_id_t id) {
    for (int index = 0; index < ZMK_KEYMAP_LAYERS_LEN; index++) {
        if (zmk_keymap_layer_index_to_id(index) == id) {
            return true;
        }
    }
    return false;
}

static void activate_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    if (atomic_get(&layer_active)) {
        return;
    }
    struct dax_mouse_layer_values now = current();
    if (!now.on) {
        return;
    }
    zmk_keymap_layer_id_t id = now.layer;
    /* A removed or reserved layer is in no position: there is no layer to hold. */
    if (!layer_in_keymap(id)) {
        return;
    }
    int ret = zmk_keymap_layer_activate(id, false);
    if (ret < 0) {
        LOG_WRN("Mouse layer %u could not go on: %d", id, ret);
        return;
    }
    active_layer_id = id;
    atomic_set(&layer_active, true);
    k_work_reschedule(&deactivate_work, K_MSEC(now.back_ms));
}

static K_WORK_DEFINE(activate_work, activate_work_handler);

void dax_mouse_layer_moved(void) {
    uint32_t now = now_ms();
    atomic_set(&last_move_ms, now);
    if (atomic_get(&layer_active)) {
        return;
    }
    struct dax_mouse_layer_values copy = current();
    if (copy.on && now - (uint32_t)atomic_get(&last_keypress_ms) >= copy.after_ms) {
        k_work_submit(&activate_work);
    }
}

void dax_mouse_layer_calls_changed(void) {
    if (!atomic_get(&layer_active) || dax_pointer_any_mode_called()) {
        return;
    }
    /* The call's end counts as movement, so a click right after releasing a mode still lands. */
    atomic_set(&last_move_ms, now_ms());
    k_work_reschedule(&deactivate_work, K_MSEC(current().back_ms));
}

void dax_mouse_layer_apply(const struct dax_mouse_layer_values *next) {
    bool changed = false;
    K_SPINLOCK(&lock) {
        changed = values.on != next->on || values.layer != next->layer;
        values = *next;
    }
    /* The held layer may no longer be the one the values name. */
    if (changed) {
        k_work_cancel_delayable(&deactivate_work);
        layer_off();
    }
}

#define MODE_DEVICE(node) DEVICE_DT_GET(node),

bool dax_pointer_calls_mode(const struct zmk_behavior_binding *binding) {
#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_MODE)
    static const struct device *const modes[] = {
        DT_FOREACH_STATUS_OKAY(dax_behavior_pointer_mode, MODE_DEVICE)};
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    for (size_t i = 0; dev && i < ARRAY_SIZE(modes); i++) {
        if (dev == modes[i]) {
            return true;
        }
    }
#else
    ARG_UNUSED(binding);
#endif
    return false;
}

/* A keymap that never names &trans or &kp drops the node, and then no key can be bound to it. */
static bool is_transparent(const struct zmk_behavior_binding *binding) {
#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(trans))
    return zmk_behavior_get_binding(binding->behavior_dev) ==
           DEVICE_DT_GET(DT_NODELABEL(trans));
#else
    return false;
#endif
}

static bool plays_modifier(const struct zmk_behavior_binding *binding) {
#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(kp))
    if (zmk_behavior_get_binding(binding->behavior_dev) != DEVICE_DT_GET(DT_NODELABEL(kp))) {
        return false;
    }
    uint16_t page = ZMK_HID_USAGE_PAGE(binding->param1);
    return is_mod(page ? page : HID_USAGE_KEY, ZMK_HID_USAGE_ID(binding->param1));
#else
    return false;
#endif
}

/* What the key does with the layers that are on now: the binding of the highest one that is not
 * transparent there, or NULL. */
static const struct zmk_behavior_binding *resolved_binding(uint32_t position) {
    for (int index = ZMK_KEYMAP_LAYERS_LEN - 1; index >= 0; index--) {
        zmk_keymap_layer_id_t id = zmk_keymap_layer_index_to_id(index);
        if (id == ZMK_KEYMAP_LAYER_ID_INVAL || !zmk_keymap_layer_active(id)) {
            continue;
        }
        const struct zmk_behavior_binding *binding =
            zmk_keymap_get_layer_binding_at_idx(id, position);
        if (binding && !is_transparent(binding)) {
            return binding;
        }
    }
    return NULL;
}

/* A key bound on the held layer belongs to it; a modifier is held for the movement, and a mode
 * call is pressed before it. Any other key ends the layer. */
static bool keeps_layer(zmk_keymap_layer_id_t layer, uint32_t position) {
    const struct zmk_behavior_binding *held = zmk_keymap_get_layer_binding_at_idx(layer, position);
    if (held && !is_transparent(held)) {
        return true;
    }
    const struct zmk_behavior_binding *binding = resolved_binding(position);
    return binding && (plays_modifier(binding) || dax_pointer_calls_mode(binding));
}

void dax_pointer_combo_pressed(const struct zmk_behavior_binding *binding) {
    if (atomic_get(&layer_active) && !dax_pointer_calls_mode(binding)) {
        k_work_cancel_delayable(&deactivate_work);
        layer_off();
    }
}

static int mouse_layer_position_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (ev == NULL || !ev->state || !atomic_get(&layer_active)) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    if (!keeps_layer(active_layer_id, ev->position)) {
        k_work_cancel_delayable(&deactivate_work);
        layer_off();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

static int mouse_layer_keycode_listener(const zmk_event_t *eh) {
    const struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);
    if (ev != NULL && ev->state) {
        atomic_set(&last_keypress_ms, now_ms());
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dax_mouse_layer_position, mouse_layer_position_listener);
ZMK_SUBSCRIPTION(dax_mouse_layer_position, zmk_position_state_changed);
ZMK_LISTENER(dax_mouse_layer_keycode, mouse_layer_keycode_listener);
ZMK_SUBSCRIPTION(dax_mouse_layer_keycode, zmk_keycode_state_changed);
