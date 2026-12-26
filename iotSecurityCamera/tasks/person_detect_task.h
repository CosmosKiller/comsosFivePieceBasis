/**
 * @file person_detect_task.h
 * @brief On-device pedestrian detection published as its own Matter occupancy endpoint.
 *
 * PIR occupancy stays the motion sensor. This endpoint reports a person in the
 * camera frame. It does not start the siren or the stream gate.
 */

#ifndef PERSON_DETECT_TASK_H_
#define PERSON_DETECT_TASK_H_

#include <esp_err.h>
#include <esp_matter.h>

/**
 * @brief Create the vision occupancy endpoint.
 *
 * Call before esp_matter::start(). The cluster feature is kVision.
 *
 * @param node Matter node created by the app.
 * @return ESP_OK on success, or an ESP_ERR_* code.
 */
esp_err_t person_detect_endpoint_create(esp_matter::node_t *node);

/**
 * @brief Start the detection task.
 *
 * Call after the camera is initialized. Safe to call more than once.
 * The task copies one JPEG out of the camera ring, returns that frame buffer,
 * then runs the pedestrian model.
 *
 * @return ESP_OK when the task is created.
 */
esp_err_t person_detect_task_start(void);

#endif /* PERSON_DETECT_TASK_H_ */
