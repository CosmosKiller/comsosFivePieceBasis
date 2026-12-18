/**
 * @file av_audio.h
 * @brief CosmOS P4 ES8311 + Opus capture/playback (no KVS media_stream).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *data;
    size_t len;
} av_audio_frame_t;

esp_err_t av_audio_init(void);
esp_err_t av_audio_start(void);
void av_audio_stop(void);

/** Refcounted start for listen + talkback sessions sharing one codec. */
esp_err_t av_audio_acquire(void);
void av_audio_release(void);

/** Apply Matter-style mic/spk levels (1–254) + mute. Safe before codec open. */
void av_audio_set_levels(uint8_t mic_vol, bool mic_mute, uint8_t spk_vol, bool spk_mute);

/** Non-blocking: copy next Opus mic frame into *out (caller frees out->data). */
esp_err_t av_audio_get_opus(av_audio_frame_t *out, uint32_t timeout_ms);

/** Queue Opus talkback for speaker decode/play. */
esp_err_t av_audio_play_opus(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
