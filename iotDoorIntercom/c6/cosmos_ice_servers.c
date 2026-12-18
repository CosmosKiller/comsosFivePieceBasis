#include "cosmos_ice_servers.h"

#include <esp_log.h>
#include <stdlib.h>
#include <string.h>

#include <signaling_serializer.h>

static const char *TAG = "cosmos_ice";

static cosmos_ice_server_t s_servers[COSMOS_ICE_SERVER_MAX];
static size_t s_count = 0;

void cosmos_ice_servers_reset_lab_defaults(void)
{
    memset(s_servers, 0, sizeof(s_servers));
    s_count = 0;

    strncpy(s_servers[s_count].urls, "stun:stun.l.google.com:19302", COSMOS_ICE_URL_MAX - 1);
    s_count++;

    strncpy(s_servers[s_count].urls, COSMOS_LAB_TURN_URL, COSMOS_ICE_URL_MAX - 1);
    strncpy(s_servers[s_count].username, COSMOS_LAB_TURN_USER, COSMOS_ICE_USER_MAX - 1);
    strncpy(s_servers[s_count].credential, COSMOS_LAB_TURN_CREDENTIAL, COSMOS_ICE_CRED_MAX - 1);
    s_count++;

    ESP_LOGI(TAG, "Lab ICE defaults: %u servers (STUN + %s)", (unsigned) s_count, COSMOS_LAB_TURN_URL);
}

void cosmos_ice_servers_init(void)
{
    cosmos_ice_servers_reset_lab_defaults();
}

void cosmos_ice_servers_set(const cosmos_ice_server_t *servers, size_t count)
{
    if (servers == NULL || count == 0) {
        cosmos_ice_servers_reset_lab_defaults();
        return;
    }
    memset(s_servers, 0, sizeof(s_servers));
    s_count = count > COSMOS_ICE_SERVER_MAX ? COSMOS_ICE_SERVER_MAX : count;
    for (size_t i = 0; i < s_count; i++) {
        s_servers[i] = servers[i];
        ESP_LOGI(TAG, "ICE[%u]: %s user=%s", (unsigned) i, s_servers[i].urls,
                 s_servers[i].username[0] ? s_servers[i].username : "(none)");
    }
}

size_t cosmos_ice_servers_count(void)
{
    return s_count;
}

bool cosmos_ice_servers_get_raw(uint32_t index, bool use_turn, uint8_t **out_raw, size_t *out_len, bool *have_more)
{
    if (out_raw == NULL || out_len == NULL || have_more == NULL) {
        return false;
    }
    *out_raw   = NULL;
    *out_len   = 0;
    *have_more = false;

    if (s_count == 0) {
        cosmos_ice_servers_reset_lab_defaults();
    }

    /* Skip TURN entries when use_turn is false (index 0 is always STUN in lab defaults). */
    uint32_t mapped = 0;
    size_t found    = 0;
    for (size_t i = 0; i < s_count; i++) {
        const bool is_turn = (strncmp(s_servers[i].urls, "turn:", 5) == 0 || strncmp(s_servers[i].urls, "turns:", 6) == 0);
        if (!use_turn && is_turn) {
            continue;
        }
        if (mapped == index) {
            ss_ice_server_t *raw = (ss_ice_server_t *) calloc(1, sizeof(ss_ice_server_t));
            if (raw == NULL) {
                return false;
            }
            strncpy(raw->urls, s_servers[i].urls, SS_MAX_ICE_CONFIG_URI_LEN);
            strncpy(raw->username, s_servers[i].username, SS_MAX_ICE_CONFIG_USER_NAME_LEN);
            strncpy(raw->credential, s_servers[i].credential, SS_MAX_ICE_CONFIG_CREDENTIAL_LEN);
            *out_raw = (uint8_t *) raw;
            *out_len = sizeof(ss_ice_server_t);
            /* have_more if another eligible server exists after this */
            for (size_t j = i + 1; j < s_count; j++) {
                const bool j_turn =
                    (strncmp(s_servers[j].urls, "turn:", 5) == 0 || strncmp(s_servers[j].urls, "turns:", 6) == 0);
                if (!use_turn && j_turn) {
                    continue;
                }
                *have_more = true;
                break;
            }
            ESP_LOGI(TAG, "ICE_REQUEST idx=%u -> %s have_more=%d", (unsigned) index, raw->urls, (int) *have_more);
            return true;
        }
        mapped++;
        found++;
    }
    (void) found;
    ESP_LOGW(TAG, "ICE_REQUEST idx=%u out of range (eligible under use_turn=%d)", (unsigned) index, (int) use_turn);
    return false;
}
