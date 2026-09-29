/**
 * @file door_intercom_task.cpp
 * @brief P4 doorbell GPIO — tact → 3V3 + PD; posts EVT (no Matter on P4).
 */

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/timers.h>

#include <door_intercom_task.h>
#include <evt_service_task.h>

static const char *TAG = "door_intercom_task";

static bool s_initialized = false;
static TimerHandle_t s_debounce_timer = NULL;
/** Last level posted to EVT (-1 = none yet). */
static int s_last_reported = -1;

static void door_intercom_debounce_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    int level = gpio_get_level(DOORBELL_PIN);
    if (level == s_last_reported) {
        return;
    }
    s_last_reported = level;

    /* HIGH = pressed (tact to 3V3 + PD). Matter updates run on C6 via bridge. */
    evt_service_event_t evt = {
        .source = EVT_SOURCE_DOORBELL,
        .type = level ? EVT_TYPE_TRIGGERED : EVT_TYPE_CLEARED,
        .timestamp = 0,
        .value = level,
    };
    evt_service_post(&evt);
}

static void IRAM_ATTR door_intercom_task_doorbell_isr_handler(void *pArg)
{
    (void)pArg;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    /* Retrigger debounce window on every edge; level sampled when quiet. */
    xTimerResetFromISR(s_debounce_timer, &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

esp_err_t door_intercom_task_init(void)
{
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_config_t doorbell_conf = {
        .pin_bit_mask = (1ULL << DOORBELL_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    gpio_config(&doorbell_conf);

    s_debounce_timer = xTimerCreate("doorbell_db", pdMS_TO_TICKS(DEBOUNCE_TIME_MS), pdFALSE, NULL,
                                    door_intercom_debounce_cb);
    if (s_debounce_timer == NULL) {
        ESP_LOGE(TAG, "doorbell debounce timer create failed");
        return ESP_ERR_NO_MEM;
    }

    s_last_reported = gpio_get_level(DOORBELL_PIN);
    gpio_isr_handler_add(DOORBELL_PIN, door_intercom_task_doorbell_isr_handler, NULL);

    ESP_LOGI(TAG, "Doorbell initialized (GPIO%d, tact→3V3+PD, debounce %dms)", DOORBELL_PIN,
             DEBOUNCE_TIME_MS);
    s_initialized = true;
    return ESP_OK;
}
