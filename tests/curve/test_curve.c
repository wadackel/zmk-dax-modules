/*
 * SPDX-License-Identifier: MIT
 *
 * Host tests for the speed curve. Build and run with tests/curve/run.sh.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../src/pointer/curve.h"

static int failures;
static const char *current_test;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            failures++;                                                                            \
            printf("FAIL %s:%d: %s\n", current_test, __LINE__, #condition);                        \
        }                                                                                          \
    } while (0)

#define NEAR(a, b) (fabsf((a) - (b)) < 0.01f)

/* Points as (x, y) pairs, encoded as the setting stores them. */
static size_t encode(uint8_t *bytes, const uint16_t *pairs, size_t points) {
    for (size_t i = 0; i < points * 2; i++) {
        bytes[i * 2] = pairs[i] & 0xff;
        bytes[i * 2 + 1] = pairs[i] >> 8;
    }
    return points * DAX_CURVE_POINT_SIZE;
}

static struct dax_curve curve_of(const uint16_t *pairs, size_t points) {
    uint8_t bytes[DAX_CURVE_MAX_SIZE + DAX_CURVE_POINT_SIZE];
    struct dax_curve curve;
    dax_curve_decode(&curve, bytes, encode(bytes, pairs, points), &dax_curve_pointer_limits);
    return curve;
}

static void test_one_point_is_flat(void) {
    current_test = __func__;
    struct dax_curve curve = curve_of((const uint16_t[]){100, 1800}, 1);
    CHECK(curve.len == 1);
    CHECK(NEAR(dax_curve_at(&curve, 0), 1800));
    CHECK(NEAR(dax_curve_at(&curve, 100), 1800));
    CHECK(NEAR(dax_curve_at(&curve, 2000), 1800));
    CHECK(dax_curve_peak(&curve) == 1800);
}

static void test_flat_outside_the_points(void) {
    current_test = __func__;
    struct dax_curve curve = curve_of((const uint16_t[]){50, 900, 300, 1800}, 2);
    CHECK(NEAR(dax_curve_at(&curve, 0), 900));
    CHECK(NEAR(dax_curve_at(&curve, 50), 900));
    CHECK(NEAR(dax_curve_at(&curve, 300), 1800));
    CHECK(NEAR(dax_curve_at(&curve, 1999), 1800));
}

/* Two points make a smoothstep: halfway in x is halfway in y, and it is flat at both points. */
static void test_two_points_ease_in_and_out(void) {
    current_test = __func__;
    struct dax_curve curve = curve_of((const uint16_t[]){100, 1000, 300, 2000}, 2);
    CHECK(NEAR(dax_curve_at(&curve, 200), 1500));
    /* t = 0.1: 3t^2 - 2t^3 = 0.028 */
    CHECK(NEAR(dax_curve_at(&curve, 120), 1028));
    CHECK(NEAR(dax_curve_at(&curve, 280), 1972));
}

static void test_never_overshoots(void) {
    current_test = __func__;
    /* A peak in the middle and uneven spacing, which a natural spline overshoots. */
    struct dax_curve curve =
        curve_of((const uint16_t[]){0, 300, 10, 2000, 20, 2100, 400, 600, 410, 4826, 2000, 100}, 6);
    CHECK(curve.len == 6);
    CHECK(dax_curve_peak(&curve) == 4826);
    float previous = dax_curve_at(&curve, 0);
    for (int x = 0; x <= 2000; x++) {
        float y = dax_curve_at(&curve, x);
        CHECK(y >= 100 - 0.01f && y <= 4826 + 0.01f);
        /* Rising where the points rise, from 0 to 20 and from 400 to 410. */
        if ((x > 0 && x <= 20) || (x > 400 && x <= 410)) {
            CHECK(y >= previous - 0.01f);
        }
        /* Falling where they fall. */
        if ((x > 20 && x <= 400) || x > 410) {
            CHECK(y <= previous + 0.01f);
        }
        previous = y;
    }
    for (int i = 0; i < 6; i++) {
        CHECK(NEAR(dax_curve_at(&curve, curve.x[i]), curve.y[i]));
    }
}

static void test_smooth_through_a_point(void) {
    current_test = __func__;
    struct dax_curve curve = curve_of((const uint16_t[]){0, 600, 100, 1200, 200, 1800}, 3);
    /* A straight line of points keeps the line's slope at the middle point. */
    CHECK(NEAR(curve.m[1], 6.0f));
    float left = dax_curve_at(&curve, 99.9f);
    float right = dax_curve_at(&curve, 100.1f);
    CHECK(fabsf((right - left) / 0.2f - 6.0f) < 0.1f);
}

static void test_refuses(void) {
    current_test = __func__;
    uint8_t bytes[32];
    const struct dax_curve_limits *pointer = &dax_curve_pointer_limits;
    const struct dax_curve_limits *scroll = &dax_curve_scroll_limits;

    CHECK(dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){0, 100}, 1), pointer));
    CHECK(dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){2000, 4826}, 1), pointer));
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){0, 99}, 1), pointer));
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){0, 4827}, 1), pointer));
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){2001, 1800}, 1), pointer));
    CHECK(dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){0, 5}, 1), scroll));
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){0, 4}, 1), scroll));
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){0, 2001}, 1), scroll));
    /* x must rise strictly. */
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){10, 900, 10, 1800}, 2),
                              pointer));
    CHECK(!dax_curve_is_valid(bytes, encode(bytes, (const uint16_t[]){20, 900, 10, 1800}, 2),
                              pointer));
    /* Six points at most, and whole points only. */
    const uint16_t seven[] = {0, 100, 1, 100, 2, 100, 3, 100, 4, 100, 5, 100, 6, 100};
    uint8_t long_bytes[7 * DAX_CURVE_POINT_SIZE];
    CHECK(dax_curve_is_valid(long_bytes, encode(long_bytes, seven, 6), pointer));
    CHECK(!dax_curve_is_valid(long_bytes, encode(long_bytes, seven, 7), pointer));
    CHECK(!dax_curve_is_valid(bytes, 3, pointer));
    CHECK(!dax_curve_is_valid(bytes, 0, pointer));

    struct dax_curve curve = {.len = 3};
    dax_curve_decode(&curve, bytes, 3, pointer);
    CHECK(curve.len == 0);
    CHECK(dax_curve_at(&curve, 100) == 0.0f);
    CHECK(dax_curve_peak(&curve) == 0);
}

int main(void) {
    test_one_point_is_flat();
    test_flat_outside_the_points();
    test_two_points_ease_in_and_out();
    test_never_overshoots();
    test_smooth_through_a_point();
    test_refuses();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("All curve tests passed\n");
    return 0;
}
