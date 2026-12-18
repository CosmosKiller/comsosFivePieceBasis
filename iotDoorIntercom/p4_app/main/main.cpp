/**
 * @file main.cpp
 * @brief CosmOS SKU5 P4 monolith: Matter security + Hosted Wi‑Fi + RTSP A/V.
 *
 * C6 runs stock Hosted network_adapter only (ADR-017).
 */

#include <cstring>

#include <esp_err.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <nvs_flash.h>

#include <app-common/zap-generated/attributes/Accessors.h>
#include <esp_matter.h>

#include <cosmos_hosted_slave_ota.h>
#include <cosmos_matter_ota.h>
#include <factory_reset_task.h>
#include <rtsp_av_task.h>
#include <security_endpoints.h>
#include <sku5_io.h>

static const char *TAG = "sku5_p4";

using namespace esp_matter;
using namespace esp_matter::attribute;
using namespace chip::app::Clusters;

static bool s_rtsp_started = false;

static void start_rtsp_once(void)
{
    if (s_rtsp_started) {
        return;
    }
    esp_err_t err = rtsp_av_task_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rtsp_av_task_start: %s", esp_err_to_name(err));
        return;
    }
    s_rtsp_started = true;
    ESP_LOGI(TAG, "RTSP listening on :%d", RTSP_AV_PORT);
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
    ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
    start_rtsp_once();
}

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
        start_rtsp_once();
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

    /* Hosted brings up Wi‑Fi remote; Matter owns credentials / connect. */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &on_got_ip, NULL));

    /* If C6 already has Hosted: push staged network_adapter over SDIO when versions differ.
     * On success this restarts the P4 and does not return. First-time C6 still needs Prog-C6. */
    (void)cosmos_hosted_slave_ota_boot();

    err = sku5_io_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sku5_io_init: %s", esp_err_to_name(err));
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
    err = security_endpoints_register_local();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "security_endpoints_register_local: %s", esp_err_to_name(err));
        return;
    }

    err = esp_matter::start(app_event_cb);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_matter::start: %s", esp_err_to_name(err));
        return;
    }

    security_endpoints_mark_matter_started();
    (void)cosmos_matter_ota_configure();
    factory_reset_task();

    ESP_LOGI(TAG, "SKU5 P4 monolith ready — Matter + RTSP (C6 = network_adapter)");
}
