/**
 * @file rtsp_stream_task.c
 * @brief Minimal plain-TCP RTSP server: MJPEG (PT 26) + L16 mono audio, stream-gate aware.
 */

#include <errno.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cam_task.h>
#include <pdm_mic_task.h>
#include <rtsp_stream_task.h>

#define TAG "rtsp_stream"

#define RTSP_RECV_BUF     1536
#define RTP_JPEG_MTU      1400
#define RTP_AUDIO_SAMPLES 320 /* 20 ms @ 16 kHz */
#define VIDEO_INTERVAL_MS 100 /* ~10 FPS soft cap */
#define VIDEO_PT          26
#define AUDIO_PT          96 /* dynamic PT; matches ESPHome RTSP L16 SDP */
#define VIDEO_HZ          90000
#define JPEG_TYPE         1   /* 4:2:0 */
#define JPEG_Q            255 /* Q-tables present in JPEG bitstream */

/* HVGA 480x320 → 8-pixel units for RFC 2435 */
#define JPEG_WIDTH_BLOCKS  60
#define JPEG_HEIGHT_BLOCKS 40

static volatile bool s_gate_on;
static volatile bool s_playing;
static volatile int s_client_fd = -1;
static SemaphoreHandle_t s_client_mu;
static TaskHandle_t s_listen_task;
static TaskHandle_t s_media_task;
static uint16_t s_rtp_seq_v;
static uint16_t s_rtp_seq_a;
static uint32_t s_rtp_ssrc_v = 0xC0506001;
static uint32_t s_rtp_ssrc_a = 0xC0506002;

static void close_client_locked(void)
{
    s_playing = false;
    if (s_client_fd >= 0) {
        shutdown(s_client_fd, SHUT_RDWR);
        close(s_client_fd);
        s_client_fd = -1;
    }
}

static void kick_client(void)
{
    if (!s_client_mu) {
        return;
    }
    xSemaphoreTake(s_client_mu, portMAX_DELAY);
    close_client_locked();
    xSemaphoreGive(s_client_mu);
}

