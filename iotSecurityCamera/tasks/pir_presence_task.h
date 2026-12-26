/**
 * @file pir_presence_task.h
 * @brief PIR occupancy on XIAO D1 (GPIO2), same active-high contract as SKU 5.
 *
 * Does not start the siren. The person-detection endpoint stays separate.
 */

#ifndef PIR_PRESENCE_TASK_H_
#define PIR_PRESENCE_TASK_H_

#include <esp_err.h>
#include <esp_matter.h>

#include <driver/gpio.h>

#define PIR_PIN GPIO_NUM_2 /*!< XIAO D1 — AM312 OUT, active-high, 10 kΩ pull-down */

/**
 * @brief Create the PIR occupancy endpoint (passive infrared).
 *
 * Call before esp_matter::start().
 *
 * @param node Matter node created by the app.
 * @return ESP_OK on success, or an ESP_ERR_* code.
 */
esp_err_t pir_presence_endpoint_create(esp_matter::node_t *node);

/**
 * @brief Configure GPIO2 and publish the pin level on both edges (no debounce).
 *
 * Call after esp_matter::start(). Wire an AM312 (or equivalent 3.3 V
 * active-high PIR) from OUT to D1, with a 10 kΩ pull-down to GND.
 *
 * @return ESP_OK when the input and interrupt are armed.
 */
esp_err_t pir_presence_task_start(void);

#endif /* PIR_PRESENCE_TASK_H_ */
