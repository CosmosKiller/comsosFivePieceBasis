/**
 * @file cosmos_p4_audio.h
 * @brief P4 Matter→ES8311 audio levels via BRIDGE_CMD_SET_AUDIO.
 */

#pragma once

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register BRIDGE_CMD_SET_AUDIO and seed default mic/speaker levels.
 *
 * Call after bridge_cmd_init(). Levels are applied via av_audio (ES8311),
 * immediately if codecs are open, otherwise on next av_audio_start().
 */
esp_err_t cosmos_p4_audio_init(void);

#ifdef __cplusplus
}
#endif
