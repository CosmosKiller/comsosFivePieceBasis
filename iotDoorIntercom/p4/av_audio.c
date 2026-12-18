/**
 * @file av_audio.c
 * @brief ES8311 mic → Opus TX (Waveshare / Function EV pinout; no BSP audio APIs).
 *
 * Registry BSP 4.x dropped codec helpers (CAPS_AUDIO=0). Init I2S + ES8311 via
 * esp_codec_dev directly. Pins match docs/HARDWARE.md SKU5.
 */

#include <math.h>
#include <string.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/i2s_std.h>
#include <esp_check.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <esp_codec_dev.h>
#include <esp_codec_dev_defaults.h>
#include <esp_opus_dec.h>
#include <esp_opus_enc.h>
#include <es8311_codec.h>

#include <av_audio.h>

static const char *TAG = "av_audio";

#define SAMPLE_RATE 16000
#define CHANNELS 1
#define FRAME_MS 20
#define FRAME_SAMPLES (SAMPLE_RATE * FRAME_MS / 1000)
#define OPUS_BITRATE 24000
#define OUT_QUEUE_LEN 24
/* Deep enough for ~2 s of 20 ms Opus while video FU trains stall the decoder. */
#define IN_QUEUE_LEN 128
#define PCM_OUT_BYTES (FRAME_SAMPLES * sizeof(int16_t) * CHANNELS)
/* ES8311 PGA: 0–42 dB in 6 dB steps. 42 + digital boost hard-clips → crackle. */
#define AV_MIC_GAIN_DB 24.0f
#define AV_MIC_DIGITAL_GAIN 2

/* Waveshare ESP32-P4-WIFI6 / Function EV audio map */
#define AV_I2C_SDA GPIO_NUM_7
#define AV_I2C_SCL GPIO_NUM_8
#define AV_I2S_MCLK GPIO_NUM_13
#define AV_I2S_SCLK GPIO_NUM_12
#define AV_I2S_WS GPIO_NUM_10
#define AV_I2S_DOUT GPIO_NUM_9
#define AV_I2S_DIN GPIO_NUM_11
#define AV_PA_EN GPIO_NUM_53

static uint8_t s_mic_vol = 254;
static uint8_t s_spk_vol = 254;
static bool s_mic_mute;
static bool s_spk_mute;
static bool s_running;
static QueueHandle_t s_out_q;
static QueueHandle_t s_in_q;
static TaskHandle_t s_enc_task;
static TaskHandle_t s_dec_task;
static void *s_opus_enc;
static void *s_opus_dec;
static SemaphoreHandle_t s_tx_mu;
static int s_audio_refs;
static volatile int64_t s_talk_last_us;

static i2c_master_bus_handle_t s_i2c;
static i2s_chan_handle_t s_i2s_tx;
static i2s_chan_handle_t s_i2s_rx;
static esp_codec_dev_handle_t s_codec;

/** Write PCM to ES8311 (single writer — encoder must not touch TX). */
static void codec_write_pcm(const void *pcm, int bytes)
{
    if (s_codec == NULL || pcm == NULL || bytes <= 0) {
        return;
    }
    if (s_tx_mu) {
        xSemaphoreTake(s_tx_mu, portMAX_DELAY);
    }
    (void)esp_codec_dev_write(s_codec, (void *)pcm, bytes);
    if (s_tx_mu) {
        xSemaphoreGive(s_tx_mu);
    }
}

