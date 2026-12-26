#ifndef RTSP_STREAM_TASK_H
#define RTSP_STREAM_TASK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <esp_err.h>
#include <stdbool.h>

/** Plain RTSP (no TLS) for MJPEG + L16 audio. */
#define RTSP_STREAM_PORT 554

/**
 * @brief Start the RTSP listener.
 *
 * Call after Matter commissioning when the board has no fabric yet.
 * Safe to call more than once. Clients are accepted only while the
 * Matter stream gate is On. URL: rtsp://&lt;device-ip&gt;:554/
 */
esp_err_t rtsp_stream_task_start(void);

/**
 * @brief Mirror the Matter stream gate.
 *
 * On starts the microphone. Off stops the microphone and disconnects clients.
 */
void rtsp_stream_task_set_enabled(bool enable);

#ifdef __cplusplus
}
#endif

#endif /* RTSP_STREAM_TASK_H */
