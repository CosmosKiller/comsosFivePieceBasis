/**
 * @file av_video.c
 * @brief OV5647 MIPI-CSI → ISP YUV420 (O_UYY_E_VYY) → H.264 HW → queue.
 *
 * Waveshare P4 rev < v3: encoder input must be ESP_H264_RAW_FMT_O_UYY_E_VYY.
 * V4L2 reports YUV420; ISP layout is already O_UYY_E_VYY — pass DQBUF as-is.
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <esp_cache.h>
#include <esp_check.h>
#include <esp_heap_caps.h>
#include <esp_log.h>

#include <esp_h264_alloc.h>
#include <esp_h264_enc_single.h>
#include <esp_h264_enc_single_hw.h>
#include <esp_h264_types.h>
#include <esp_video_device.h>
#include <esp_video_init.h>
#include <linux/videodev2.h>

#include <av_video.h>

static const char *TAG = "av_video";

#define OUT_Q 4
#define BUF_COUNT 3
#define USERPTR_ALIGN 64
#define USERPTR_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA)
#define SCCB_SDA GPIO_NUM_7
#define SCCB_SCL GPIO_NUM_8
#define SCCB_FREQ_HZ 100000

static bool s_running;
static QueueHandle_t s_q;
static TaskHandle_t s_task;
static esp_h264_enc_handle_t s_enc;
static volatile bool s_need_keyframe;

/* Cached SPS/PPS so late RTSP joiners / MSE don't see "non-existing PPS". */
#define PARAM_MAX 128
static uint8_t s_sps[PARAM_MAX];
static size_t s_sps_len;
static uint8_t s_pps[PARAM_MAX];
static size_t s_pps_len;

static void annexb_foreach(const uint8_t *buf, size_t len,
                           void (*fn)(uint8_t type, const uint8_t *nal, size_t nlen, void *ctx),
                           void *ctx)
{
    const uint8_t *p = buf;
    const uint8_t *end = buf + len;
    const uint8_t *nal = NULL;
    while (p + 3 < end) {
        int sc = 0;
        if (p[0] == 0 && p[1] == 0 && p[2] == 1) {
            sc = 3;
        } else if (p + 4 <= end && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
            sc = 4;
        }
        if (sc) {
            if (nal != NULL && nal < p) {
                uint8_t type = nal[0] & 0x1f;
                fn(type, nal, (size_t)(p - nal), ctx);
            }
            p += sc;
            nal = p;
            continue;
        }
        p++;
    }
    if (nal != NULL && nal < end) {
        fn(nal[0] & 0x1f, nal, (size_t)(end - nal), ctx);
    }
}

static void cache_param_cb(uint8_t type, const uint8_t *nal, size_t nlen, void *ctx)
{
    (void)ctx;
    if (nlen == 0 || nlen > PARAM_MAX) {
        return;
    }
    if (type == 7) { /* SPS */
        memcpy(s_sps, nal, nlen);
        s_sps_len = nlen;
    } else if (type == 8) { /* PPS */
        memcpy(s_pps, nal, nlen);
        s_pps_len = nlen;
    }
}

typedef struct {
    bool has_sps;
} has_sps_t;

static void has_sps_cb(uint8_t type, const uint8_t *nal, size_t nlen, void *ctx)
{
    (void)nal;
    (void)nlen;
    if (type == 7) {
        ((has_sps_t *)ctx)->has_sps = true;
    }
}

static uint8_t *prepend_params(const uint8_t *au, size_t au_len, size_t *out_len)
{
    static const uint8_t sc[4] = {0, 0, 0, 1};
    size_t need = 4 + s_sps_len + 4 + s_pps_len + au_len;
    uint8_t *out = malloc(need);
    if (!out) {
        return NULL;
    }
    size_t off = 0;
    memcpy(out + off, sc, 4);
    off += 4;
    memcpy(out + off, s_sps, s_sps_len);
    off += s_sps_len;
    memcpy(out + off, sc, 4);
    off += 4;
    memcpy(out + off, s_pps, s_pps_len);
    off += s_pps_len;
    memcpy(out + off, au, au_len);
    off += au_len;
    *out_len = off;
    return out;
}

