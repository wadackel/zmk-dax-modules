/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The speed step (dax,input-processor-speed): sets how fast the pointer and scrolling go, from the
 * ball's speed through a curve. The curve is the base curve, or the curve of the mode that wins:
 * among the modes that are on and set a curve of that kind, the one dax_pointer_mode_rank ranks
 * highest. It runs after every pointer processor, so a report it sees as scrolling was turned into
 * scrolling by a mode, and the scroll curve applies to it.
 *
 * The sensor runs at the lowest resolution it takes at or above the highest point of every pointer
 * curve, so every curve only scales its counts down: none moves in coarse steps.
 */

#define DT_DRV_COMPAT dax_input_processor_speed

#include <math.h>
#include <string.h>

#include <drivers/input_processor.h>
#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <dax/pointer.h>
#include <zmk/workqueue.h>

#include "pointer_internal.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
             "Exactly one dax,input-processor-speed node is supported");

#define SPEED_NODE DT_DRV_INST(0)

/* What the PAW3222 takes: 16 to 127 steps of 38 CPI. */
#define SENSOR_CPI_STEP 38
#define SENSOR_CPI_MIN (16 * SENSOR_CPI_STEP)
#define SENSOR_CPI_MAX (127 * SENSOR_CPI_STEP)
BUILD_ASSERT(SENSOR_CPI_MAX == DAX_CURVE_POINTER_Y_MAX, "a pointer curve stops where the sensor does");

#if DT_INST_NODE_HAS_PROP(0, sensor)
#define SENSOR_NODE DT_INST_PHANDLE(0, sensor)
BUILD_ASSERT(DT_NODE_HAS_COMPAT(SENSOR_NODE, pixart_paw3222), "the sensor must be a PAW3222");
/* The driver exports this symbol but keeps its header private to its own library. */
int paw32xx_set_resolution(const struct device *dev, uint16_t res_cpi);
#endif

/*
 * The ball's speed is what it moved over the last WINDOW_MS. From one report to the next, the time
 * between them jitters and a slow ball moves a count now and then, so a speed per report would
 * jump about. A report's distance is spread over the time since the one before it, and the window
 * takes the part of each that falls in it: counting whole reports instead would make the speed
 * jump by one report's worth as reports cross the window's edge.
 */
#define WINDOW_US (60 * (int64_t)USEC_PER_MSEC)
/* More reports than this within the window shorten it to what the samples cover. */
#define SAMPLES 32
#define REPORT_INTERVAL_US (50 * (int64_t)USEC_PER_MSEC)
/* From counts a microsecond at 1 CPI to tenths of a cm/s. */
#define TENTHS_CM_S_PER_INCH_US (2.54f * 10.0f * USEC_PER_SEC)

/* ---- The curves, from the settings ---- */

static struct k_spinlock curves_lock;
static struct dax_curve base_curves[DAX_CURVE_KINDS];
static struct dax_curve mode_curves[DAX_POINTER_COUNT][DAX_CURVE_KINDS];
static atomic_t sensor_cpi;

#define CURVE_BYTES(node, prop, idx)                                                               \
    (DT_PROP_BY_IDX(node, prop, idx) & 0xff), (DT_PROP_BY_IDX(node, prop, idx) >> 8),
