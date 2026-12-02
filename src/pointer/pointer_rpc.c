/*
 * Copyright (c) 2026 wadackel
 * SPDX-License-Identifier: MIT
 *
 * The `dax_pointer` custom Studio subsystem. A client tells from it that the keyboard has pointer
 * modes, whose settings it reads and writes through the dax_settings subsystem, and asks it for
 * speed reports. Payloads are raw bytes, little-endian, with the kind in the first byte.
 *
 *   Requests                    Response
 *     01 <on>   speed reports     00, or 01 without a speed step
 *     anything else               01
 *
 *   Notifications
 *     01 <kind> <slot> <speed:2> <value:2>
 *        While the ball moves, at most every 50 ms, and once with speed 0 when it has been still
 *        for 60 ms. kind: 0 pointer, 1 scroll. slot: the mode whose curve is in use, 0xFF for the
 *        base curve. speed: the ball's, in tenths of a cm/s. value: what the curve gives there,
 *        in CPI, or for scroll in tenths of a step per inch.
 *
 * Speed reports are sent only after a client turned them on, and stay on until it turns them off.
 */

#include <string.h>

#include <pb_encode.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

#include <dax/pointer.h>
#include <zmk/studio/custom.h>

#include "pointer_internal.h"

#define REQUEST_SPEED_REPORTS 0x01
#define EVENT_SPEED 0x01
#define SPEED_MESSAGE_SIZE 7

static uint8_t response_byte;

static bool encode_bytes(pb_ostream_t *stream, const pb_field_t *field, const uint8_t *bytes,
                         size_t size) {
    return pb_encode_tag_for_field(stream, field) && pb_encode_string(stream, bytes, size);
}

static bool encode_response(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
    ARG_UNUSED(arg);
    return encode_bytes(stream, field, &response_byte, 1);
}

static bool pointer_rpc_handle_request(const zmk_custom_CallRequest *req, pb_callback_t *res);

static struct zmk_rpc_custom_subsystem_meta pointer_rpc_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS(),
    .security = ZMK_STUDIO_RPC_HANDLER_SECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(dax_pointer, &pointer_rpc_meta, pointer_rpc_handle_request);

static bool pointer_rpc_handle_request(const zmk_custom_CallRequest *req, pb_callback_t *res) {
    uint8_t kind = req->payload.size >= 1 ? req->payload.bytes[0] : 0;

    response_byte = 0x01;
#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_SPEED)
    if (kind == REQUEST_SPEED_REPORTS) {
        dax_pointer_speed_reports(req->payload.size >= 2 && req->payload.bytes[1] != 0);
        response_byte = 0x00;
    }
#else
    ARG_UNUSED(kind);
#endif

    res->funcs.encode = encode_response;
    res->arg = NULL;
    return true;
}

#if IS_ENABLED(CONFIG_ZMK_DAX_POINTER_SPEED)
/* The index a client knows this subsystem by is its position among the registered ones. */
static uint8_t subsystem_index(void) {
    extern struct zmk_rpc_custom_subsystem _zmk_rpc_custom_subsystem_list_start[];
    extern struct zmk_rpc_custom_subsystem _zmk_rpc_custom_subsystem_list_end[];
    uint8_t index = 0;

    for (struct zmk_rpc_custom_subsystem *subsystem = _zmk_rpc_custom_subsystem_list_start;
         subsystem < _zmk_rpc_custom_subsystem_list_end; subsystem++, index++) {
        if (strcmp(subsystem->identifier, DAX_POINTER_SUBSYSTEM_ID) == 0) {
            return index;
        }
    }
    return 0;
}

static bool encode_message(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
    return encode_bytes(stream, field, *arg, SPEED_MESSAGE_SIZE);
}

void dax_pointer_rpc_speed(const struct dax_pointer_speed_report *report) {
    uint8_t message[SPEED_MESSAGE_SIZE] = {EVENT_SPEED, report->kind, report->slot};
    sys_put_le16(report->speed, &message[3]);
    sys_put_le16(report->value, &message[5]);
    pb_callback_t encode = {.funcs.encode = encode_message, .arg = message};

    raise_zmk_studio_custom_notification((struct zmk_studio_custom_notification){
        .subsystem_index = subsystem_index(), .encode_payload = encode});
}
#endif