static bool s_esp_video_done;
static i2c_master_bus_handle_t s_i2c;
static int s_cap_fd = -1;
static uint8_t *s_cap_buf[BUF_COUNT];
static size_t s_cap_len[BUF_COUNT];
static struct v4l2_buffer s_v4l2_buf[BUF_COUNT];
static bool s_buf_ready;
static bool s_streaming;
static uint16_t s_width = AV_VIDEO_WIDTH;
static uint16_t s_height = AV_VIDEO_HEIGHT;

static esp_err_t shared_i2c_ensure(void)
{
    if (s_i2c) {
        return ESP_OK;
    }
    if (i2c_master_get_bus_handle(I2C_NUM_0, &s_i2c) == ESP_OK && s_i2c) {
        return ESP_OK;
    }
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = SCCB_SDA,
        .scl_io_num = SCCB_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_i2c);
    if (err == ESP_ERR_INVALID_STATE) {
        err = i2c_master_get_bus_handle(I2C_NUM_0, &s_i2c);
    }
    return err;
}

static esp_err_t cam_register_once(void)
{
    if (s_esp_video_done) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(shared_i2c_ensure(), TAG, "i2c");

    /* Own the bus ourselves so ES8311 can attach later; never init_sccb=true. */
    esp_video_init_csi_config_t csi = {
        .sccb_config =
            {
                .init_sccb = false,
                .i2c_handle = s_i2c,
                .freq = SCCB_FREQ_HZ,
            },
        .reset_pin = (gpio_num_t)-1,
        .pwdn_pin = (gpio_num_t)-1,
    };
    esp_video_init_config_t cam_cfg = {
        .csi = &csi,
    };

    /* ISP registers even on sensor-detect failure — never call twice. */
    s_esp_video_done = true;
    esp_err_t err = esp_video_init(&cam_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_video_init: %s", esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

static esp_err_t cam_open_and_buffers(void)
{
    if (s_cap_fd >= 0 && s_buf_ready) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(cam_register_once(), TAG, "register");

    if (s_cap_fd < 0) {
        s_cap_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDWR);
        if (s_cap_fd < 0) {
            ESP_LOGE(TAG, "open %s errno=%d", ESP_VIDEO_MIPI_CSI_DEVICE_NAME, errno);
            return ESP_FAIL;
        }
    }

    struct v4l2_format fmt = {0};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = AV_VIDEO_WIDTH;
    fmt.fmt.pix.height = AV_VIDEO_HEIGHT;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
    if (ioctl(s_cap_fd, VIDIOC_S_FMT, &fmt) != 0) {
        ESP_LOGE(TAG, "VIDIOC_S_FMT %dx%d errno=%d", AV_VIDEO_WIDTH, AV_VIDEO_HEIGHT, errno);
        return ESP_FAIL;
    }
    s_width = (uint16_t)fmt.fmt.pix.width;
    s_height = (uint16_t)fmt.fmt.pix.height;
    ESP_LOGI(TAG, "capture %ux%u YUV420 (O_UYY_E_VYY layout)", s_width, s_height);

    if (!s_buf_ready) {
        struct v4l2_requestbuffers req = {0};
        req.count = BUF_COUNT;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_USERPTR;
        if (ioctl(s_cap_fd, VIDIOC_REQBUFS, &req) < 0) {
            ESP_LOGE(TAG, "VIDIOC_REQBUFS errno=%d", errno);
            return ESP_FAIL;
        }

        for (int i = 0; i < BUF_COUNT; i++) {
            struct v4l2_buffer buf = {0};
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = V4L2_MEMORY_USERPTR;
            buf.index = i;
            if (ioctl(s_cap_fd, VIDIOC_QUERYBUF, &buf) < 0) {
                ESP_LOGE(TAG, "VIDIOC_QUERYBUF %d errno=%d", i, errno);
                return ESP_FAIL;
            }
            s_cap_len[i] = buf.length;
            s_cap_buf[i] = heap_caps_aligned_alloc(USERPTR_ALIGN, buf.length, USERPTR_CAPS);
            if (!s_cap_buf[i]) {
                ESP_LOGE(TAG, "USERPTR alloc %d size=%u failed", i, (unsigned)buf.length);
                return ESP_ERR_NO_MEM;
            }
            buf.m.userptr = (unsigned long)s_cap_buf[i];
            s_v4l2_buf[i] = buf;
        }
        s_buf_ready = true;
    }
    return ESP_OK;
}

static esp_err_t cam_stream_on(void)
{
    if (s_streaming) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(cam_open_and_buffers(), TAG, "open");

    for (int i = 0; i < BUF_COUNT; i++) {
        struct v4l2_buffer buf = s_v4l2_buf[i];
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_USERPTR;
        buf.m.userptr = (unsigned long)s_cap_buf[i];
        buf.length = s_cap_len[i];
        if (ioctl(s_cap_fd, VIDIOC_QBUF, &buf) < 0) {
            ESP_LOGE(TAG, "VIDIOC_QBUF %d errno=%d", i, errno);
            return ESP_FAIL;
        }
        s_v4l2_buf[i] = buf;
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_cap_fd, VIDIOC_STREAMON, &type) < 0) {
        ESP_LOGE(TAG, "VIDIOC_STREAMON errno=%d", errno);
        return ESP_FAIL;
    }
    s_streaming = true;
    ESP_LOGI(TAG, "CSI streaming");
    return ESP_OK;
}

