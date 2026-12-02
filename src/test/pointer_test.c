/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * Stands in for a client over Studio RPC, which native_sim tests do not have. Each scenario
 * matches one directory under tests/pointer/, whose keymap times its reports around these writes.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <dax/pointer.h>
#include <dax/settings.h>
#include <zmk/event_manager.h>
#include <zmk/keymap.h>

#include "../pointer/pointer_internal.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

static void __unused log_result(const char *what, int ret) { LOG_INF("pointer test: %s: %d", what, ret); }

static const struct dax_setting *find(const char *key) {
    STRUCT_SECTION_FOREACH(dax_setting, setting) {
        if (strcmp(setting->owner, DAX_POINTER_SUBSYSTEM_ID) == 0 &&
            strcmp(setting->key, key) == 0) {
            return setting;
        }
    }
    return NULL;
}

/* As the dax_settings RPC writes: checked against the type, then set in RAM. */
static int write_bytes(const char *key, uint16_t slot, const void *bytes, size_t len) {
    const struct dax_setting *setting = find(key);
    int ret = setting ? dax_setting_check(setting, slot, bytes, len) : -ENOENT;
    return ret ?: dax_setting_set(setting, slot, bytes, len);
}

static int __unused write_slot_int32(const char *key, uint16_t slot, int32_t value) {
    uint8_t bytes[4];
    sys_put_le32(value, bytes);
    return write_bytes(key, slot, bytes, sizeof(bytes));
}

static int __unused write_int32(const char *key, int32_t value) {
    return write_slot_int32(key, 0, value);
}

static int __unused write_bool(const char *key, bool value) {
    uint8_t byte = value;
    return write_bytes(key, 0, &byte, 1);
}

static int __unused write_name(uint16_t slot, const char *name) {
    return write_bytes("name", slot, name, strlen(name));
}

/* A curve of `points` points, from x, y pairs. */
static int __unused write_curve(const char *key, uint16_t slot, const uint16_t *pairs,
                                size_t points) {
    uint8_t bytes[8 * 4];
    for (size_t i = 0; i < points * 2; i++) {
        sys_put_le16(pairs[i], &bytes[i * 2]);
    }
    return write_bytes(key, slot, bytes, points * 4);
}

#define CURVE(key, slot, ...)                                                                      \
    write_curve(key, slot, (const uint16_t[]){__VA_ARGS__},                                        \
                sizeof((const uint16_t[]){__VA_ARGS__}) / sizeof(uint16_t) / 2)

#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_SPEED)
static void log_sensor(struct k_work *work) {
    ARG_UNUSED(work);
    LOG_INF("pointer test: sensor at %u CPI", dax_pointer_sensor_cpi());
}

static K_WORK_DELAYABLE_DEFINE(sensor_work, log_sensor);

/* Once the writes reached the speed step, which the settings' work item does. */
static void __unused log_sensor_soon(void) { k_work_schedule(&sensor_work, K_MSEC(100)); }
#endif

#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_EDIT_DISCARD)
/* tests/pointer/edit-discard reports right 6 at 1000 ms and again at 2000 ms. */
static int setup(void) {
    log_result("write pointer_curve with x falling",
               CURVE("pointer_curve", 0, 100, 608, 50, 912));
    log_result("write rotation 361", write_int32("rotation", 361));
    log_result("write pointer_curve 608", CURVE("pointer_curve", 0, 0, 608));
    log_result("write rotation 90", write_int32("rotation", 90));
    return 0;
}

static void discard_handler(struct k_work *work) {
    ARG_UNUSED(work);
    uint32_t changed = 0;
    int ret = dax_settings_discard(DAX_POINTER_SUBSYSTEM_ID, &changed);
    LOG_INF("pointer test: discarded %u slot(s): %d", changed, ret);
}

static K_WORK_DELAYABLE_DEFINE(discard_work, discard_handler);

/* At a time since boot, between the two reports: settings load a while after boot. */
static void after_setup(void) { k_work_schedule(&discard_work, K_TIMEOUT_ABS_MS(1500)); }
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_RELOAD)
/* tests/pointer/reload reports X 4 at 1000 ms. The flash file of native_sim outlives a run, so
 * every slot is emptied in flash first. */
