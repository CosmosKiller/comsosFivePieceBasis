/*
 * SPDX-FileCopyrightText: 2025-2026 CosmOS
 * SPDX-License-Identifier: Apache-2.0
 *
 * Slim Hosted RPC for SKU5 (P4 ↔ C6). Preserves the bridge_cmd_* API used by
 * CosmOS security I/O without Amazon KVS / protobuf.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

#include "bridge_cmd_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BRIDGE_CMD_MAX_HANDLERS 16

typedef esp_err_t (*bridge_cmd_handler_t)(uint32_t cmd_id, const uint8_t *req_data, size_t req_len,
                                          uint8_t **resp_data, size_t *resp_len);

typedef void (*bridge_cmd_event_cb_t)(uint32_t cmd_id, esp_err_t status, uint8_t *data, size_t len);

/**
 * @brief Initialize Hosted custom msg_id 0x1001 RPC (call after Hosted is up).
 */
esp_err_t bridge_cmd_init(void);

esp_err_t bridge_cmd_rearm_rx(void);

esp_err_t bridge_cmd_register_handler(uint32_t cmd_id, bridge_cmd_handler_t handler);

esp_err_t bridge_cmd_register_event_handler(uint32_t cmd_id, bridge_cmd_event_cb_t handler);

esp_err_t bridge_cmd_send(uint32_t cmd_id, const uint8_t *req_data, size_t req_len);

esp_err_t bridge_cmd_send_event(uint32_t cmd_id, const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
