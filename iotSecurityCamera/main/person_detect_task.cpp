/**
 * @file person_detect_task.cpp
 * @brief Run Espressif's pedestrian detector on copied camera JPEGs.
 *
 * The model (espressif/pedestrian_detect, pico_s8_v1) is Apache-2.0 via esp-dl.
 * CSI presence is a different endpoint and is not written here.
 */

#include <person_detect_task.h>

#include <dl_image_jpeg.hpp>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <pedestrian_detect.hpp>
#include <string.h>

#include <clusters/occupancy_sensing/integration.h>

static const char *TAG = "person_detect";

using namespace esp_matter;
using namespace esp_matter::endpoint;
using namespace chip::app::Clusters;

static constexpr int64_t PERSON_HOLD_US = 2 * 1000 * 1000;
static constexpr uint32_t PERSON_LOOP_DELAY_MS = 200;

static uint16_t s_endpoint_id = 0;
static bool s_published_occupied = false;
static bool s_task_started = false;

static void person_detect_apply(uint16_t endpoint_id, bool occupied)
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
        ESP_LOGI(TAG, "Person ep=%u occupied=%d", endpoint_id, occupied);
    });
}

static esp_err_t person_detect_copy_jpeg(uint8_t **jpg_copy, size_t *jpg_len)
{
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb == nullptr) {
        return ESP_FAIL;
    }
    if (fb->format != PIXFORMAT_JPEG || fb->len == 0) {
        esp_camera_fb_return(fb);
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t *copy = static_cast<uint8_t *>(heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (copy == nullptr) {
        esp_camera_fb_return(fb);
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, fb->buf, fb->len);
    *jpg_len = fb->len;
    *jpg_copy = copy;
    esp_camera_fb_return(fb);
    return ESP_OK;
}

static void person_detect_task(void *arg)
{
    (void)arg;
    PedestrianDetect *detect = new PedestrianDetect();
    int64_t last_person_us = 0;

    while (true) {
        uint8_t *jpg = nullptr;
        size_t jpg_len = 0;
        esp_err_t err = person_detect_copy_jpeg(&jpg, &jpg_len);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(PERSON_LOOP_DELAY_MS));
            continue;
        }

        dl::image::jpeg_img_t jpeg_img = {.data = jpg, .data_len = jpg_len};
        auto img = dl::image::sw_decode_jpeg(jpeg_img, dl::image::DL_IMAGE_PIX_TYPE_RGB888);
        heap_caps_free(jpg);

        bool seen = false;
        if (img.data != nullptr) {
            auto &results = detect->run(img);
            seen = !results.empty();
            heap_caps_free(img.data);
        }

        const int64_t now = esp_timer_get_time();
        if (seen) {
            last_person_us = now;
        }
        const bool occupied = last_person_us != 0 && (now - last_person_us) < PERSON_HOLD_US;
        person_detect_apply(s_endpoint_id, occupied);
        vTaskDelay(pdMS_TO_TICKS(PERSON_LOOP_DELAY_MS));
    }
}

esp_err_t person_detect_endpoint_create(esp_matter::node_t *node)
{
    if (node == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    occupancy_sensor::config_t person_cfg;
    person_cfg.occupancy_sensing.feature_flags = chip::to_underlying(OccupancySensing::Feature::kVision);
    endpoint_t *person_ep = occupancy_sensor::create(node, &person_cfg, ENDPOINT_FLAG_NONE, nullptr);
    if (person_ep == nullptr) {
        ESP_LOGE(TAG, "Failed to create person occupancy endpoint");
        return ESP_FAIL;
    }

    s_endpoint_id = endpoint::get_id(person_ep);
    ESP_LOGI(TAG, "Occupancy (person) endpoint ID: %u", s_endpoint_id);
    return ESP_OK;
}

esp_err_t person_detect_task_start(void)
{
    if (s_endpoint_id == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_task_started) {
        return ESP_OK;
    }

    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(person_detect_task, "person_detect", 16384, nullptr, 4, nullptr, 1,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_task_started = true;
    return ESP_OK;
}