static int setup(void) {
    int ret = 0;
    STRUCT_SECTION_FOREACH(dax_setting, setting) {
        if (strcmp(setting->owner, DAX_POINTER_SUBSYSTEM_ID) == 0) {
            for (uint16_t slot = 0; slot < setting->count; slot++) {
                ret = ret ?: dax_setting_unset(setting, slot);
            }
        }
    }
    ret = ret ?: dax_settings_save(DAX_POINTER_SUBSYSTEM_ID, NULL);

    ret = ret ?: CURVE("pointer_curve", 0, 0, 912);
    uint32_t written = 0;
    ret = ret ?: dax_settings_save(DAX_POINTER_SUBSYSTEM_ID, &written);
    LOG_INF("pointer test: saved %u slot(s)", written);
    /* Left unsaved, so the reload is seen to happen: it must be gone afterwards. */
    ret = ret ?: write_bool("x_invert", true);
    ret = ret ?: dax_settings_test_reload(DAX_POINTER_SUBSYSTEM_ID);
    return ret;
}

static void after_setup(void) {}
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_REORDER)
/* tests/pointer/mouse-layer holds the layer with id 2. Moving the layer at position 1 to the end
 * puts id 2 at position 1, so holding the layer at position 2 instead would show in the keys. */
static int setup(void) {
    log_result("move layer 1 to 2", zmk_keymap_move_layer(1, 2));
    LOG_INF("pointer test: position 1 is layer id %u", zmk_keymap_layer_index_to_id(1));
    log_result("write mouse_layer_on", write_bool("mouse_layer_on", true));
    log_result("write mouse_layer 2", write_int32("mouse_layer", 2));
    log_result("write mouse_layer_back_ms 2000", write_int32("mouse_layer_back_ms", 2000));
    return 0;
}

static void after_setup(void) {}
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_NAMES)
/* tests/pointer/names: slot 0 is "Pointer" from the devicetree, slots 1 and 2 are free. */
static int setup(void) {
    log_result("name slot 1 Precision", write_name(1, "Precision"));
    log_result("name slot 2 Precision", write_name(2, "Precision"));
    log_result("name slot 2 Pointer", write_name(2, "Pointer"));
    log_result("name slot 2 empty", write_bytes("name", 2, "", 0));
    log_result("name slot 2 with a NUL", write_bytes("name", 2, "a\0b", 3));
    log_result("name slot 2 of 25 bytes", write_name(2, "abcdefghijklmnopqrstuvwxy"));
    log_result("name slot 0 Fast", write_name(0, "Fast"));
    log_result("name slot 2 Pointer, once slot 0 is Fast", write_name(2, "Pointer"));
    log_result("name slot 2 Slow", write_name(2, "Slow"));
    uint8_t name[DAX_POINTER_NAME_SIZE + 1] = {0};
    int len = dax_setting_read(find("name"), 2, name, DAX_POINTER_NAME_SIZE, NULL);
    LOG_INF("pointer test: slot 2 reads %d byte(s): %s", len, len > 0 ? (char *)name : "");
    log_result("unset slot 1", dax_setting_unset(find("name"), 1));
    len = dax_setting_read(find("name"), 1, name, DAX_POINTER_NAME_SIZE, NULL);
    LOG_INF("pointer test: slot 1 reads %d", len);
    log_result("name slot 1 Pointer", write_name(1, "Pointer"));
    return 0;
}

static void after_setup(void) {}
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_MOUSE_LAYER_CALLS)
/* tests/pointer/mouse-layer-calls holds layer 1 while the device moves. */
static int setup(void) {
    log_result("write mouse_layer_on", write_bool("mouse_layer_on", true));
    log_result("write mouse_layer 1", write_int32("mouse_layer", 1));
    return 0;
}

static void after_setup(void) {}
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_CURVES)
/* tests/pointer/modes: slot 0 Pointer, 1 Scroll, 2 Precision, 3 a free slot. The base curves are
 * flat at 1824 CPI and 182.4 steps an inch. */
static int setup(void) {
    log_result("write pointer_curve of 7 points",
               CURVE("pointer_curve", 2, 0, 608, 1, 608, 2, 608, 3, 608, 4, 608, 5, 608, 6, 608));
    log_result("write pointer_curve at 99 CPI", CURVE("pointer_curve", 2, 0, 99));
    log_result("write scroll_curve at 0.4 steps", CURVE("scroll_curve", 2, 0, 4));
    log_result("write pointer_curve of 2 bytes", write_bytes("pointer_curve", 2, "\0\0", 2));
    log_result("write Scroll's scroll_curve 121.6", CURVE("scroll_curve", 1, 0, 1216));
    log_result("write Precision's pointer_curve 608", CURVE("pointer_curve", 2, 0, 608));
    log_result("write Precision's scroll_curve 60.8", CURVE("scroll_curve", 2, 0, 608));
    log_result("write the free slot's pointer_curve 304", CURVE("pointer_curve", 3, 0, 304));
    return 0;
}

