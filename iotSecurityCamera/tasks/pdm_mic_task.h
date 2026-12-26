#ifndef PDM_MIC_TASK_H
#define PDM_MIC_TASK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <esp_err.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** XIAO ESP32-S3 Sense onboard PDM mic (MSM261). */
#define PDM_MIC_CLK_GPIO       42
#define PDM_MIC_DIN_GPIO       41
#define PDM_MIC_SAMPLE_RATE_HZ 16000

/**
 * @brief Initialize PDM RX on I2S0 (Sense CLK=42, DIN=41) and allocate the PCM ring.
 */
esp_err_t pdm_mic_task_init(void);

/**
 * @brief Start or stop capture. RTSP enables the mic when the listener starts.
 */
void pdm_mic_task_set_enabled(bool enable);

/**
 * @brief Non-blocking read of PCM int16 mono samples (host endian).
 *
 * @return Bytes copied into out (0 if empty / disabled).
 */
size_t pdm_mic_task_read(int16_t *out, size_t max_samples, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* PDM_MIC_TASK_H */
