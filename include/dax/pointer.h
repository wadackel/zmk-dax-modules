/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The dax pointer processor (dax,input-processor-pointer) and its settings, the `dax_pointer`
 * owner. A processor is a slot, numbered in devicetree instance order, and a pointer mode: keys
 * call it through dax,behavior-pointer-mode by that number. The mouse layer, held while the device
 * moves, is one setting of the whole owner, and so are the base speed curves of the speed step
 * (dax,input-processor-speed).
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

/* What a processor does to a report's direction. Each field is one key of the owner. How fast the
 * pointer goes is the speed step's, from the curves. */
struct dax_pointer_values {
    int32_t rotation;
    bool xy_swap;
    bool x_invert;
    bool y_invert;
    bool xy_to_scroll;
    /* Bit n is the layer with id n; 0 means every layer. */
    uint32_t layers;
    /* Off unless a key calls it; `layers` is then passed over. */
    bool called_only;
};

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
/* 0 while the mode is off. While it is on, a mode a call turned on ranks above one that is on only
 * by its own condition, and among modes of one kind the one that came on last ranks highest. */
uint32_t dax_pointer_mode_rank(uint16_t slot);
/* Whether the binding calls a mode, so pressing it keeps the mouse layer. */
bool dax_pointer_calls_mode(const struct zmk_behavior_binding *binding);
/* A combo fired: like a key press, it ends the mouse layer unless it calls a mode. */
void dax_pointer_combo_pressed(const struct zmk_behavior_binding *binding);

/* The resolution the speed step has the sensor at, in CPI: what a count is worth. Only with
 * CONFIG_ZMK_DAX_POINTER_SPEED. */
uint16_t dax_pointer_sensor_cpi(void);