/** Downmix/resample decoded PCM to 16 kHz mono for ES8311. */
static int pcm_to_spk_16k_mono(const int16_t *in, int in_bytes, int in_ch, int in_rate, int16_t *out,
                               int out_cap_bytes)
{
    if (!in || !out || in_bytes <= 0 || in_ch < 1 || in_rate < SAMPLE_RATE) {
        return 0;
    }
    int in_frames = in_bytes / (int)(sizeof(int16_t) * (size_t)in_ch);
    int out_frames = (in_frames * SAMPLE_RATE) / in_rate;
    if (out_frames * (int)sizeof(int16_t) > out_cap_bytes) {
        out_frames = out_cap_bytes / (int)sizeof(int16_t);
    }
    /* Boxcar average over the decimation window — pick-one sounded crackly. */
    const int step = in_rate / SAMPLE_RATE;
    for (int i = 0; i < out_frames; i++) {
        int src0 = i * step;
        if (src0 >= in_frames) {
            src0 = in_frames - 1;
        }
        int32_t acc = 0;
        int n = 0;
        for (int k = 0; k < step && (src0 + k) < in_frames; k++) {
            int idx = (src0 + k) * in_ch;
            if (in_ch >= 2) {
                acc += ((int32_t)in[idx] + (int32_t)in[idx + 1]) / 2;
            } else {
                acc += in[idx];
            }
            n++;
        }
        out[i] = (int16_t)(n ? (acc / n) : 0);
    }
    return out_frames * (int)sizeof(int16_t);
}

static float matter_to_mic_db(uint8_t v)
{
    if (v < 1) {
        v = 1;
    }
    if (v > 254) {
        v = 254;
    }
    float db = ((float)(v - 1) * 42.0f) / 253.0f;
    int step = (int)((db + 5.999f) / 6.0f);
    if (step < 0) {
        step = 0;
    }
    if (step > 7) {
        step = 7;
    }
    return (float)(step * 6);
}

static void apply_codec_levels(void)
{
    if (s_codec == NULL) {
        return;
    }
    /* Prefer fixed lab gain; Matter mic level still drives mute only for now. */
    (void)esp_codec_dev_set_in_gain(s_codec, AV_MIC_GAIN_DB);
    (void)esp_codec_dev_set_in_mute(s_codec, s_mic_mute);
    float vol = ((float)(s_spk_vol < 1 ? 1 : s_spk_vol) / 254.0f) * 100.0f;
    (void)esp_codec_dev_set_out_vol(s_codec, vol);
    (void)esp_codec_dev_set_out_mute(s_codec, s_spk_mute);
    (void)s_mic_vol; /* Matter mic level reserved; PGA fixed at AV_MIC_GAIN_DB */
}

void av_audio_set_levels(uint8_t mic_vol, bool mic_mute, uint8_t spk_vol, bool spk_mute)
{
    s_mic_vol = mic_vol ? mic_vol : 1;
    s_spk_vol = spk_vol ? spk_vol : 1;
    s_mic_mute = mic_mute;
    s_spk_mute = spk_mute;
    apply_codec_levels();
}

static esp_err_t open_es8311(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = AV_I2C_SDA,
        .scl_io_num = AV_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    /* Camera SCCB owns I2C0 (av_video create-first). Only create if absent —
     * calling new_master_bus on a live bus thrashes the peripheral. */
    esp_err_t err = i2c_master_get_bus_handle(I2C_NUM_0, &s_i2c);
    if (err != ESP_OK || s_i2c == NULL) {
        err = i2c_new_master_bus(&bus_cfg, &s_i2c);
        if (err == ESP_ERR_INVALID_STATE) {
            err = i2c_master_get_bus_handle(I2C_NUM_0, &s_i2c);
        }
    }
    if (err != ESP_OK) {
        return err;
    }

    /* Waveshare WIFI6 / Function EV: duplex MONO @ 16 kHz (stereo left the RX hung). */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 240;
    /* Without this, TX underrun stalls the shared BCLK/WS and mic RX hangs. */
    chan_cfg.auto_clear_after_cb = true;
    chan_cfg.auto_clear_before_cb = true;
    err = i2s_new_channel(&chan_cfg, &s_i2s_tx, &s_i2s_rx);
    if (err != ESP_OK) {
        return err;
    }
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg =
            {
                .mclk = AV_I2S_MCLK,
                .bclk = AV_I2S_SCLK,
                .ws = AV_I2S_WS,
                .dout = AV_I2S_DOUT,
                .din = AV_I2S_DIN,
                .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
            },
    };
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_i2s_tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_i2s_rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_i2s_tx), TAG, "i2s tx en");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_i2s_rx), TAG, "i2s rx en");

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = s_i2s_rx,
        .tx_handle = s_i2s_tx,
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_0,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = s_i2c,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();

    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = AV_PA_EN,
        .use_mclk = true,
        .digital_mic = false,
        .hw_gain =
            {
                .pa_voltage = 5.0,
                .codec_dac_voltage = 3.3,
            },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&es_cfg);
    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    if (s_codec == NULL) {
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 1,
        .sample_rate = SAMPLE_RATE,
        /* Force LEFT slot — mask 0 becomes BOTH and doubles the sample cadence. */
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
    };
    err = esp_codec_dev_open(s_codec, &fs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_open: %s", esp_err_to_name(err));
        s_codec = NULL;
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    apply_codec_levels();
    ESP_LOGI(TAG, "ES8311 open @ %d Hz mono (PA GPIO%d, mic gain %.0f dB)", SAMPLE_RATE,
             (int)AV_PA_EN, (double)AV_MIC_GAIN_DB);
    return ESP_OK;
}

