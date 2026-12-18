/**
 * @file av_video.h
 * @brief CosmOS P4 OV5647 → ISP → H.264 capture (RAW8 800×800 path).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AV_VIDEO_WIDTH  800
#define AV_VIDEO_HEIGHT 800
#define AV_VIDEO_FPS    15
/* 800 kbps IDRs stall RTSP TCP → go2rtc i/o timeout; 500 keeps door view usable. */
#define AV_VIDEO_BITRATE_KBPS 500

typedef struct {
    uint8_t *data;
    size_t len;
    bool keyframe;
} av_video_frame_t;

esp_err_t av_video_init(void);
esp_err_t av_video_start(void);
void av_video_stop(void);

/** Drop frames until the next IDR (call on PLAY / after a dropped AU). */
void av_video_request_keyframe(void);

/** Non-blocking get of one Annex-B access unit (caller frees out->data). */
esp_err_t av_video_get_h264(av_video_frame_t *out, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
