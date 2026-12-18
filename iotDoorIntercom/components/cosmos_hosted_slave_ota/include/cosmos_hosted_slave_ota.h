/**
 * @file cosmos_hosted_slave_ota.h
 * @brief Push staged network_adapter.bin to C6 over Hosted SDIO (no Prog-C6).
 *
 * Requires an already-working Hosted slave on C6. Firmware is read from the
 * host `slave_fw` partition and transferred with esp_hosted_slave_ota_*.
 */
#pragma once

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Connect to Hosted slave and OTA if staged image version differs.
 *
 * On successful update: activates new slave FW and restarts the host (does not return).
 * If partition empty, versions match, or OTA fails: returns and boot continues.
 */
esp_err_t cosmos_hosted_slave_ota_boot(void);

#ifdef __cplusplus
}
#endif