static void encoder_task(void *arg)
{
    (void)arg;
    const size_t pcm_bytes = FRAME_SAMPLES * sizeof(int16_t) * CHANNELS;
    int16_t *pcm = calloc(1, pcm_bytes);
    uint8_t *out = calloc(1, 400);
    if (!pcm || !out) {
        free(pcm);
        free(out);
        vTaskDelete(NULL);
        return;
    }

    uint32_t frames = 0;
    while (s_running) {
        if (s_codec == NULL) {
            /* Soft tone so RTSP still carries audio without codec. */
            static uint32_t phase;
            for (int i = 0; i < FRAME_SAMPLES; i++) {
                pcm[i] = (int16_t)(sinf(2.0f * 3.1415926f * 440.0f * (phase + i) / SAMPLE_RATE) * 4000);
            }
            phase += FRAME_SAMPLES;
            vTaskDelay(pdMS_TO_TICKS(FRAME_MS));
        } else {
            /*
             * Do NOT write silence here — that stomped talkback on the shared
             * I2S TX. Decoder owns TX (talkback or idle silence) so BCLK stays up.
             */
            int cret = esp_codec_dev_read(s_codec, pcm, (int)pcm_bytes);
            if (cret != ESP_CODEC_DEV_OK) {
                ESP_LOGW(TAG, "codec_read err %d", cret);
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
        }

        if (s_mic_mute) {
            memset(pcm, 0, pcm_bytes);
        } else if (AV_MIC_DIGITAL_GAIN != 1) {
            for (size_t i = 0; i < FRAME_SAMPLES; i++) {
                int32_t v = (int32_t)pcm[i] * AV_MIC_DIGITAL_GAIN;
                if (v > 32767) {
                    v = 32767;
                } else if (v < -32768) {
                    v = -32768;
                }
                pcm[i] = (int16_t)v;
            }
        }

        if ((frames++ % 250) == 0) {
            int16_t peak = 0;
            for (size_t i = 0; i < FRAME_SAMPLES; i++) {
                int16_t a = pcm[i] < 0 ? (int16_t)-pcm[i] : pcm[i];
                if (a > peak) {
                    peak = a;
                }
            }
            ESP_LOGI(TAG, "mic peak=%d codec=%s", (int)peak, s_codec ? "es8311" : "tone");
        }

        esp_audio_enc_in_frame_t in_f = {.buffer = (uint8_t *)pcm, .len = (int)pcm_bytes};
        esp_audio_enc_out_frame_t out_f = {.buffer = out, .len = 400};
        if (esp_opus_enc_process(s_opus_enc, &in_f, &out_f) != ESP_AUDIO_ERR_OK ||
            out_f.encoded_bytes <= 0) {
            continue;
        }
        av_audio_frame_t frame = {.data = malloc((size_t)out_f.encoded_bytes),
                                  .len = (size_t)out_f.encoded_bytes};
        if (frame.data == NULL) {
            continue;
        }
        memcpy(frame.data, out, frame.len);
        if (xQueueSend(s_out_q, &frame, 0) != pdTRUE) {
            free(frame.data);
        }
    }
    free(pcm);
    free(out);
    vTaskDelete(NULL);
}

static void decoder_task(void *arg)
{
    (void)arg;
    /* WebRTC/go2rtc Opus is typically 48 kHz stereo (~20 ms → ~3840 B PCM). */
    uint8_t *pcm = calloc(1, 16384);
    int16_t *spk = calloc(1, PCM_OUT_BYTES * 4);
    int16_t *silence = calloc(1, PCM_OUT_BYTES);
    if (!pcm || !spk) {
        free(pcm);
        free(spk);
        free(silence);
        vTaskDelete(NULL);
        return;
    }
    uint32_t pcm_cap = 16384;
    uint32_t ok_n = 0;
    uint32_t fail_n = 0;

    while (s_running) {
        av_audio_frame_t frame;
        if (xQueueReceive(s_in_q, &frame, pdMS_TO_TICKS(5)) != pdTRUE) {
            /* Keep duplex BCLK/WS alive, but not while talkback is active. */
            int64_t now = esp_timer_get_time();
            /* Hold talkback gap longer so brief jitter does not inject silence cracks. */
            if (silence && s_codec && !s_spk_mute && (now - s_talk_last_us) > 400000) {
                codec_write_pcm(silence, (int)PCM_OUT_BYTES);
            }
            continue;
        }
        if (!frame.data || frame.len == 0 || s_opus_dec == NULL || s_codec == NULL || s_spk_mute) {
            free(frame.data);
            continue;
        }

        size_t in_len = frame.len;
        esp_audio_dec_in_raw_t raw = {
            .buffer = frame.data,
            .len = (uint32_t)frame.len,
        };
        esp_audio_dec_out_frame_t out = {
            .buffer = pcm,
            .len = pcm_cap,
        };
        esp_audio_dec_info_t info = {0};
        esp_audio_err_t ret = esp_opus_dec_decode(s_opus_dec, &raw, &out, &info);
        if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > pcm_cap) {
            uint8_t *grow = realloc(pcm, out.needed_size);
            if (grow) {
                pcm = grow;
                pcm_cap = out.needed_size;
                out.buffer = pcm;
                out.len = pcm_cap;
                ret = esp_opus_dec_decode(s_opus_dec, &raw, &out, &info);
            }
        }
        free(frame.data);
        if (ret != ESP_AUDIO_ERR_OK || out.decoded_size == 0) {
            fail_n++;
            if ((fail_n % 50) == 1) {
                ESP_LOGW(TAG, "opus talkback decode fail ret=%d len=%u", (int)ret,
                         (unsigned)in_len);
            }
            continue;
        }
        int in_ch = info.channel ? (int)info.channel : 2;
        int in_rate = info.sample_rate ? (int)info.sample_rate : 48000;
        int spk_bytes =
            pcm_to_spk_16k_mono((const int16_t *)pcm, (int)out.decoded_size, in_ch, in_rate, spk,
                                (int)(PCM_OUT_BYTES * 2));
        if (spk_bytes <= 0) {
            fail_n++;
            continue;
        }
        codec_write_pcm(spk, spk_bytes);
        s_talk_last_us = esp_timer_get_time();
        ok_n++;
        if ((ok_n % 50) == 1) {
            ESP_LOGI(TAG, "talkback play ok=%u fail=%u pcm=%u→%d rate=%d ch=%d", (unsigned)ok_n,
                     (unsigned)fail_n, (unsigned)out.decoded_size, spk_bytes, in_rate, in_ch);
        }
    }
    free(pcm);
    free(spk);
    free(silence);
    vTaskDelete(NULL);
}

