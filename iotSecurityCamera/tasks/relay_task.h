/**
 * @file relay_task.h
 * @brief Two active-high relay drives on XIAO D3 (GPIO4) and D5 (GPIO6).
 *
 * Each channel is a Matter OnOff plug-in unit. Pins stay low at boot.
 * Drive the coil through an NPN or a 3.3 V relay module. Do not source coil
 * current from the pin. Do not reuse D0, D1, D4, BOOT, UART, or camera DVP pins.
 */

#ifndef RELAY_TASK_H_
#define RELAY_TASK_H_

#include <stdbool.h>
#include <stdint.h>

#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_matter.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RELAY1_PIN GPIO_NUM_4 /*!< XIAO D3 — active-high relay 1 */
#define RELAY2_PIN GPIO_NUM_6 /*!< XIAO D5 — active-high relay 2 */

#define RELAY_COUNT 2

/**
 * @brief Configure both relay pins as outputs held low, with internal pull-downs.
 *
 * Call once at boot so the coils stay off before Matter starts.
 */
esp_err_t relay_task_prepare(void);

/**
 * @brief Create the two relay OnOff endpoints. Call before esp_matter::start().
 *
 * @param node Matter node created by the app.
 * @param endpoint_ids Receives the two endpoint IDs, index 0 then 1.
 * @return ESP_OK on success, or an ESP_ERR_* code.
 */
esp_err_t relay_endpoint_create(esp_matter::node_t *node, uint16_t endpoint_ids[RELAY_COUNT]);

/**
 * @brief Drive one relay. Index is 0 for GPIO4 and 1 for GPIO6.
 *
 * @param index Relay channel.
 * @param on True to energize the coil (pin high).
 * @return ESP_OK, or ESP_ERR_INVALID_ARG if the index is out of range.
 */
esp_err_t relay_task_set(uint8_t index, bool on);

#ifdef __cplusplus
}
#endif

#endif /* RELAY_TASK_H_ */
