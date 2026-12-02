/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * What the pointer processors, the speed step, the mouse layer and the settings tell each other.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "curve.h"

/* A processor saw movement. From the input thread. */
void dax_mouse_layer_moved(void);
/* A call to a mode started or ended. */
void dax_mouse_layer_calls_changed(void);
bool dax_pointer_any_mode_called(void);

enum dax_curve_kind {
    DAX_CURVE_POINTER,
    DAX_CURVE_SCROLL,
    DAX_CURVE_KINDS,
};

/* The slot a speed report names when the base curve is in use. */
#define DAX_POINTER_BASE_SLOT 0xFF

/* The base curves' defaults from the devicetree, as stored: the length, or a negative errno. */
int dax_pointer_base_curve_default(enum dax_curve_kind kind, uint8_t *buf, size_t size);
/* The curves the settings hold; a mode whose curve is unchanged has one of length 0. Not for an
 * ISR. */
void dax_pointer_speed_set_base(const struct dax_curve curves[DAX_CURVE_KINDS]);
void dax_pointer_speed_set_mode(uint16_t slot, const struct dax_curve curves[DAX_CURVE_KINDS]);
/* Picks the sensor's resolution from the curves set so far and gives it to the sensor. */
void dax_pointer_speed_curves_done(void);
/* Speed reports to a client, off until it asks. */
void dax_pointer_speed_reports(bool on);

/* What the speed step reports while reports are on: the ball speed it measured, the curve it used
 * and what that curve gave there. */
struct dax_pointer_speed_report {
    enum dax_curve_kind kind;
    /* A mode slot, or DAX_POINTER_BASE_SLOT. */
    uint8_t slot;
    /* Tenths of a cm/s. */
    uint16_t speed;
    /* In the curve's y unit: CPI, or tenths of a scroll step per inch. */
    uint16_t value;
};

/* Takes a report to a client (pointer_rpc.c) or to a test. Called from ZMK's low priority work
 * queue. */
void dax_pointer_rpc_speed(const struct dax_pointer_speed_report *report);
