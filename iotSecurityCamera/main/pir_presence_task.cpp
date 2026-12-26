/**
 * @file pir_presence_task.cpp
 * @brief Map an AM312-style PIR onto Matter occupancy.
 *
 * Same electrical idea as SKU 5: input, internal pull-down, active-high,
 * any-edge interrupt. No software debounce — PIR is a sensor (SKU5 PIR path
 * posts edges immediately; sustained timing stays separate there).
 */

#include <pir_presence_task.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <clusters/occupancy_sensing/integration.h>

static const char *TAG = "pir_presence";

using namespace esp_matter;
using namespace esp_matter::endpoint;
using namespace chip::app::Clusters;

static uint16_t s_endpoint_id = 0;
static bool s_published_occupied = false;
static QueueHandle_t s_level_queue = nullptr;

static void pir_presence_apply(uint16_t endpoint_id, bool occupied)
{
    if (occupied == s_published_occupied) {
        return;
    }
    s_published_occupied = occupied;
    chip::DeviceLayer::SystemLayer().ScheduleLambda([endpoint_id, occupied]() {
        auto *cluster = OccupancySensing::FindClusterOnEndpoint(endpoint_id);
        if (cluster == nullptr) {
            ESP_LOGE(TAG, "Occupancy cluster missing on ep=%u", endpoint_id);
            return;
        }
        cluster->SetOccupancy(occupied);
        ESP_LOGI(TAG, "PIR ep=%u occupied=%d", endpoint_id, occupied);
    });
}

static void pir_presence_worker(void *arg)
{
    (void)arg;
    bool occupied = false;
    while (xQueueReceive(s_level_queue, &occupied, portMAX_DELAY) == pdTRUE) {
        pir_presence_apply(s_endpoint_id, occupied);
    }
}

static void IRAM_ATTR pir_presence_isr(void *arg)
{
    (void)arg;
    if (s_level_queue == nullptr) {
        return;
    }
    bool occupied = gpio_get_level(PIR_PIN) == 1;
    BaseType_t wake = pdFALSE;
    xQueueOverwriteFromISR(s_level_queue, &occupied, &wake);
    portYIELD_FROM_ISR(wake);
}

esp_err_t pir_presence_endpoint_create(esp_matter::node_t *node)
{
    if (node == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    occupancy_sensor::config_t pir_cfg;
    pir_cfg.occupancy_sensing.occupancy_sensor_type =
        chip::to_underlying(OccupancySensing::OccupancySensorTypeEnum::kPir);
    pir_cfg.occupancy_sensing.occupancy_sensor_type_bitmap =
        chip::to_underlying(OccupancySensing::OccupancySensorTypeBitmap::kPir);
    pir_cfg.occupancy_sensing.feature_flags = chip::to_underlying(OccupancySensing::Feature::kPassiveInfrared);
    endpoint_t *pir_ep = occupancy_sensor::create(node, &pir_cfg, ENDPOINT_FLAG_NONE, nullptr);
    if (pir_ep == nullptr) {
        ESP_LOGE(TAG, "Failed to create PIR occupancy endpoint");
        return ESP_FAIL;
    }

    s_endpoint_id = endpoint::get_id(pir_ep);
    ESP_LOGI(TAG, "Occupancy (PIR) endpoint ID: %u", s_endpoint_id);
    return ESP_OK;
}

esp_err_t pir_presence_task_start(void)
{
    if (s_endpoint_id == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_config_t conf = {
        .pin_bit_mask = (1ULL << PIR_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    esp_err_t err = gpio_config(&conf);
    if (err != ESP_OK) {
        return err;
    }

    s_level_queue = xQueueCreate(1, sizeof(bool));
    if (s_level_queue == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(pir_presence_worker, "pir_presence", 3072, nullptr, 5, nullptr) != pdPASS) {
        vQueueDelete(s_level_queue);
        s_level_queue = nullptr;
        return ESP_ERR_NO_MEM;
    }

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = gpio_isr_handler_add(PIR_PIN, pir_presence_isr, nullptr);
    if (err != ESP_OK) {
        return err;
    }

    pir_presence_apply(s_endpoint_id, gpio_get_level(PIR_PIN) == 1);
    ESP_LOGI(TAG, "PIR ready on GPIO%d (active-high, pull-down, no software debounce)", (int)PIR_PIN);
    return ESP_OK;
}
