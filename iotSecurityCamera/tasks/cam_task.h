#ifndef CAM_TASK_H
#define CAM_TASK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <esp_err.h>

// AI-Thinker ESP32-CAM pin configuration
/* #define PWDN_GPIO_NUM  32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM  0
#define SIOD_GPIO_NUM  26
#define SIOC_GPIO_NUM  27

#define Y9_GPIO_NUM    35
#define Y8_GPIO_NUM    34
#define Y7_GPIO_NUM    39
#define Y6_GPIO_NUM    36
#define Y5_GPIO_NUM    21
#define Y4_GPIO_NUM    19
#define Y3_GPIO_NUM    18
#define Y2_GPIO_NUM    5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM  23
#define PCLK_GPIO_NUM  22 */

// Seeed XIAO ESP32S3 Sense pin configuration
#define PWDN_GPIO_NUM  -1
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM  10
#define SIOD_GPIO_NUM  40
#define SIOC_GPIO_NUM  39

#define Y9_GPIO_NUM    48
#define Y8_GPIO_NUM    11
#define Y7_GPIO_NUM    12
#define Y6_GPIO_NUM    14
#define Y5_GPIO_NUM    16
#define Y4_GPIO_NUM    18
#define Y3_GPIO_NUM    17
#define Y2_GPIO_NUM    15
#define VSYNC_GPIO_NUM 38
#define HREF_GPIO_NUM  47
#define PCLK_GPIO_NUM  13

/**
 * @brief Camera setup and initialization
 *
 * @return esp_err_t
 */
esp_err_t cam_task_init();

/**
 * @brief Copy one JPEG out of the camera ring and release the FB immediately.
 *
 * Caller must free(*jpg_copy). Do not hold the camera FB across network I/O.
 *
 * @param[out] jpg_copy Heap buffer with JPEG bytes
 * @param[out] jpg_len  Length of JPEG
 * @return ESP_OK on success
 */
esp_err_t cam_task_copy_jpeg(uint8_t **jpg_copy, size_t *jpg_len);

#ifdef __cplusplus
}
#endif

#endif // CAM_TASK_H