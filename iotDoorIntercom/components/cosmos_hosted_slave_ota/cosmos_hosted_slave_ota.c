/**
 * @file cosmos_hosted_slave_ota.c
 * @brief Hosted SDIO slave OTA from host slave_fw partition (SKU5).
 *
 * Adapted from espressif/esp_hosted examples/host_performs_slave_ota (partition method).
 *
 * Skip logic uses NVS SHA-256 of the staged image (not Hosted stack version vs
 * app_desc.version — those strings do not match for network_adapter and caused
 * an infinite OTA/reboot loop).
 */

#include "cosmos_hosted_slave_ota.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <esp_hosted.h>
#include <esp_hosted_api_types.h>
#include <esp_hosted_ota.h>
#include <esp_log.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/sha256.h>
#include <nvs.h>
#include <nvs_flash.h>

static const char *TAG = "hosted_slave_ota";

#ifndef CONFIG_COSMOS_HOSTED_SLAVE_OTA_PARTITION
#define CONFIG_COSMOS_HOSTED_SLAVE_OTA_PARTITION "slave_fw"
#endif

#define CHUNK_SIZE 1500
#define NVS_NS "c6_slave_ota"
#define NVS_KEY_SHA "img_sha256"

static esp_err_t partition_nonempty(const esp_partition_t *part)
{
    uint8_t buf[256];
    size_t checked = 0;
    while (checked < 1024 && checked < part->size) {
        size_t n = (1024 - checked > sizeof(buf)) ? sizeof(buf) : (1024 - checked);
        esp_err_t err = esp_partition_read(part, checked, buf, n);
        if (err != ESP_OK) {
            return err;
        }
        for (size_t i = 0; i < n; i++) {
            if (buf[i] != 0xFF) {
                return ESP_OK;
            }
        }
        checked += n;
    }
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t parse_image(const esp_partition_t *part, size_t *out_size, char *ver, size_t ver_len)
{
    esp_image_header_t hdr;
    esp_err_t err = esp_partition_read(part, 0, &hdr, sizeof(hdr));
    if (err != ESP_OK) {
        return err;
    }
    if (hdr.magic != ESP_IMAGE_HEADER_MAGIC) {
        ESP_LOGE(TAG, "slave_fw: bad image magic 0x%02x", hdr.magic);
        return ESP_ERR_INVALID_ARG;
    }

    size_t offset = sizeof(hdr);
    size_t total = sizeof(hdr);
    strncpy(ver, "unknown", ver_len - 1);
    ver[ver_len - 1] = '\0';

    for (int i = 0; i < hdr.segment_count; i++) {
        esp_image_segment_header_t seg;
        err = esp_partition_read(part, offset, &seg, sizeof(seg));
        if (err != ESP_OK) {
            return err;
        }
        if (i == 0) {
            esp_app_desc_t desc;
            size_t desc_off = sizeof(hdr) + sizeof(seg);
            if (esp_partition_read(part, desc_off, &desc, sizeof(desc)) == ESP_OK) {
                strncpy(ver, desc.version, ver_len - 1);
                ver[ver_len - 1] = '\0';
            }
        }
        total += sizeof(seg) + seg.data_len;
        offset += sizeof(seg) + seg.data_len;
    }

    total += (16 - (total % 16)) % 16;
    total += 1;
    if (hdr.hash_appended == 1) {
        total += (16 - (total % 16)) % 16;
        total += 32;
    }

    *out_size = total;
    return ESP_OK;
}

static esp_err_t hash_partition_image(const esp_partition_t *part, size_t fw_size, uint8_t out_sha[32])
{
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);

    uint8_t buf[1024];
    size_t offset = 0;
    while (offset < fw_size) {
        size_t n = (fw_size - offset > sizeof(buf)) ? sizeof(buf) : (fw_size - offset);
        esp_err_t err = esp_partition_read(part, offset, buf, n);
        if (err != ESP_OK) {
            mbedtls_sha256_free(&ctx);
            return err;
        }
        mbedtls_sha256_update(&ctx, buf, n);
        offset += n;
    }
    mbedtls_sha256_finish(&ctx, out_sha);
    mbedtls_sha256_free(&ctx);
    return ESP_OK;
}

static bool nvs_sha_matches(const uint8_t sha[32])
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    uint8_t stored[32];
    size_t len = sizeof(stored);
    esp_err_t err = nvs_get_blob(h, NVS_KEY_SHA, stored, &len);
    nvs_close(h);
    return err == ESP_OK && len == 32 && memcmp(stored, sha, 32) == 0;
}

static esp_err_t nvs_sha_store(const uint8_t sha[32])
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, NVS_KEY_SHA, sha, 32);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

