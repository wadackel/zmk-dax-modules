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

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

static void log_result(const char *what, int ret) { LOG_INF("pointer test: %s: %d", what, ret); }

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

#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_EDIT_DISCARD)
/* tests/pointer/edit-discard reports right 2 at 1000 ms and again at 2000 ms. */
static int setup(void) {
    log_result("write scale_div 40000", write_int32("scale_div", 40000));
    log_result("write rotation 361", write_int32("rotation", 361));
    log_result("write scale_mul 3", write_int32("scale_mul", 3));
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
/* tests/pointer/reload reports X 1 at 1000 ms. The flash file of native_sim outlives a run, so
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

    ret = ret ?: write_int32("scale_mul", 4);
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
#elif IS_ENABLED(CONFIG_ZMK_DAX_POINTER_TEST_ACCELERATION)
/* tests/pointer/acceleration-settings reports X 50 at about 1000 ms, 1021 ms and 1042 ms. */
static int setup(void) {
    log_result("write accel_min 0", write_int32("accel_min", 0));
    log_result("write accel_max 1001", write_int32("accel_max", 1001));
    log_result("write accel_min 1001", write_int32("accel_min", 1001));
    log_result("write accel_speed -1", write_int32("accel_speed", -1));
    log_result("write accel_speed 1000001", write_int32("accel_speed", 1000001));
    log_result("write accel_curve -1", write_int32("accel_curve", -1));
    log_result("write accel_curve 2", write_int32("accel_curve", 2));
    log_result("write accel_max 300", write_int32("accel_max", 300));
    log_result("write accel_speed 5000", write_int32("accel_speed", 5000));
    log_result("write accel_curve 1", write_int32("accel_curve", 1));
    return 0;
}

static void divide_handler(struct k_work *work) {
    ARG_UNUSED(work);
    log_result("write scale_div 2", write_int32("scale_div", 2));
}

static K_WORK_DELAYABLE_DEFINE(divide_work, divide_handler);

/* Between the second report and the third. */
static void after_setup(void) { k_work_schedule(&divide_work, K_TIMEOUT_ABS_MS(1030)); }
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