#define CHECK_CURVE_VALUE(node, prop, idx, y_min, y_max)                                           \
    BUILD_ASSERT((idx) % 2 == 0 ? DT_PROP_BY_IDX(node, prop, idx) <= DAX_CURVE_X_MAX               \
                                : (DT_PROP_BY_IDX(node, prop, idx) >= (y_min) &&                   \
                                   DT_PROP_BY_IDX(node, prop, idx) <= (y_max)),                    \
                 #prop " has a point out of range");                                   \
    BUILD_ASSERT((idx) < 2 || (idx) % 2 == 1 ||                                                    \
                     DT_PROP_BY_IDX(node, prop, idx) >                                             \
                         DT_PROP_BY_IDX(node, prop, UTIL_DEC(UTIL_DEC(idx))),                      \
                 #prop " needs x to rise from point to point");
#define CHECK_CURVE(prop, y_min, y_max)                                                          \
    BUILD_ASSERT(DT_PROP_LEN(SPEED_NODE, prop) % 2 == 0 && DT_PROP_LEN(SPEED_NODE, prop) >= 2 &&   \
                     DT_PROP_LEN(SPEED_NODE, prop) <= 2 * DAX_CURVE_MAX_POINTS,                    \
                 #prop " is one to six x, y pairs");                                               \
    DT_FOREACH_PROP_ELEM_VARGS(SPEED_NODE, prop, CHECK_CURVE_VALUE, y_min, y_max)

CHECK_CURVE(pointer_curve, DAX_CURVE_POINTER_Y_MIN, DAX_CURVE_POINTER_Y_MAX)
CHECK_CURVE(scroll_curve, DAX_CURVE_SCROLL_Y_MIN, DAX_CURVE_SCROLL_Y_MAX)

static const uint8_t default_pointer_curve[] = {
    DT_FOREACH_PROP_ELEM(SPEED_NODE, pointer_curve, CURVE_BYTES)};
static const uint8_t default_scroll_curve[] = {
    DT_FOREACH_PROP_ELEM(SPEED_NODE, scroll_curve, CURVE_BYTES)};

static const struct dax_curve_limits *limits_of(enum dax_curve_kind kind) {
    return kind == DAX_CURVE_SCROLL ? &dax_curve_scroll_limits : &dax_curve_pointer_limits;
}

int dax_pointer_base_curve_default(enum dax_curve_kind kind, uint8_t *buf, size_t size) {
    const uint8_t *bytes = kind == DAX_CURVE_SCROLL ? default_scroll_curve : default_pointer_curve;
    size_t len = kind == DAX_CURVE_SCROLL ? sizeof(default_scroll_curve)
                                          : sizeof(default_pointer_curve);
    if (len > size) {
        return -ENOSPC;
    }
    memcpy(buf, bytes, len);
    return len;
}

void dax_pointer_speed_set_base(const struct dax_curve curves[DAX_CURVE_KINDS]) {
    K_SPINLOCK(&curves_lock) {
        for (int kind = 0; kind < DAX_CURVE_KINDS; kind++) {
            base_curves[kind] = curves[kind];
        }
    }
}

void dax_pointer_speed_set_mode(uint16_t slot, const struct dax_curve curves[DAX_CURVE_KINDS]) {
    if (slot >= DAX_POINTER_COUNT) {
        return;
    }
    K_SPINLOCK(&curves_lock) {
        for (int kind = 0; kind < DAX_CURVE_KINDS; kind++) {
            mode_curves[slot][kind] = curves[kind];
        }
    }
}

static uint16_t pick_sensor_cpi(void) {
    uint16_t peak = 0;
    K_SPINLOCK(&curves_lock) {
        peak = dax_curve_peak(&base_curves[DAX_CURVE_POINTER]);
        for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
            peak = MAX(peak, dax_curve_peak(&mode_curves[slot][DAX_CURVE_POINTER]));
        }
    }
    return CLAMP(DIV_ROUND_UP(peak, SENSOR_CPI_STEP) * SENSOR_CPI_STEP, SENSOR_CPI_MIN,
                 SENSOR_CPI_MAX);
}

uint16_t dax_pointer_sensor_cpi(void) { return (uint16_t)atomic_get(&sensor_cpi); }

void dax_pointer_speed_curves_done(void) {
    uint16_t cpi = pick_sensor_cpi();
#if DT_INST_NODE_HAS_PROP(0, sensor)
    /* The driver sets its devicetree res-cpi at boot, which the first call here replaces. */
    static bool given;
    const struct device *sensor = DEVICE_DT_GET(SENSOR_NODE);
    if ((!given || cpi != dax_pointer_sensor_cpi()) && device_is_ready(sensor)) {
        int ret = paw32xx_set_resolution(sensor, cpi);
        if (ret < 0) {
            LOG_WRN("Failed to set the sensor to %u CPI: %d", cpi, ret);
        }
        given = true;
    }
#endif
    atomic_set(&sensor_cpi, cpi);
}

/* The mode whose curve of this kind is in use, or DAX_POINTER_BASE_SLOT, with a copy of the curve. */
static uint8_t curve_in_use(enum dax_curve_kind kind, struct dax_curve *curve) {
    uint32_t ranks[DAX_POINTER_COUNT];
    for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
        ranks[slot] = dax_pointer_mode_rank(slot);
    }
    uint8_t winner = DAX_POINTER_BASE_SLOT;
    K_SPINLOCK(&curves_lock) {
        uint32_t best = 0;
        for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
            if (mode_curves[slot][kind].len != 0 && ranks[slot] > best) {
                best = ranks[slot];
                winner = slot;
            }
        }
        *curve = winner == DAX_POINTER_BASE_SLOT ? base_curves[kind] : mode_curves[winner][kind];
    }
    return winner;
}