static int partition_ota(const char *label)
{
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (!part) {
        ESP_LOGW(TAG, "partition '%s' not found — skip C6 OTA", label);
        return ESP_HOSTED_SLAVE_OTA_NOT_STARTED;
    }

    esp_err_t err = partition_nonempty(part);
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "'%s' empty — flash P4 with staged network_adapter (build_c6.sh)", label);
        return ESP_HOSTED_SLAVE_OTA_NOT_STARTED;
    }
    if (err != ESP_OK) {
        return ESP_HOSTED_SLAVE_OTA_FAILED;
    }

    size_t fw_size = 0;
    char new_ver[32];
    err = parse_image(part, &fw_size, new_ver, sizeof(new_ver));
    if (err != ESP_OK || fw_size == 0 || fw_size > part->size) {
        ESP_LOGE(TAG, "invalid slave image in '%s'", label);
        return ESP_HOSTED_SLAVE_OTA_FAILED;
    }

    uint8_t sha[32];
    err = hash_partition_image(part, fw_size, sha);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hash slave image: %s", esp_err_to_name(err));
        return ESP_HOSTED_SLAVE_OTA_FAILED;
    }

    if (nvs_sha_matches(sha)) {
        ESP_LOGI(TAG, "staged slave image already applied (sha match) — skip OTA");
        return ESP_HOSTED_SLAVE_OTA_NOT_REQUIRED;
    }

    esp_hosted_coprocessor_fwver_t cur = {0};
    if (esp_hosted_get_coprocessor_fwversion(&cur) == ESP_OK) {
        ESP_LOGI(TAG, "C6 Hosted %" PRIu32 ".%" PRIu32 ".%" PRIu32 " → staged app '%s' (%u bytes)",
                 cur.major1, cur.minor1, cur.patch1, new_ver, (unsigned)fw_size);
    } else {
        ESP_LOGW(TAG, "could not read C6 version — proceeding with OTA to '%s'", new_ver);
    }

    ESP_LOGI(TAG, "Hosted SDIO OTA begin (%u bytes)", (unsigned)fw_size);
    err = esp_hosted_slave_ota_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_begin: %s", esp_err_to_name(err));
        return ESP_HOSTED_SLAVE_OTA_FAILED;
    }

    uint8_t chunk[CHUNK_SIZE];
    size_t offset = 0;
    while (offset < fw_size) {
        size_t n = (fw_size - offset > CHUNK_SIZE) ? CHUNK_SIZE : (fw_size - offset);
        err = esp_partition_read(part, offset, chunk, n);
        if (err != ESP_OK) {
            esp_hosted_slave_ota_end();
            return ESP_HOSTED_SLAVE_OTA_FAILED;
        }
        err = esp_hosted_slave_ota_write(chunk, (uint32_t)n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ota_write @%u: %s", (unsigned)offset, esp_err_to_name(err));
            esp_hosted_slave_ota_end();
            return ESP_HOSTED_SLAVE_OTA_FAILED;
        }
        offset += n;
    }

    err = esp_hosted_slave_ota_end();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_end: %s", esp_err_to_name(err));
        return ESP_HOSTED_SLAVE_OTA_FAILED;
    }

    /* Record before activate/restart so a successful transfer is not repeated. */
    err = nvs_sha_store(sha);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs store applied sha: %s (may re-OTA once)", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "Hosted SDIO OTA transfer complete");
    return ESP_HOSTED_SLAVE_OTA_COMPLETED;
}

static void activate_and_restart(void)
{
    bool activate_ok = false;
    esp_hosted_coprocessor_fwver_t ver = {0};
    if (esp_hosted_get_coprocessor_fwversion(&ver) == ESP_OK) {
        if (ver.major1 > 2 || (ver.major1 == 2 && ver.minor1 > 5)) {
            activate_ok = true;
        }
    }

    if (activate_ok) {
        esp_err_t err = esp_hosted_slave_ota_activate();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ota_activate: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "C6 activating new network_adapter");
        }
    } else {
        ESP_LOGI(TAG, "C6 Hosted < 2.6 — activate skipped (slave should reboot on end)");
    }

    ESP_LOGW(TAG, "restarting P4 to resync Hosted after C6 OTA");
    vTaskDelay(pdMS_TO_TICKS(2000));
    esp_restart();
}

esp_err_t cosmos_hosted_slave_ota_boot(void)
{
#if !CONFIG_COSMOS_HOSTED_SLAVE_OTA
    return ESP_OK;
#else
    esp_err_t err = esp_hosted_connect_to_slave();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect_to_slave: %s — skip C6 OTA (needs working Hosted on C6)",
                 esp_err_to_name(err));
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(200));

    int rc = partition_ota(CONFIG_COSMOS_HOSTED_SLAVE_OTA_PARTITION);
    if (rc == ESP_HOSTED_SLAVE_OTA_COMPLETED) {
        activate_and_restart(); /* no return */
    }
    if (rc == ESP_HOSTED_SLAVE_OTA_NOT_REQUIRED) {
        return ESP_OK;
    }
    if (rc == ESP_HOSTED_SLAVE_OTA_NOT_STARTED) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "C6 OTA failed (rc=%d) — continuing with existing slave FW", rc);
    return ESP_FAIL;
#endif
}