esp_err_t av_audio_init(void)
{
    if (s_out_q) {
        return ESP_OK;
    }
    s_out_q = xQueueCreate(OUT_QUEUE_LEN, sizeof(av_audio_frame_t));
    s_in_q = xQueueCreate(IN_QUEUE_LEN, sizeof(av_audio_frame_t));
    if (!s_out_q || !s_in_q) {
        return ESP_ERR_NO_MEM;
    }

    esp_opus_enc_config_t enc_cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
    enc_cfg.sample_rate = SAMPLE_RATE;
    enc_cfg.channel = CHANNELS;
    enc_cfg.bits_per_sample = 16;
    enc_cfg.bitrate = OPUS_BITRATE;
    enc_cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    if (esp_opus_enc_open(&enc_cfg, sizeof(enc_cfg), &s_opus_enc) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "opus enc open failed");
        return ESP_FAIL;
    }

    /* Match go2rtc/WebRTC SDP opus/48000/2; convert to 16 kHz mono for ES8311. */
    esp_opus_dec_cfg_t dec_cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    dec_cfg.sample_rate = ESP_AUDIO_SAMPLE_RATE_48K;
    dec_cfg.channel = ESP_AUDIO_DUAL;
    dec_cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_20_MS;
    dec_cfg.self_delimited = false;
    if (esp_opus_dec_open(&dec_cfg, sizeof(dec_cfg), &s_opus_dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "opus dec open failed");
        return ESP_FAIL;
    }

    if (s_tx_mu == NULL) {
        s_tx_mu = xSemaphoreCreateMutex();
    }

    esp_err_t err = open_es8311();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ES8311 init failed (%s) — tone stub", esp_err_to_name(err));
        s_codec = NULL;
    }
    return ESP_OK;
}