/* ---- Speed reports ---- */

static atomic_t reports_on;
/* The kind of curve the last report used, for the report sent once the ball stops. */
static atomic_t last_kind;

K_MSGQ_DEFINE(speed_reports, sizeof(struct dax_pointer_speed_report), 8, 4);

__weak void dax_pointer_rpc_speed(const struct dax_pointer_speed_report *report) {
    ARG_UNUSED(report);
}

static void send_reports(struct k_work *work) {
    ARG_UNUSED(work);
    struct dax_pointer_speed_report report;
    while (k_msgq_get(&speed_reports, &report, K_NO_WAIT) == 0) {
        dax_pointer_rpc_speed(&report);
    }
}

static K_WORK_DEFINE(send_work, send_reports);

static void queue_report(const struct dax_pointer_speed_report *report) {
    if (k_msgq_put(&speed_reports, report, K_NO_WAIT) != 0) {
        LOG_DBG("Speed report dropped: queue full");
        return;
    }
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &send_work);
}

static uint16_t clamp_u16(float value) { return (uint16_t)CLAMP(lroundf(value), 0, UINT16_MAX); }

/* Once the ball stops no report comes in, so a client hears that it is at rest from here. */
static void report_rest(struct k_work *work) {
    ARG_UNUSED(work);
    if (!atomic_get(&reports_on)) {
        return;
    }
    enum dax_curve_kind kind = atomic_get(&last_kind);
    struct dax_curve curve;
    uint8_t slot = curve_in_use(kind, &curve);
    queue_report(&(struct dax_pointer_speed_report){
        .kind = kind, .slot = slot, .speed = 0, .value = clamp_u16(dax_curve_at(&curve, 0))});
}

static K_WORK_DELAYABLE_DEFINE(rest_work, report_rest);

void dax_pointer_speed_reports(bool on) { atomic_set(&reports_on, on); }

/* ---- The processor ---- */

/* A report's distance, in counts, spread evenly over the time from `start` to `end`, in us. */
struct sample {
    int64_t start;
    int64_t end;
    float distance;
};

/* The input thread's own. */
struct speed_state {
    /* The newest at samples[(next + SAMPLES - 1) % SAMPLES]. */
    struct sample samples[SAMPLES];
    uint8_t next;
    uint8_t count;
    /* Between the first event of a report and its sync. */
    bool in_report;
    float speed;
    float moved_x;
    float moved_y;
    /* What scaling left over, in counts out, by code: X, Y, WHEEL, HWHEEL. */
    float remainders[4];
    struct dax_pointer_speed_report report;
    int64_t last_sent;
};

static struct speed_state state = {.last_sent = -REPORT_INTERVAL_US};

static int64_t now_us(void) { return k_ticks_to_us_floor64(k_uptime_ticks()); }

static int code_index(uint16_t code) {
    switch (code) {
    case INPUT_REL_X:
        return 0;
    case INPUT_REL_Y:
        return 1;
    case INPUT_REL_WHEEL:
        return 2;
    case INPUT_REL_HWHEEL:
        return 3;
    default:
        return -1;
    }
}

static const struct sample *sample_at(uint8_t age) {
    return &state.samples[(state.next + SAMPLES - 1 - age) % SAMPLES];
}

/*
 * Tenths of a cm/s, from the reports before this one. The window ends where this report's own
 * distance would begin, taken to span as long as the last one did: that distance is not known
 * yet, and counting its time as still would read every speed low. A longer wait than that is the
 * ball standing still, and a ball still for the whole window is at rest.
 */
static float window_speed(int64_t now, uint16_t cpi) {
    if (state.count == 0) {
        return 0.0f;
    }
    const struct sample *last = sample_at(0);
    int64_t end = MAX(last->end, now - (last->end - last->start));
    int64_t start = now - WINDOW_US;
    if (state.count == SAMPLES) {
        start = MAX(start, sample_at(SAMPLES - 1)->start);
    }
    if (end <= start) {
        return 0.0f;
    }
    float distance = 0.0f;
    for (uint8_t age = 0; age < state.count; age++) {
        const struct sample *sample = sample_at(age);
        if (sample->end <= start) {
            break;
        }
        int64_t from = MAX(sample->start, start);
        distance += sample->distance * (sample->end - from) / (sample->end - sample->start);
    }
    return distance / cpi / (end - start) * TENTHS_CM_S_PER_INCH_US;
}

