/**
 * @brief Lab ICE server cache for SKU5 split_mode (C6 → P4 via signaling ICE_REQUEST).
 *
 * Seeded with Google STUN + local coturn. ProvideOffer ICEServers (when HA sends them)
 * replace the cache for the session lifetime.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef COSMOS_LAB_TURN_URL
/* Lab coturn: prefer HAOS docker on .180; if SSH/docker down, lab PC .82 hosts turnserver. */
#define COSMOS_LAB_TURN_URL "turn:192.168.5.82:3478"
#endif
#ifndef COSMOS_LAB_TURN_USER
#define COSMOS_LAB_TURN_USER "ha"
#endif
#ifndef COSMOS_LAB_TURN_CREDENTIAL
#define COSMOS_LAB_TURN_CREDENTIAL "CHANGE_ME_PASSWORD"
#endif

#define COSMOS_ICE_SERVER_MAX 4
#define COSMOS_ICE_URL_MAX 128
#define COSMOS_ICE_USER_MAX 64
#define COSMOS_ICE_CRED_MAX 64

typedef struct {
    char urls[COSMOS_ICE_URL_MAX];
    char username[COSMOS_ICE_USER_MAX];
    char credential[COSMOS_ICE_CRED_MAX];
} cosmos_ice_server_t;

void cosmos_ice_servers_init(void);

/** Replace cache with Matter ProvideOffer ICEServers (0..COSMOS_ICE_SERVER_MAX). */
void cosmos_ice_servers_set(const cosmos_ice_server_t *servers, size_t count);

/** Restore lab defaults (STUN + local coturn). */
void cosmos_ice_servers_reset_lab_defaults(void);

size_t cosmos_ice_servers_count(void);

/**
 * @brief Copy server at index into a contiguous urls/username/credential buffer
 *        matching ss_ice_server_t / create_ice_server_response_message layout.
 * @return true if index is valid
 */
bool cosmos_ice_servers_get_raw(uint32_t index, bool use_turn, uint8_t **out_raw, size_t *out_len, bool *have_more);

#ifdef __cplusplus
}
#endif
