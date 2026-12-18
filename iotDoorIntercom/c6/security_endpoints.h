/*
 * Cosmos SKU5 — security Matter endpoints (doorbell / PIR / tamper / siren).
 * ADR-017: run on P4 with local GPIO. Legacy: C6 + Hosted bridge (c6_app).
 */
#pragma once

#include <esp_err.h>
#include <esp_matter.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t security_endpoints_create(esp_matter::node_t *node);

/** ADR-017: bind GPIO aggregator → Matter attributes (P4 monolith). */
esp_err_t security_endpoints_register_local(void);

/** Legacy split: subscribe to BRIDGE_EVT_SECURITY_IO from P4. */
esp_err_t security_endpoints_register_bridge(void);

void security_endpoints_mark_matter_started(void);
esp_err_t security_endpoints_drive_siren(bool on);
uint16_t security_endpoints_siren_id(void);

#ifdef __cplusplus
}
#endif
