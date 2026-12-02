/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The dax pointer processor (dax,input-processor-pointer) and its settings, the `dax_pointer`
 * owner. A processor is a slot, numbered in devicetree instance order, and a pointer mode: keys
 * call it through dax,behavior-pointer-mode by that number. The mouse layer, held while the device
 * moves, is one setting of the whole owner.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>

#include <zmk/behavior.h>

#define DAX_POINTER_SUBSYSTEM_ID "dax_pointer"
#define DAX_POINTER_COUNT DT_NUM_INST_STATUS_OKAY(dax_input_processor_pointer)
/* The most bytes in a mode's name, which the `name` setting holds. */
#define DAX_POINTER_NAME_SIZE 24

/* What a processor does to a report. Each field is one key of the owner. */
struct dax_pointer_values {
    int32_t scale_mul;
    int32_t scale_div;
    int32_t rotation;
    bool xy_swap;
    bool x_invert;
    bool y_invert;
    bool xy_to_scroll;
    /* Bit n is the layer with id n; 0 means every layer. */
    uint32_t layers;
    /* Off unless a key calls it; `layers` is then passed over. */
    bool called_only;
    /* Acceleration: the scale is multiplied by accel_min percent at rest, going along accel_curve
     * to accel_max percent at accel_speed and staying there above it. The speed is in the counts
     * this processor takes per second. Both factors at 100 turn it off. It waits while another
     * mode, on any listener, turns movement into scrolling. */
    int32_t accel_min;
    int32_t accel_max;
    int32_t accel_speed;
    int32_t accel_curve;
};

/* Both acceleration factors at x1: the processor scales as it did without acceleration. */
#define DAX_POINTER_ACCEL_OFF 100
/* The range of an acceleration factor, in percent: x0.01 to x10. */
#define DAX_POINTER_ACCEL_FACTOR_MIN 1
#define DAX_POINTER_ACCEL_FACTOR_MAX 1000
/* The fastest speed a curve names, in counts per second. */
#define DAX_POINTER_ACCEL_SPEED_MAX 1000000
/* accel_curve, in the order of the devicetree enum. */
#define DAX_POINTER_ACCEL_CURVE_SMOOTH 0
#define DAX_POINTER_ACCEL_CURVE_LINEAR 1

/* The layer held while the device moves. Each field is one key of the owner, with one slot. */
struct dax_mouse_layer_values {
    bool on;
    /* A layer id. */
    uint8_t layer;
    uint16_t after_ms;
    uint16_t back_ms;
};

/* The devicetree's values for the slot, which are its defaults. */
void dax_pointer_defaults(uint16_t slot, struct dax_pointer_values *values);
/* The devicetree's display-name, or NULL for a slot that has none: a mode made at runtime. */
const char *dax_pointer_name(uint16_t slot);
/* Makes the slot's processor use these values from its next report on. Not for an ISR. */
void dax_pointer_apply(uint16_t slot, const struct dax_pointer_values *values);
void dax_mouse_layer_apply(const struct dax_mouse_layer_values *values);

/* A call from dax,behavior-pointer-mode: a hold is on while pressed, a toggle flips on each press.
 * A slot past the processors is ignored. */
void dax_pointer_mode_hold(uint16_t slot, bool pressed);
void dax_pointer_mode_toggle(uint16_t slot);
/* Whether a hold or a toggle has the slot on. */
bool dax_pointer_mode_called(uint16_t slot);
/* Whether the binding calls a mode, so pressing it keeps the mouse layer. */
bool dax_pointer_calls_mode(const struct zmk_behavior_binding *binding);
/* A combo fired: like a key press, it ends the mouse layer unless it calls a mode. */
void dax_pointer_combo_pressed(const struct zmk_behavior_binding *binding);
