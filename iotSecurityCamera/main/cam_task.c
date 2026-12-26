#include <esp_camera.h>
#include <esp_log.h>
#include <stdlib.h>
#include <string.h>

#include <cam_task.h>

#define TAG "cam_task"

esp_err_t cam_task_init()
{
    camera_config_t config = {
        .pin_pwdn = PWDN_GPIO_NUM,
        .pin_reset = RESET_GPIO_NUM,
        .pin_xclk = XCLK_GPIO_NUM,
        .pin_sccb_sda = SIOD_GPIO_NUM,
        .pin_sccb_scl = SIOC_GPIO_NUM,
        .pin_d7 = Y9_GPIO_NUM,
        .pin_d6 = Y8_GPIO_NUM,
        .pin_d5 = Y7_GPIO_NUM,
        .pin_d4 = Y6_GPIO_NUM,
        .pin_d3 = Y5_GPIO_NUM,
        .pin_d2 = Y4_GPIO_NUM,
        .pin_d1 = Y3_GPIO_NUM,
        .pin_d0 = Y2_GPIO_NUM,
        .pin_vsync = VSYNC_GPIO_NUM,
        .pin_href = HREF_GPIO_NUM,
        .pin_pclk = PCLK_GPIO_NUM,

        /* 20 MHz XCLK + HVGA JPEG: lighter frames for RTSP over Wi-Fi. */
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,

        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_HVGA, /* 480x320 — better than VGA under TLS send load */
        .jpeg_quality = 28,           /* higher = smaller/faster JPEG (esp_camera scale) */
        .fb_count = 3,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed with error 0x%x", err);
        return err;
    }

    return ESP_OK;
}

esp_err_t cam_task_copy_jpeg(uint8_t **jpg_copy, size_t *jpg_len)
{
    if (!jpg_copy || !jpg_len) {
        return ESP_ERR_INVALID_ARG;
    }

    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
        ESP_LOGE(TAG, "Camera capture failed");
        return ESP_FAIL;
    }

    if (fb->format != PIXFORMAT_JPEG) {
        if (!frame2jpg(fb, 80, jpg_copy, jpg_len)) {
            ESP_LOGE(TAG, "JPEG compression failed");
            esp_camera_fb_return(fb);
            return ESP_FAIL;
        }
        esp_camera_fb_return(fb);
        return ESP_OK;
    }

    *jpg_len = fb->len;
    *jpg_copy = (uint8_t *)malloc(*jpg_len);
    if (!*jpg_copy) {
        ESP_LOGE(TAG, "JPEG copy alloc failed (%zu)", *jpg_len);
        esp_camera_fb_return(fb);
        return ESP_ERR_NO_MEM;
    }
    memcpy(*jpg_copy, fb->buf, *jpg_len);
    esp_camera_fb_return(fb);
    return ESP_OK;
}