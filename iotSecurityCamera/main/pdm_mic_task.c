/**
 * @file pdm_mic_task.c
 * @brief Sense onboard PDM mic → PCM ring for RTSP audio (I2S0 only on S3).
 */

#include <driver/i2s_pdm.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/ringbuf.h>
#include <freertos/task.h>
#include <string.h>

#include <pdm_mic_task.h>

#define TAG "pdm_mic"

#define PDM_RING_BYTES   (PDM_MIC_SAMPLE_RATE_HZ * sizeof(int16_t) * 1) /* ~1 s */
#define PDM_READ_SAMPLES 512
/* Software gain: Sense PDM is quiet; S3 slot_cfg has no amplify_num without HP filter. */
#define PDM_SOFT_GAIN 8

static i2s_chan_handle_t s_rx;
static RingbufHandle_t s_ring;
static TaskHandle_t s_task;
static volatile bool s_enabled;

static void pdm_reader_task(void *arg)
{
    (void)arg;
    int16_t *buf = heap_caps_malloc(PDM_READ_SAMPLES * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        ESP_LOGE(TAG, "reader buffer alloc failed");
        vTaskDelete(NULL);
        return;
    }

    while (true) {
        if (!s_enabled || !s_rx) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        size_t got = 0;
        esp_err_t err = i2s_channel_read(s_rx, buf, PDM_READ_SAMPLES * sizeof(int16_t), &got, 100);
        if (err != ESP_OK || got == 0) {
            continue;
        }

        size_t n = got / sizeof(int16_t);
        for (size_t i = 0; i < n; i++) {
            int32_t v = (int32_t)buf[i] * PDM_SOFT_GAIN;
            if (v > 32767) {
                v = 32767;
            } else if (v < -32768) {
                v = -32768;
            }
            buf[i] = (int16_t)v;
        }

        /* Drop oldest if full so RTSP never blocks the I2S DMA. */
        while (xRingbufferSend(s_ring, buf, got, 0) != pdTRUE) {
            size_t item_size = 0;
            void *item = xRingbufferReceiveUpTo(s_ring, &item_size, 0, got);
            if (!item) {
                break;
            }
            vRingbufferReturnItem(s_ring, item);
        }
    }
}

esp_err_t pdm_mic_task_init(void)
{
    if (s_rx) {
        return ESP_OK;
    }

    s_ring = xRingbufferCreate(PDM_RING_BYTES, RINGBUF_TYPE_BYTEBUF);
    if (!s_ring) {
        ESP_LOGE(TAG, "PCM ring alloc failed");
        return ESP_ERR_NO_MEM;
    }

    /* PDM RX must use I2S0 on ESP32-S3. */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    esp_err_t err = i2s_new_channel(&chan_cfg, NULL, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_pdm_rx_config_t pdm_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(PDM_MIC_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg =
            {
                .clk = PDM_MIC_CLK_GPIO,
                .din = PDM_MIC_DIN_GPIO,
                .invert_flags =
                    {
                        .clk_inv = false,
                    },
            },
    };
    err = i2s_channel_init_pdm_rx_mode(s_rx, &pdm_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_pdm_rx_mode failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = NULL;
        return err;
    }

    if (xTaskCreatePinnedToCore(pdm_reader_task, "pdm_mic", 3072, NULL, 5, &s_task, 1) != pdPASS) {
        ESP_LOGE(TAG, "reader task create failed");
        i2s_del_channel(s_rx);
        s_rx = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "PDM mic ready (CLK=%d DIN=%d %u Hz mono, soft_gain=%d)", PDM_MIC_CLK_GPIO, PDM_MIC_DIN_GPIO,
             PDM_MIC_SAMPLE_RATE_HZ, PDM_SOFT_GAIN);
    if (s_enabled) {
        s_enabled = false;
        pdm_mic_task_set_enabled(true);
    }
    return ESP_OK;
}

void pdm_mic_task_set_enabled(bool enable)
{
    if (!s_rx) {
        s_enabled = enable;
        return;
    }

    if (enable == s_enabled) {
        return;
    }

    if (enable) {
        esp_err_t err = i2s_channel_enable(s_rx);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
            return;
        }
        /* Drain stale samples. */
        size_t item_size = 0;
        void *item;
        while ((item = xRingbufferReceiveUpTo(s_ring, &item_size, 0, PDM_RING_BYTES)) != NULL) {
            vRingbufferReturnItem(s_ring, item);
        }
        s_enabled = true;
        ESP_LOGI(TAG, "capture ON");
    } else {
        s_enabled = false;
        esp_err_t err = i2s_channel_disable(s_rx);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "i2s_channel_disable: %s", esp_err_to_name(err));
        }
        ESP_LOGI(TAG, "capture OFF");
    }
}

size_t pdm_mic_task_read(int16_t *out, size_t max_samples, uint32_t timeout_ms)
{
    if (!out || max_samples == 0 || !s_ring || !s_enabled) {
        return 0;
    }

    size_t want = max_samples * sizeof(int16_t);
    size_t got = 0;
    void *item = xRingbufferReceiveUpTo(s_ring, &got, pdMS_TO_TICKS(timeout_ms), want);
    if (!item || got == 0) {
        return 0;
    }
    memcpy(out, item, got);
    vRingbufferReturnItem(s_ring, item);
    return got;
}