static void after_setup(void) { log_sensor_soon(); }
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_RAISE)
/* tests/gesture/stroke-cpi: the base pointer curve was flat at 1824 CPI, and slot 0 is Precision. */
static int setup(void) {
    log_result("write base_pointer_curve 3610", CURVE("base_pointer_curve", 0, 0, 3610));
    log_result("write Precision's pointer_curve 608", CURVE("pointer_curve", 0, 0, 608));
    return 0;
}

static void after_setup(void) { log_sensor_soon(); }
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_STORAGE)
#include <zephyr/fs/nvs.h>
#include <zephyr/settings/settings.h>

/* What NVS has left once it drops what was written over: the flash every saved setting takes. */
static ssize_t free_flash(void) {
    void *storage = NULL;
    int ret = settings_storage_get(&storage);
    return ret < 0 ? ret : nvs_calc_free_space(storage);
}

static int unset_owner(void) {
    int ret = 0;
    STRUCT_SECTION_FOREACH(dax_setting, setting) {
        if (strcmp(setting->owner, DAX_POINTER_SUBSYSTEM_ID) == 0) {
            for (uint16_t slot = 0; slot < setting->count; slot++) {
                ret = ret ?: dax_setting_unset(setting, slot);
            }
        }
    }
    return ret ?: dax_settings_save(DAX_POINTER_SUBSYSTEM_ID, NULL);
}

/* tests/pointer/storage: as many modes as dax6 has. The flash file of native_sim outlives a run,
 * so every slot is emptied in flash first. */
static int setup(void) {
    int ret = unset_owner();
    ssize_t before = free_flash();
    for (uint16_t slot = 0; slot < DAX_POINTER_COUNT; slot++) {
        ret = ret ?: CURVE("pointer_curve", slot, 0, 100, 10, 200, 20, 400, 40, 800, 80, 1600,
                           2000, 4826);
        ret = ret ?: CURVE("scroll_curve", slot, 0, 5, 10, 10, 20, 20, 40, 40, 80, 80, 2000, 2000);
    }
    ret = ret ?: CURVE("base_pointer_curve", 0, 0, 100, 10, 200, 20, 400, 40, 800, 80, 1600, 2000,
                       4826);
    ret = ret ?: CURVE("base_scroll_curve", 0, 0, 5, 10, 10, 20, 20, 40, 40, 80, 80, 2000, 2000);
    uint32_t written = 0;
    ret = ret ?: dax_settings_save(DAX_POINTER_SUBSYSTEM_ID, &written);
    ssize_t after = free_flash();
    /* The exact figure moves by a few bytes with what the flash file held before (the settings
     * backend reuses a name's id), so the snapshot pins a bound and the full log has the figure. */
    LOG_INF("pointer storage: %d bytes", (int)(before - after));
    LOG_INF("pointer test: %u modes, %u curves of 6 points saved in %s 1400 bytes of flash",
            DAX_POINTER_COUNT, written, before - after <= 1400 ? "at most" : "more than");
    /* Empties them again: the tests that save run on one flash file. */
    return ret ?: unset_owner();
}

static void after_setup(void) {}
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_REPORTS)
/* tests/pointer/speed: the base pointer curve rises from 912 to 1824 CPI. */
static int setup(void) {
    dax_pointer_speed_reports(true);
    return 0;
}

static void after_setup(void) { log_sensor_soon(); }

void dax_pointer_rpc_speed(const struct dax_pointer_speed_report *report) {
    LOG_INF("pointer test: at %u ms, %s curve of slot %u: %u.%u cm/s gives %u",
            (uint32_t)k_uptime_get(), report->kind == DAX_CURVE_SCROLL ? "scroll" : "pointer", report->slot,
            report->speed / 10, report->speed % 10, report->value);
}
#endif

static void run_setup(struct k_work *work) {
    ARG_UNUSED(work);
    if (setup() == 0) {
        LOG_INF("PASS: dax_pointer_test_setup");
    }
    after_setup();
}

static K_WORK_DELAYABLE_DEFINE(setup_work, run_setup);

/* After settings_load(), like a client's writes; scheduled rather than run here so the writes
 * happen outside the load that raised this event. */
static int on_loaded(const zmk_event_t *eh) {
    ARG_UNUSED(eh);
    k_work_schedule(&setup_work, K_MSEC(1));
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dax_pointer_test, on_loaded);
ZMK_SUBSCRIPTION(dax_pointer_test, dax_settings_loaded);
