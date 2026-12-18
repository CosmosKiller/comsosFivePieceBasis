/*
 * SPDX-FileCopyrightText: 2025-2026 CosmOS
 * SPDX-License-Identifier: Apache-2.0
 *
 * Slim binary Hosted RPC (msg_id 0x1001). Small CosmOS payloads only —
 * no protobuf / chunk reassembly.
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include "cosmos_hosted_bridge.h"

#if __has_include("esp_hosted_peer_data.h")
#include "esp_hosted_peer_data.h"
#define COSMOS_BRIDGE_HAS_HOSTED 1
#elif __has_include("esp_hosted.h")
#include "esp_hosted.h"
#if __has_include("esp_hosted_misc.h")
#include "esp_hosted_misc.h"
#endif
#define COSMOS_BRIDGE_HAS_HOSTED 1
#else
#define COSMOS_BRIDGE_HAS_HOSTED 0
#endif

static const char *TAG = "cosmos_bridge";

#define BRIDGE_CMD_MSG_ID ((uint32_t)0x1001)
#define BRIDGE_MAGIC      ((uint32_t)0x434D4401u) /* 'CMD\x01' */
#define BRIDGE_PAYLOAD_MAX 512

enum {
    MSG_REQ = 1,
    MSG_RSP = 2,
    MSG_EVT = 3,
};

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t msg_type;
    uint8_t reserved;
    uint16_t payload_len;
    uint32_t cmd_id;
    uint32_t req_id;
    int32_t status;
} bridge_hdr_t;

typedef struct {
    uint32_t cmd_id;
    bridge_cmd_handler_t handler;
} handler_entry_t;

typedef struct {
    uint32_t cmd_id;
    bridge_cmd_event_cb_t handler;
} event_entry_t;

static handler_entry_t s_handlers[BRIDGE_CMD_MAX_HANDLERS];
static int s_handler_count;
static event_entry_t s_events[BRIDGE_CMD_MAX_HANDLERS];
static int s_event_count;
static SemaphoreHandle_t s_mutex;
static uint32_t s_req_counter;
static bool s_initialized;

static void *bridge_alloc(size_t n)
{
    void *p = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = calloc(1, n);
    }
    return p;
}