esp_err_t av_audio_start(void)
{
    if (s_running) {
        return ESP_OK;
    }
    s_running = true;
    /* esp_opus_enc/dec use large stack frames; 8K overflows (stack-guard fault). */
    if (xTaskCreatePinnedToCore(encoder_task, "av_opus_tx", 24576, NULL, 5, &s_enc_task, 0) !=
        pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    /* Decoder on CPU1 (with rtsp_cli) above encoder so talkback beats mic+encode. */
    if (xTaskCreatePinnedToCore(decoder_task, "av_opus_rx", 24576, NULL, 8, &s_dec_task, 1) !=
        pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t av_audio_acquire(void)
{
    esp_err_t err = av_audio_init();
    if (err != ESP_OK) {
        return err;
    }
    err = av_audio_start();
    if (err != ESP_OK) {
        return err;
    }
    s_audio_refs++;
    return ESP_OK;
}

void av_audio_release(void)
{
    if (s_audio_refs > 0) {
        s_audio_refs--;
    }
    if (s_audio_refs == 0) {
        av_audio_stop();
    }
}

void av_audio_stop(void)
{
    s_running = false;
    vTaskDelay(pdMS_TO_TICKS(50));
    av_audio_frame_t f;
    while (s_out_q && xQueueReceive(s_out_q, &f, 0) == pdTRUE) {
        free(f.data);
    }
    while (s_in_q && xQueueReceive(s_in_q, &f, 0) == pdTRUE) {
        free(f.data);
    }
}

esp_err_t av_audio_get_opus(av_audio_frame_t *out, uint32_t timeout_ms)
{
    if (!out || !s_out_q) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueReceive(s_out_q, out, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t av_audio_play_opus(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || !s_in_q) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_spk_mute || s_codec == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    av_audio_frame_t frame = {.data = malloc(len), .len = len};
    if (!frame.data) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(frame.data, data, len);
    /* Prefer latest talkback: drop oldest if the decoder fell behind. */
    for (int tries = 0; tries < 8; tries++) {
        if (xQueueSend(s_in_q, &frame, 0) == pdTRUE) {
            s_talk_last_us = esp_timer_get_time();
            return ESP_OK;
        }
        av_audio_frame_t old = {0};
        if (xQueueReceive(s_in_q, &old, 0) == pdTRUE) {
            free(old.data);
        } else {
            break;
        }
    }
    free(frame.data);
    /* Still behind — intentional drop, not a hard failure. */
    return ESP_ERR_NO_MEM;
}