/* A report after the ball was still for a window spreads over one window. */
static void add_sample(int64_t now, float distance) {
    int64_t start = now - WINDOW_US;
    if (state.count > 0) {
        start = MAX(start, sample_at(0)->end);
    }
    if (start >= now) {
        start = now - 1;
    }
    state.samples[state.next] = (struct sample){.start = start, .end = now, .distance = distance};
    state.next = (state.next + 1) % SAMPLES;
    state.count = MIN(state.count + 1, SAMPLES);
}

static void end_report(int64_t now) {
    float distance = sqrtf(state.moved_x * state.moved_x + state.moved_y * state.moved_y);
    state.in_report = false;
    state.moved_x = state.moved_y = 0.0f;
    if (distance == 0.0f) {
        return;
    }
    add_sample(now, distance);

    if (!atomic_get(&reports_on)) {
        return;
    }
    atomic_set(&last_kind, state.report.kind);
    if (now - state.last_sent >= REPORT_INTERVAL_US) {
        state.last_sent = now;
        queue_report(&state.report);
    }
    k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &rest_work, K_USEC(WINDOW_US));
}

static int speed_handle_event(const struct device *dev, struct input_event *event,
                              uint32_t param1, uint32_t param2,
                              struct zmk_input_processor_state *processor_state) {
    ARG_UNUSED(dev);
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    ARG_UNUSED(processor_state);

    int index = event->type == INPUT_EV_REL ? code_index(event->code) : -1;
    if (index < 0) {
        /* A report may end on an event of another kind. */
        if (event->sync && state.in_report) {
            end_report(now_us());
        }
        return ZMK_INPUT_PROC_CONTINUE;
    }
    int64_t now = now_us();
    uint16_t cpi = dax_pointer_sensor_cpi();
    /* One speed for the whole report, so its X and Y scale alike. */
    if (!state.in_report) {
        state.in_report = true;
        state.speed = window_speed(now, cpi);
    }
    bool x_axis = event->code == INPUT_REL_X || event->code == INPUT_REL_HWHEEL;
    *(x_axis ? &state.moved_x : &state.moved_y) += event->value;

    enum dax_curve_kind kind = index >= 2 ? DAX_CURVE_SCROLL : DAX_CURVE_POINTER;
    struct dax_curve curve;
    uint8_t slot = curve_in_use(kind, &curve);
    float value = dax_curve_at(&curve, state.speed);
    /* A scroll curve is in tenths of a step. */
    float per_count = value / cpi / (kind == DAX_CURVE_SCROLL ? 10.0f : 1.0f);
    float out = event->value * per_count + state.remainders[index];
    float whole = truncf(out);
    state.remainders[index] = out - whole;
    event->value = (int32_t)CLAMP(whole, INT16_MIN, INT16_MAX);

    state.report = (struct dax_pointer_speed_report){
        .kind = kind, .slot = slot, .speed = clamp_u16(state.speed), .value = clamp_u16(value)};
    if (event->sync) {
        end_report(now);
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api speed_driver_api = {
    .handle_event = speed_handle_event,
};

static int speed_init(const struct device *dev) {
    ARG_UNUSED(dev);
    /* Until the settings load, the base curves are the devicetree's. */
    struct dax_curve curves[DAX_CURVE_KINDS];
    for (int kind = 0; kind < DAX_CURVE_KINDS; kind++) {
        uint8_t bytes[DAX_CURVE_MAX_SIZE];
        int len = dax_pointer_base_curve_default(kind, bytes, sizeof(bytes));
        dax_curve_decode(&curves[kind], bytes, MAX(len, 0), limits_of(kind));
        __ASSERT(curves[kind].len != 0, "a base curve's x must rise from point to point");
    }
    dax_pointer_speed_set_base(curves);
    atomic_set(&sensor_cpi, pick_sensor_cpi());
    return 0;
}

/* At the sensor's priority: its phandle makes it a dependency, which the devicetree order then
 * starts first. */
DEVICE_DT_INST_DEFINE(0, speed_init, NULL, NULL, NULL, POST_KERNEL, CONFIG_INPUT_INIT_PRIORITY,
                      &speed_driver_api);
