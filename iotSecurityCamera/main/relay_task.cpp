/**
 * @file relay_task.cpp
 * @brief SKU6 relay outputs on GPIO4 and GPIO6, each published as Matter OnOff.
 */

#include <esp_log.h>

#include <relay_task.h>

static const char *TAG = "relay_task";

static const gpio_num_t s_pins[RELAY_COUNT] = {RELAY1_PIN, RELAY2_PIN};
static bool s_gpio_ready = false;

extern "C" esp_err_t relay_task_prepare(void)
{
    if (s_gpio_ready) {
        return ESP_OK;
    }

    gpio_config_t conf = {
        .pin_bit_mask = (1ULL << RELAY1_PIN) | (1ULL << RELAY2_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&conf);
    if (err != ESP_OK) {
        return err;
    }

    gpio_set_level(RELAY1_PIN, 0);
    gpio_set_level(RELAY2_PIN, 0);
    s_gpio_ready = true;
    ESP_LOGI(TAG, "Relays ready on GPIO%d and GPIO%d (held low)", (int)RELAY1_PIN, (int)RELAY2_PIN);
    return ESP_OK;
}

extern "C" esp_err_t relay_endpoint_create(esp_matter::node_t *node, uint16_t endpoint_ids[RELAY_COUNT])
{
    if (node == nullptr || endpoint_ids == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    using namespace esp_matter;
    using namespace esp_matter::endpoint;

    for (uint8_t i = 0; i < RELAY_COUNT; i++) {
        on_off_plug_in_unit::config_t cfg;
        cfg.on_off.on_off = false;
        endpoint_t *ep = on_off_plug_in_unit::create(node, &cfg, ENDPOINT_FLAG_NONE, nullptr);
        if (ep == nullptr) {
            ESP_LOGE(TAG, "Failed to create relay %u endpoint", (unsigned)(i + 1));
            return ESP_FAIL;
        }
        endpoint_ids[i] = endpoint::get_id(ep);
        ESP_LOGI(TAG, "Relay %u OnOff endpoint ID: %u (GPIO%d)", (unsigned)(i + 1), endpoint_ids[i],
                 (int)s_pins[i]);
    }
    return ESP_OK;
}

extern "C" esp_err_t relay_task_set(uint8_t index, bool on)
{
    if (index >= RELAY_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_gpio_ready) {
        esp_err_t err = relay_task_prepare();
        if (err != ESP_OK) {
            return err;
        }
    }

    gpio_set_level(s_pins[index], on ? 1 : 0);
    ESP_LOGI(TAG, "Relay %u GPIO%d %s", (unsigned)(index + 1), (int)s_pins[index], on ? "ON" : "OFF");
    return ESP_OK;
}
