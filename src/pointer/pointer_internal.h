/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * What the pointer processors and the mouse layer tell each other.
 */

#pragma once

#include <stdbool.h>

/* A processor saw movement. From the input thread. */
void dax_mouse_layer_moved(void);
/* A call to a mode started or ended. */
void dax_mouse_layer_calls_changed(void);
bool dax_pointer_any_mode_called(void);
