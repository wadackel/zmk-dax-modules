/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 */

#include "curve.h"

const struct dax_curve_limits dax_curve_pointer_limits = {
    .y_min = DAX_CURVE_POINTER_Y_MIN,
    .y_max = DAX_CURVE_POINTER_Y_MAX,
};

const struct dax_curve_limits dax_curve_scroll_limits = {
    .y_min = DAX_CURVE_SCROLL_Y_MIN,
    .y_max = DAX_CURVE_SCROLL_Y_MAX,
};

static uint16_t get_le16(const uint8_t *bytes) { return (uint16_t)(bytes[0] | (bytes[1] << 8)); }

bool dax_curve_is_valid(const uint8_t *bytes, size_t len, const struct dax_curve_limits *limits) {
    if (len == 0 || len > DAX_CURVE_MAX_SIZE || len % DAX_CURVE_POINT_SIZE != 0) {
        return false;
    }
    for (size_t i = 0; i < len / DAX_CURVE_POINT_SIZE; i++) {
        const uint8_t *point = &bytes[i * DAX_CURVE_POINT_SIZE];
        uint16_t x = get_le16(point);
        uint16_t y = get_le16(point + 2);

        if (x > DAX_CURVE_X_MAX || y < limits->y_min || y > limits->y_max) {
            return false;
        }
        if (i > 0 && x <= get_le16(point - DAX_CURVE_POINT_SIZE)) {
            return false;
        }
    }
    return true;
}

/*
 * Fritsch-Butland's weighted harmonic mean, as PCHIP takes it: zero where the curve turns, so a
 * point that is a peak or a dip stays one. Catmull-Rom or a natural spline would overshoot a point
 * and give, between two flat stretches, a speed none of the points has.
 */
static void set_slopes(struct dax_curve *curve) {
    uint8_t n = curve->len;

    curve->m[0] = 0.0f;
    curve->m[n - 1] = 0.0f;
    for (uint8_t i = 1; i + 1 < n; i++) {
        float h0 = curve->x[i] - curve->x[i - 1];
        float h1 = curve->x[i + 1] - curve->x[i];
        float d0 = (curve->y[i] - curve->y[i - 1]) / h0;
        float d1 = (curve->y[i + 1] - curve->y[i]) / h1;

        if (d0 * d1 <= 0.0f) {
            curve->m[i] = 0.0f;
            continue;
        }
        float w0 = 2.0f * h1 + h0;
        float w1 = h1 + 2.0f * h0;
        curve->m[i] = (w0 + w1) / (w0 / d0 + w1 / d1);
    }
}

void dax_curve_decode(struct dax_curve *curve, const uint8_t *bytes, size_t len,
                      const struct dax_curve_limits *limits) {
    curve->len = 0;
    if (!dax_curve_is_valid(bytes, len, limits)) {
        return;
    }
    uint8_t n = len / DAX_CURVE_POINT_SIZE;
    for (uint8_t i = 0; i < n; i++) {
        curve->x[i] = get_le16(&bytes[i * DAX_CURVE_POINT_SIZE]);
        curve->y[i] = get_le16(&bytes[i * DAX_CURVE_POINT_SIZE + 2]);
    }
    curve->len = n;
    set_slopes(curve);
}

float dax_curve_at(const struct dax_curve *curve, float x) {
    uint8_t n = curve->len;

    if (n == 0) {
        return 0.0f;
    }
    if (x <= curve->x[0]) {
        return curve->y[0];
    }
    if (x >= curve->x[n - 1]) {
        return curve->y[n - 1];
    }
    uint8_t i = 0;
    while (x >= curve->x[i + 1]) {
        i++;
    }
    float h = curve->x[i + 1] - curve->x[i];
    float t = (x - curve->x[i]) / h;
    float t2 = t * t;
    float t3 = t2 * t;

    return (2.0f * t3 - 3.0f * t2 + 1.0f) * curve->y[i] + (t3 - 2.0f * t2 + t) * h * curve->m[i] +
           (-2.0f * t3 + 3.0f * t2) * curve->y[i + 1] + (t3 - t2) * h * curve->m[i + 1];
}

uint16_t dax_curve_peak(const struct dax_curve *curve) {
    float peak = 0.0f;

    for (uint8_t i = 0; i < curve->len; i++) {
        if (curve->y[i] > peak) {
            peak = curve->y[i];
        }
    }
    return (uint16_t)peak;
}
