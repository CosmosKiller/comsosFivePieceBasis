/**
 * @file main.cpp
 * @brief CosmOS SKU5 C6: Matter doorbell/PIR/tamper/siren + Hosted slave bridge.
 *
 * No Matter camera endpoint. A/V is RTSP on the P4.
 */

#include <esp_err.h>
#include <esp_log.h>
#include <nvs_flash.h>

#include <app-common/zap-generated/attributes/Accessors.h>
#include <esp_matter.h>

#include <cosmos_hosted_bridge.h>
#include <cosmos_matter_ota.h>
#include <factory_reset_task.h>
#include <security_endpoints.h>

static const char *TAG = "sku5_c6";

using namespace esp_matter;
using namespace esp_matter::attribute;
using namespace chip::app::Clusters;

static esp_err_t app_attribute_update_cb(attribute::callback_type_t type, uint16_t endpoint_id, uint32_t cluster_id,
                                         uint32_t attribute_id, esp_matter_attr_val_t *val, void *priv_data)
{
    (void)priv_data;
    if (type != attribute::PRE_UPDATE) {
        return ESP_OK;
    }
    if (endpoint_id == security_endpoints_siren_id() && cluster_id == OnOff::Id &&
        attribute_id == OnOff::Attributes::OnOff::Id && val) {
        esp_err_t err = security_endpoints_drive_siren(val->val.b);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "drive_siren failed: %s", esp_err_to_name(err));
        }
    }
    return ESP_OK;
}

static void app_event_cb(const ChipDeviceEvent *event, intptr_t arg)
{
    (void)arg;
    switch (event->Type) {
    case chip::DeviceLayer::DeviceEventType::kInterfaceIpAddressChanged:
        ESP_LOGI(TAG, "Interface IP changed");
        break;
    default:
        break;
    }
}

extern "C" void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    err = bridge_cmd_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "bridge_cmd_init: %s (Hosted may still be starting)", esp_err_to_name(err));
    }

    node::config_t node_config;
    node_t *node = node::create(&node_config, app_attribute_update_cb, NULL);
    if (node == nullptr) {
        ESP_LOGE(TAG, "node::create failed");
        return;
    }

    err = security_endpoints_create(node);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "security_endpoints_create: %s", esp_err_to_name(err));
        return;
    }
    err = security_endpoints_register_bridge();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "security bridge register: %s", esp_err_to_name(err));
    }

    err = esp_matter::start(app_event_cb);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_matter::start: %s", esp_err_to_name(err));
        return;
    }

    security_endpoints_mark_matter_started();
    (void)security_endpoints_register_bridge();
    (void)cosmos_matter_ota_configure();
    factory_reset_task();

    ESP_LOGI(TAG, "SKU5 C6 ready — Matter security I/O only (A/V = P4 RTSP)");
}