static void cam_stream_off(void)
{
    if (!s_streaming || s_cap_fd < 0) {
        return;
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    (void)ioctl(s_cap_fd, VIDIOC_STREAMOFF, &type);
    s_streaming = false;
}

static esp_err_t dqbuf(uint8_t **out_ptr, size_t *out_len, int *out_index)
{
    struct v4l2_buffer buf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_USERPTR,
    };
    if (ioctl(s_cap_fd, VIDIOC_DQBUF, &buf) != 0) {
        return ESP_FAIL;
    }
    if (buf.index >= BUF_COUNT) {
        return ESP_FAIL;
    }
    *out_ptr = s_cap_buf[buf.index];
    *out_len = buf.bytesused ? buf.bytesused : s_cap_len[buf.index];
    *out_index = (int)buf.index;
    s_v4l2_buf[buf.index] = buf;
    esp_cache_msync(*out_ptr, *out_len, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    return ESP_OK;
}

static void qbuf(int index)
{
    if (index < 0 || index >= BUF_COUNT) {
        return;
    }
    struct v4l2_buffer buf = s_v4l2_buf[index];
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_USERPTR;
    buf.m.userptr = (unsigned long)s_cap_buf[index];
    buf.length = s_cap_len[index];
    (void)ioctl(s_cap_fd, VIDIOC_QBUF, &buf);
    s_v4l2_buf[index] = buf;
}

static void encode_task(void *arg)
{
    (void)arg;

    if (cam_stream_on() != ESP_OK) {
        ESP_LOGE(TAG, "camera stream failed — no live video");
        while (s_running) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        vTaskDelete(NULL);
        return;
    }

    esp_h264_enc_cfg_hw_t enc_cfg = {
        .pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY,
        .gop = 5, /* ~3 Hz IDR so WebRTC gets a picture quickly after PLAY */
        .fps = AV_VIDEO_FPS,
        .res =
            {
                .width = s_width,
                .height = s_height,
            },
        .rc =
            {
                .bitrate = AV_VIDEO_BITRATE_KBPS * 1000,
                .qp_min = 28,
                .qp_max = 51,
            },
    };

    if (esp_h264_enc_hw_new(&enc_cfg, &s_enc) != ESP_H264_ERR_OK ||
        esp_h264_enc_open(s_enc) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "h264 hw enc open failed");
        cam_stream_off();
        while (s_running) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "h264 ready %ux%u @%dfps %dkbps (live CSI)", s_width, s_height, AV_VIDEO_FPS,
             AV_VIDEO_BITRATE_KBPS);

    uint32_t nal_need = (uint32_t)AV_VIDEO_BITRATE_KBPS * 1000u / 4u;
    if (nal_need < 64u * 1024u) {
        nal_need = 64u * 1024u;
    }
    uint32_t out_cap = 0;
    uint8_t *nal = esp_h264_aligned_calloc(16, 1, nal_need, &out_cap, ESP_H264_MEM_SPIRAM);
    if (!nal) {
        nal = esp_h264_aligned_calloc(16, 1, nal_need, &out_cap, ESP_H264_MEM_INTERNAL_DMA);
    }
    if (!nal) {
        ESP_LOGE(TAG, "nal buffer alloc failed");
        esp_h264_enc_close(s_enc);
        esp_h264_enc_del(s_enc);
        s_enc = NULL;
        cam_stream_off();
        vTaskDelete(NULL);
        return;
    }

    /* Discard a few frames while AE settles. */
    for (int i = 0; i < 3 && s_running; i++) {
        uint8_t *p = NULL;
        size_t n = 0;
        int idx = -1;
        if (dqbuf(&p, &n, &idx) == ESP_OK) {
            qbuf(idx);
        }
    }

    while (s_running) {
        uint8_t *yuv = NULL;
        size_t yuv_len = 0;
        int idx = -1;
        if (dqbuf(&yuv, &yuv_len, &idx) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        esp_h264_enc_in_frame_t in = {
            .raw_data =
                {
                    .buffer = yuv,
                    .len = yuv_len,
                },
        };
        esp_h264_enc_out_frame_t out = {
            .raw_data =
                {
                    .buffer = nal,
                    .len = out_cap,
                },
        };

        esp_h264_err_t herr = esp_h264_enc_process(s_enc, &in, &out);
        qbuf(idx);

        if (herr != ESP_H264_ERR_OK || out.length == 0) {
            continue;
        }
        esp_cache_msync(nal, (out.length + 63u) & ~63u, ESP_CACHE_MSYNC_FLAG_DIR_M2C);

        annexb_foreach(nal, out.length, cache_param_cb, NULL);

        bool key = (out.frame_type == ESP_H264_FRAME_TYPE_IDR);
        if (s_need_keyframe && !key) {
            continue;
        }

        av_video_frame_t frame = {.data = NULL, .len = 0, .keyframe = key};
        has_sps_t hs = {0};
        annexb_foreach(nal, out.length, has_sps_cb, &hs);
        if (key && s_sps_len && s_pps_len && !hs.has_sps) {
            frame.data = prepend_params(nal, out.length, &frame.len);
        } else {
            frame.data = malloc(out.length);
            if (frame.data) {
                memcpy(frame.data, nal, out.length);
                frame.len = out.length;
            }
        }
        if (frame.data) {
            if (xQueueSend(s_q, &frame, 0) != pdTRUE) {
                free(frame.data);
            } else if (key) {
                s_need_keyframe = false;
            }
        }
    }

    esp_h264_enc_close(s_enc);
    esp_h264_enc_del(s_enc);
    s_enc = NULL;
    esp_h264_free(nal);
    cam_stream_off();
    vTaskDelete(NULL);
}

esp_err_t av_video_init(void)
{
    if (s_q) {
        return ESP_OK;
    }
    s_q = xQueueCreate(OUT_Q, sizeof(av_video_frame_t));
    if (!s_q) {
        return ESP_ERR_NO_MEM;
    }
    /* Register CSI + shared I2C before audio touches the bus. */
    return cam_open_and_buffers();
}

esp_err_t av_video_start(void)
{
    if (s_running) {
        return ESP_OK;
    }
    esp_err_t err = cam_open_and_buffers();
    if (err != ESP_OK) {
        return err;
    }
    s_running = true;
    if (xTaskCreatePinnedToCore(encode_task, "av_h264", 16384, NULL, 5, &s_task, 1) != pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void av_video_stop(void)
{
    s_running = false;
    vTaskDelay(pdMS_TO_TICKS(150));
    av_video_frame_t f;
    while (s_q && xQueueReceive(s_q, &f, 0) == pdTRUE) {
        free(f.data);
    }
    s_task = NULL;
    s_sps_len = 0;
    s_pps_len = 0;
}

void av_video_request_keyframe(void)
{
    s_need_keyframe = true;
    /* Drain stale P-frames so PLAY starts on IDR+SPS/PPS. */
    av_video_frame_t f;
    while (s_q && xQueueReceive(s_q, &f, 0) == pdTRUE) {
        free(f.data);
    }
}

esp_err_t av_video_get_h264(av_video_frame_t *out, uint32_t timeout_ms)
{
    if (!out || !s_q) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueReceive(s_q, out, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_need_keyframe && !out->keyframe) {
        free(out->data);
        out->data = NULL;
        out->len = 0;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