static esp_err_t bridge_tx(const uint8_t *buf, size_t len)
{
#if COSMOS_BRIDGE_HAS_HOSTED
    return esp_hosted_send_custom_data(BRIDGE_CMD_MSG_ID, buf, len);
#else
    (void)buf;
    (void)len;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static esp_err_t bridge_send_frame(uint8_t msg_type, uint32_t cmd_id, uint32_t req_id, esp_err_t status,
                                   const uint8_t *payload, size_t payload_len)
{
    if (payload_len > BRIDGE_PAYLOAD_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t total = sizeof(bridge_hdr_t) + payload_len;
    uint8_t *buf = (uint8_t *)bridge_alloc(total);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    bridge_hdr_t *hdr = (bridge_hdr_t *)buf;
    hdr->magic = BRIDGE_MAGIC;
    hdr->msg_type = msg_type;
    hdr->reserved = 0;
    hdr->payload_len = (uint16_t)payload_len;
    hdr->cmd_id = cmd_id;
    hdr->req_id = req_id;
    hdr->status = (int32_t)status;
    if (payload_len && payload) {
        memcpy(buf + sizeof(bridge_hdr_t), payload, payload_len);
    }
    esp_err_t err = bridge_tx(buf, total);
    free(buf);
    return err;
}

static bridge_cmd_handler_t find_handler(uint32_t cmd_id)
{
    for (int i = 0; i < s_handler_count; i++) {
        if (s_handlers[i].cmd_id == cmd_id) {
            return s_handlers[i].handler;
        }
    }
    return NULL;
}

static bridge_cmd_event_cb_t find_event(uint32_t cmd_id)
{
    for (int i = 0; i < s_event_count; i++) {
        if (s_events[i].cmd_id == cmd_id) {
            return s_events[i].handler;
        }
    }
    return NULL;
}

static void handle_req(const bridge_hdr_t *hdr, const uint8_t *payload)
{
    bridge_cmd_handler_t h = find_handler(hdr->cmd_id);
    uint8_t *resp = NULL;
    size_t resp_len = 0;
    esp_err_t status = ESP_ERR_NOT_FOUND;
    if (h) {
        status = h(hdr->cmd_id, payload, hdr->payload_len, &resp, &resp_len);
    } else {
        ESP_LOGW(TAG, "no handler for cmd 0x%" PRIx32, hdr->cmd_id);
    }
    (void)bridge_send_frame(MSG_RSP, hdr->cmd_id, hdr->req_id, status, resp, resp_len);
    free(resp);
}

static void handle_evt(const bridge_hdr_t *hdr, const uint8_t *payload)
{
    bridge_cmd_event_cb_t h = find_event(hdr->cmd_id);
    if (h == NULL) {
        return;
    }
    uint8_t *copy = NULL;
    if (hdr->payload_len) {
        copy = (uint8_t *)bridge_alloc(hdr->payload_len);
        if (copy == NULL) {
            return;
        }
        memcpy(copy, payload, hdr->payload_len);
    }
    h(hdr->cmd_id, (esp_err_t)hdr->status, copy, hdr->payload_len);
}

static void bridge_rx(uint32_t msg_id, const uint8_t *data, size_t data_len, void *ctx)
{
    (void)ctx;
    if (msg_id != BRIDGE_CMD_MSG_ID || data == NULL || data_len < sizeof(bridge_hdr_t)) {
        return;
    }
    const bridge_hdr_t *hdr = (const bridge_hdr_t *)data;
    if (hdr->magic != BRIDGE_MAGIC) {
        ESP_LOGW(TAG, "bad magic 0x%" PRIx32, hdr->magic);
        return;
    }
    if (sizeof(bridge_hdr_t) + hdr->payload_len > data_len) {
        ESP_LOGW(TAG, "truncated frame");
        return;
    }
    const uint8_t *payload = data + sizeof(bridge_hdr_t);
    switch (hdr->msg_type) {
    case MSG_REQ:
        handle_req(hdr, payload);
        break;
    case MSG_EVT:
        handle_evt(hdr, payload);
        break;
    case MSG_RSP:
        /* Fire-and-forget CosmOS path does not wait on RSP. */
        break;
    default:
        break;
    }
}

esp_err_t bridge_cmd_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    s_mutex = xSemaphoreCreateMutex();
    if (s_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_handler_count = 0;
    s_event_count = 0;
    s_req_counter = 1;

#ifndef CONFIG_COSMOS_HOSTED_BRIDGE_ENABLED
#define CONFIG_COSMOS_HOSTED_BRIDGE_ENABLED 1
#endif

#if COSMOS_BRIDGE_HAS_HOSTED && CONFIG_COSMOS_HOSTED_BRIDGE_ENABLED
    esp_err_t err = esp_hosted_register_custom_callback(BRIDGE_CMD_MSG_ID, bridge_rx, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register custom cb failed: %s", esp_err_to_name(err));
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
        return err;
    }
#else
    ESP_LOGW(TAG, "Hosted custom RPC unavailable — bridge_cmd is a stub");
#endif

    s_initialized = true;
    ESP_LOGI(TAG, "cosmos_hosted_bridge ready (msg_id=0x%" PRIx32 ")", BRIDGE_CMD_MSG_ID);
    return ESP_OK;
}

esp_err_t bridge_cmd_rearm_rx(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
#if COSMOS_BRIDGE_HAS_HOSTED && CONFIG_COSMOS_HOSTED_BRIDGE_ENABLED
    return esp_hosted_register_custom_callback(BRIDGE_CMD_MSG_ID, bridge_rx, NULL);
#else
    return ESP_OK;
#endif
}

esp_err_t bridge_cmd_register_handler(uint32_t cmd_id, bridge_cmd_handler_t handler)
{
    if (handler == NULL || s_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < s_handler_count; i++) {
        if (s_handlers[i].cmd_id == cmd_id) {
            s_handlers[i].handler = handler;
            xSemaphoreGive(s_mutex);
            return ESP_OK;
        }
    }
    if (s_handler_count >= BRIDGE_CMD_MAX_HANDLERS) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NO_MEM;
    }
    s_handlers[s_handler_count++] = (handler_entry_t){.cmd_id = cmd_id, .handler = handler};
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t bridge_cmd_register_event_handler(uint32_t cmd_id, bridge_cmd_event_cb_t handler)
{
    if (handler == NULL || s_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < s_event_count; i++) {
        if (s_events[i].cmd_id == cmd_id) {
            s_events[i].handler = handler;
            xSemaphoreGive(s_mutex);
            return ESP_OK;
        }
    }
    if (s_event_count >= BRIDGE_CMD_MAX_HANDLERS) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NO_MEM;
    }
    s_events[s_event_count++] = (event_entry_t){.cmd_id = cmd_id, .handler = handler};
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t bridge_cmd_send(uint32_t cmd_id, const uint8_t *req_data, size_t req_len)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t req_id;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    req_id = s_req_counter++;
    xSemaphoreGive(s_mutex);
    return bridge_send_frame(MSG_REQ, cmd_id, req_id, ESP_OK, req_data, req_len);
}

esp_err_t bridge_cmd_send_event(uint32_t cmd_id, const uint8_t *data, size_t len)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    return bridge_send_frame(MSG_EVT, cmd_id, 0, ESP_OK, data, len);
}
