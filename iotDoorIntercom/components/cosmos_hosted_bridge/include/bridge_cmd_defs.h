/*
 * SPDX-FileCopyrightText: 2025-2026 CosmOS / Espressif-derived
 * SPDX-License-Identifier: Apache-2.0
 *
 * CosmOS Hosted RPC opcodes and payloads (SKU5 security I/O + audio levels).
 * Wire opcodes match the former KVS webrtc_bridge CosmOS extensions.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BRIDGE_EVT_SECURITY_IO 0x0100 /**< P4 → C6: doorbell / PIR / tamper snapshot */
#define BRIDGE_CMD_SET_SIREN   0x0103 /**< C6 → P4: drive siren GPIO */
#define BRIDGE_CMD_SET_AUDIO   0x0104 /**< C6 → P4: mic/speaker volume + mute */

typedef struct __attribute__((packed)) {
    uint8_t doorbell; /**< 0 idle, 1 pressed */
    uint8_t pir;      /**< 0 clear, 1 occupied */
    uint8_t tamper;   /**< 0 seated, 1 open */
    uint8_t flags;
} bridge_evt_security_io_t;

#define BRIDGE_EVT_SEC_FLAG_DOORBELL (1u << 0)
#define BRIDGE_EVT_SEC_FLAG_PIR      (1u << 1)
#define BRIDGE_EVT_SEC_FLAG_TAMPER   (1u << 2)

typedef struct __attribute__((packed)) {
    uint8_t on; /**< 0 off / clear latch, 1 start latched alarm */
} bridge_cmd_set_siren_t;

typedef struct __attribute__((packed)) {
    uint8_t mic_vol;  /**< 1–254 */
    uint8_t spk_vol;  /**< 1–254 */
    uint8_t mic_mute; /**< 0 unmuted, 1 muted */
    uint8_t spk_mute; /**< 0 unmuted, 1 muted */
} bridge_cmd_set_audio_t;

#ifdef __cplusplus
}
#endif
