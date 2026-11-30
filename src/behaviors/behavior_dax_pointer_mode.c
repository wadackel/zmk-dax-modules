/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * Calls a pointer mode: `&dax_mode_hold <slot>` keeps it on while pressed, `&dax_mode_toggle
 * <slot>` turns it on or off on each press. A slot is a dax,input-processor-pointer in devicetree
 * instance order. Neither is stored: a restart leaves every mode to its own condition.
 */

#define DT_DRV_COMPAT dax_behavior_pointer_mode

#include <zephyr/device.h>
#include <zephyr/logging/log.h>

#include <dax/pointer.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

struct pointer_mode_config {
    bool toggle;
};

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)

/* Named "Mode" so a settings app picks the parameter by mode name. */
static const struct behavior_parameter_value_metadata param_values[] = {
    {
        .display_name = "Mode",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_RANGE,
        .range =
            {
                .min = 0,
                .max = DAX_POINTER_COUNT - 1,
            },
    },
};

static const struct behavior_parameter_metadata_set param_metadata_set[] = {{
    .param1_values = param_values,
    .param1_values_len = ARRAY_SIZE(param_values),
}};

static const struct behavior_parameter_metadata metadata = {
    .sets_len = ARRAY_SIZE(param_metadata_set),
    .sets = param_metadata_set,
};

#endif

static int on_pointer_mode_pressed(struct zmk_behavior_binding *binding,
                                   struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    const struct pointer_mode_config *cfg = dev->config;
    if (cfg->toggle) {
        dax_pointer_mode_toggle(binding->param1);
    } else {
        dax_pointer_mode_hold(binding->param1, true);
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_pointer_mode_released(struct zmk_behavior_binding *binding,
                                    struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    const struct pointer_mode_config *cfg = dev->config;
    if (!cfg->toggle) {
        dax_pointer_mode_hold(binding->param1, false);
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_pointer_mode_driver_api = {
    .binding_pressed = on_pointer_mode_pressed,
    .binding_released = on_pointer_mode_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .parameter_metadata = &metadata,
#endif
};

#define POINTER_MODE_INST(n)                                                                       \
    static const struct pointer_mode_config pointer_mode_config_##n = {                            \
        .toggle = DT_INST_PROP(n, toggle),                                                         \
    };                                                                                             \
    BEHAVIOR_DT_INST_DEFINE(n, NULL, NULL, NULL, &pointer_mode_config_##n, POST_KERNEL,            \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,                                   \
                            &behavior_pointer_mode_driver_api);

DT_INST_FOREACH_STATUS_OKAY(POINTER_MODE_INST)
