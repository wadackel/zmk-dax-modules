/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * A speed curve: from how fast the ball rolls to the output's speed, through one to six points.
 * Before the first point and after the last one it is flat; between points it is a monotone cubic
 * (PCHIP tangents inside, flat at both ends), so it never overshoots a point. Free of any Zephyr
 * or ZMK dependency so it can be tested on the host.
 *
 * Stored as 4 bytes a point, in order of x: x (uint16, little-endian) then y (uint16).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DAX_CURVE_MAX_POINTS 6
#define DAX_CURVE_POINT_SIZE 4
#define DAX_CURVE_MAX_SIZE (DAX_CURVE_MAX_POINTS * DAX_CURVE_POINT_SIZE)

/* x: ball speed in tenths of a cm/s. */
#define DAX_CURVE_X_MAX 2000
/* y of a pointer curve: CPI. The top is the most the sensor takes, so no curve multiplies its
 * counts. */
#define DAX_CURVE_POINTER_Y_MIN 100
#define DAX_CURVE_POINTER_Y_MAX 4826
/* y of a scroll curve: tenths of a scroll step per inch of ball travel. */
#define DAX_CURVE_SCROLL_Y_MIN 5
#define DAX_CURVE_SCROLL_Y_MAX 2000

struct dax_curve_limits {
    uint16_t y_min;
    uint16_t y_max;
};

extern const struct dax_curve_limits dax_curve_pointer_limits;
extern const struct dax_curve_limits dax_curve_scroll_limits;

struct dax_curve {
    /* 0 for no curve. */
    uint8_t len;
    float x[DAX_CURVE_MAX_POINTS];
    float y[DAX_CURVE_MAX_POINTS];
    /* The slope at each point. */
    float m[DAX_CURVE_MAX_POINTS];
};

/* Whether the bytes are a curve within the limits: whole points, one to six, x rising strictly
 * up to DAX_CURVE_X_MAX. */
bool dax_curve_is_valid(const uint8_t *bytes, size_t len, const struct dax_curve_limits *limits);

/* Reads a curve that dax_curve_is_valid accepts; anything else leaves `len` 0. */
void dax_curve_decode(struct dax_curve *curve, const uint8_t *bytes, size_t len,
                      const struct dax_curve_limits *limits);

/* The y the curve gives at x, both in the stored units. */
float dax_curve_at(const struct dax_curve *curve, float x);

/* The highest y of any point, or 0 for no curve. The curve never goes above it. */
uint16_t dax_curve_peak(const struct dax_curve *curve);