static int send_all(int fd, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off < len) {
        int n = send(fd, p + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int send_rtsp_ok(int fd, int cseq, const char *extra_headers, const char *body)
{
    char hdr[512];
    size_t body_len = body ? strlen(body) : 0;
    int n = snprintf(hdr, sizeof(hdr),
                     "RTSP/1.0 200 OK\r\n"
                     "CSeq: %d\r\n"
                     "%s"
                     "Content-Length: %u\r\n"
                     "\r\n",
                     cseq, extra_headers ? extra_headers : "", (unsigned)body_len);
    if (n <= 0 || n >= (int)sizeof(hdr)) {
        return -1;
    }
    if (send_all(fd, hdr, (size_t)n) != 0) {
        return -1;
    }
    if (body_len && send_all(fd, body, body_len) != 0) {
        return -1;
    }
    return 0;
}

static int parse_cseq(const char *req)
{
    const char *p = strstr(req, "CSeq:");
    if (!p) {
        p = strstr(req, "Cseq:");
    }
    if (!p) {
        return 1;
    }
    return atoi(p + 5);
}

static int send_interleaved_rtp(int fd, uint8_t channel, const uint8_t *rtp, size_t rtp_len)
{
    uint8_t hdr[4];
    hdr[0] = '$';
    hdr[1] = channel;
    hdr[2] = (uint8_t)((rtp_len >> 8) & 0xff);
    hdr[3] = (uint8_t)(rtp_len & 0xff);
    if (send_all(fd, hdr, 4) != 0) {
        return -1;
    }
    return send_all(fd, rtp, rtp_len);
}

static void write_rtp_header(uint8_t *out, bool marker, uint8_t pt, uint16_t seq, uint32_t ts, uint32_t ssrc)
{
    out[0] = 0x80;
    out[1] = (uint8_t)((marker ? 0x80 : 0x00) | (pt & 0x7f));
    out[2] = (uint8_t)((seq >> 8) & 0xff);
    out[3] = (uint8_t)(seq & 0xff);
    out[4] = (uint8_t)((ts >> 24) & 0xff);
    out[5] = (uint8_t)((ts >> 16) & 0xff);
    out[6] = (uint8_t)((ts >> 8) & 0xff);
    out[7] = (uint8_t)(ts & 0xff);
    out[8] = (uint8_t)((ssrc >> 24) & 0xff);
    out[9] = (uint8_t)((ssrc >> 16) & 0xff);
    out[10] = (uint8_t)((ssrc >> 8) & 0xff);
    out[11] = (uint8_t)(ssrc & 0xff);
}

static int send_jpeg_frame(int fd, const uint8_t *jpg, size_t jpg_len, uint32_t ts)
{
    size_t offset = 0;
    while (offset < jpg_len) {
        size_t chunk = jpg_len - offset;
        if (chunk > RTP_JPEG_MTU) {
            chunk = RTP_JPEG_MTU;
        }
        bool last = (offset + chunk) >= jpg_len;
        uint8_t pkt[12 + 8 + RTP_JPEG_MTU];
        write_rtp_header(pkt, last, VIDEO_PT, s_rtp_seq_v++, ts, s_rtp_ssrc_v);
        /* RFC 2435 JPEG header */
        pkt[12] = 0; /* type-specific */
        pkt[13] = (uint8_t)((offset >> 16) & 0xff);
        pkt[14] = (uint8_t)((offset >> 8) & 0xff);
        pkt[15] = (uint8_t)(offset & 0xff);
        pkt[16] = JPEG_TYPE;
        pkt[17] = JPEG_Q;
        pkt[18] = JPEG_WIDTH_BLOCKS;
        pkt[19] = JPEG_HEIGHT_BLOCKS;
        memcpy(pkt + 20, jpg + offset, chunk);
        if (send_interleaved_rtp(fd, 0, pkt, 20 + chunk) != 0) {
            return -1;
        }
        offset += chunk;
    }
    return 0;
}

static int send_audio_frame(int fd, const int16_t *pcm, size_t samples, uint32_t ts)
{
    /* L16 is network big-endian. */
    uint8_t pkt[12 + RTP_AUDIO_SAMPLES * 2];
    write_rtp_header(pkt, false, AUDIO_PT, s_rtp_seq_a++, ts, s_rtp_ssrc_a);
    for (size_t i = 0; i < samples; i++) {
        uint16_t be = (uint16_t)pcm[i];
        pkt[12 + 2 * i] = (uint8_t)((be >> 8) & 0xff);
        pkt[12 + 2 * i + 1] = (uint8_t)(be & 0xff);
    }
    return send_interleaved_rtp(fd, 2, pkt, 12 + samples * 2);
}

static void handle_rtsp_request(int fd, char *req)
{
    int cseq = parse_cseq(req);

    if (strncmp(req, "OPTIONS", 7) == 0) {
        send_rtsp_ok(fd, cseq, "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN\r\n", NULL);
        return;
    }

    if (strncmp(req, "DESCRIBE", 8) == 0) {
        if (!s_gate_on) {
            char hdr[128];
            snprintf(hdr, sizeof(hdr),
                     "RTSP/1.0 404 Not Found\r\nCSeq: %d\r\nContent-Length: 0\r\n\r\n", cseq);
            send_all(fd, hdr, strlen(hdr));
            return;
        }
        /* Match ESPHome-style controls so go2rtc/VLC SETUP paths stay simple. */
        static const char *sdp =
            "v=0\r\n"
            "o=- 0 0 IN IP4 0.0.0.0\r\n"
            "s=CosmosSKU6\r\n"
            "t=0 0\r\n"
            "m=video 0 RTP/AVP 26\r\n"
            "a=rtpmap:26 JPEG/90000\r\n"
            "a=control:trackID=0\r\n"
            "m=audio 0 RTP/AVP 96\r\n"
            "a=rtpmap:96 L16/16000/1\r\n"
            "a=control:trackID=1\r\n";
        send_rtsp_ok(fd, cseq,
                     "Content-Type: application/sdp\r\n"
                     "Content-Base: rtsp://0.0.0.0:554/\r\n",
                     sdp);
        return;
    }

    if (strncmp(req, "SETUP", 5) == 0) {
        const char *track2 = strstr(req, "trackID=1");
        const char *track1_legacy = strstr(req, "track2");
        int rtp_ch = (track2 || track1_legacy) ? 2 : 0;
        int rtcp_ch = rtp_ch + 1;
        char extra[192];
        snprintf(extra, sizeof(extra),
                 "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d\r\n"
                 "Session: 1\r\n",
                 rtp_ch, rtcp_ch);
        send_rtsp_ok(fd, cseq, extra, NULL);
        return;
    }

    if (strncmp(req, "PLAY", 4) == 0) {
        send_rtsp_ok(fd, cseq, "Session: 1\r\nRange: npt=0.000-\r\n", NULL);
        s_playing = true;
        return;
    }

    if (strncmp(req, "TEARDOWN", 8) == 0) {
        send_rtsp_ok(fd, cseq, "Session: 1\r\n", NULL);
        kick_client();
        return;
    }

    char hdr[128];
    snprintf(hdr, sizeof(hdr), "RTSP/1.0 501 Not Implemented\r\nCSeq: %d\r\nContent-Length: 0\r\n\r\n", cseq);
    send_all(fd, hdr, strlen(hdr));
}

static void media_task(void *arg)
{
    (void)arg;
    int16_t pcm[RTP_AUDIO_SAMPLES];
    uint32_t audio_ts = 0;
    int64_t next_video_us = 0;

    while (true) {
        int fd = -1;
        xSemaphoreTake(s_client_mu, portMAX_DELAY);
        fd = s_client_fd;
        xSemaphoreGive(s_client_mu);

        if (fd < 0 || !s_playing || !s_gate_on) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        /* Audio: ~20 ms packets when samples are available. */
        size_t bytes = pdm_mic_task_read(pcm, RTP_AUDIO_SAMPLES, 5);
        size_t samples = bytes / sizeof(int16_t);
        if (samples >= RTP_AUDIO_SAMPLES / 2) {
            if (samples > RTP_AUDIO_SAMPLES) {
                samples = RTP_AUDIO_SAMPLES;
            }
            if (send_audio_frame(fd, pcm, samples, audio_ts) != 0) {
                kick_client();
                continue;
            }
            audio_ts += (uint32_t)samples;
        }

        int64_t now = esp_timer_get_time();
        if (now >= next_video_us) {
            next_video_us = now + (int64_t)VIDEO_INTERVAL_MS * 1000;
            uint8_t *jpg = NULL;
            size_t jpg_len = 0;
            if (cam_task_copy_jpeg(&jpg, &jpg_len) == ESP_OK && jpg) {
                uint32_t vts = (uint32_t)((now * VIDEO_HZ) / 1000000ULL);
                if (send_jpeg_frame(fd, jpg, jpg_len, vts) != 0) {
                    free(jpg);
                    kick_client();
                    continue;
                }
                free(jpg);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

static void client_session(int fd)
{
    char buf[RTSP_RECV_BUF];
    size_t used = 0;

    while (true) {
        if (!s_gate_on) {
            break;
        }
        int n = recv(fd, buf + used, sizeof(buf) - used - 1, 0);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        buf[used] = 0;

        /* Skip interleaved binary from client (RTCP). */
        while (used >= 4 && buf[0] == '$') {
            size_t pkt = ((size_t)(uint8_t)buf[2] << 8) | (uint8_t)buf[3];
            size_t total = 4 + pkt;
            if (used < total) {
                break;
            }
            memmove(buf, buf + total, used - total);
            used -= total;
            buf[used] = 0;
        }

        char *end = strstr(buf, "\r\n\r\n");
        if (!end) {
            if (used >= sizeof(buf) - 1) {
                used = 0;
            }
            continue;
        }
        size_t req_len = (size_t)(end - buf) + 4;
        char save = buf[req_len];
        buf[req_len] = 0;
        handle_rtsp_request(fd, buf);
        buf[req_len] = save;
        memmove(buf, buf + req_len, used - req_len);
        used -= req_len;
        buf[used] = 0;
    }
}

static void listen_task(void *arg)
{
    (void)arg;
    int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (listen_fd < 0) {
        ESP_LOGE(TAG, "socket failed");
        vTaskDelete(NULL);
        return;
    }

    int yes = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(RTSP_STREAM_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind :%d failed: errno=%d", RTSP_STREAM_PORT, errno);
        close(listen_fd);
        vTaskDelete(NULL);
        return;
    }
    if (listen(listen_fd, 1) != 0) {
        ESP_LOGE(TAG, "listen failed");
        close(listen_fd);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "RTSP A/V ready at rtsp://<device-ip>:%d/ (MJPEG+L16, gate-controlled, no TLS)",
             RTSP_STREAM_PORT);

    while (true) {
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0) {
            continue;
        }

        if (!s_gate_on) {
            static const char *deny = "RTSP/1.0 404 Not Found\r\nCSeq: 1\r\nContent-Length: 0\r\n\r\n";
            send_all(fd, deny, strlen(deny));
            close(fd);
            continue;
        }

        xSemaphoreTake(s_client_mu, portMAX_DELAY);
        close_client_locked();
        s_client_fd = fd;
        xSemaphoreGive(s_client_mu);

        ESP_LOGI(TAG, "client connected");
        client_session(fd);
        kick_client();
        ESP_LOGI(TAG, "client disconnected");
    }
}

esp_err_t rtsp_stream_task_start(void)
{
    if (s_listen_task) {
        return ESP_OK;
    }
    s_client_mu = xSemaphoreCreateMutex();
    if (!s_client_mu) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCoreWithCaps(media_task, "rtsp_media", 8192, NULL, 5, &s_media_task, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCoreWithCaps(listen_task, "rtsp_listen", 6144, NULL, 4, &s_listen_task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void rtsp_stream_task_set_enabled(bool enable)
{
    ESP_LOGI(TAG, "Stream %s", enable ? "enabled" : "disabled");
    s_gate_on = enable;
    pdm_mic_task_set_enabled(enable);
    if (!enable) {
        kick_client();
    }
}
