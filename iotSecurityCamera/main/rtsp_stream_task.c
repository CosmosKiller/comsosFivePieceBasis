/**
 * @file rtsp_stream_task.c
 * @brief Minimal plain-TCP RTSP server: MJPEG (PT 26) + L16 mono audio.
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

#define RTSP_RECV_BUF       1536
#define RTP_JPEG_SCAN_CHUNK 1200 /* scan bytes per packet; headers stay under a typical MTU */
#define RTP_AUDIO_SAMPLES   320  /* 20 ms @ 16 kHz */
#define VIDEO_INTERVAL_MS   100  /* ~10 FPS soft cap */
#define VIDEO_PT            26
#define AUDIO_PT            96 /* dynamic PT; matches ESPHome RTSP L16 SDP */
#define VIDEO_HZ            90000
#define JPEG_Q              255 /* dynamic tables, sent in the first packet of each frame */
#define JPEG_QTABLE_MAX     128 /* luma + chroma, 8-bit coefficients */

typedef struct {
    const uint8_t *scan; /*!< Entropy-coded scan, excluding the EOI marker. */
    size_t scan_len;
    uint8_t qtables[JPEG_QTABLE_MAX];
    uint16_t qtable_len;
    uint8_t type; /*!< RFC 2435 type: 0 = 4:2:2, 1 = 4:2:0; bit 6 if restart markers. */
    uint8_t width_blocks;
    uint8_t height_blocks;
    uint16_t dri;
} jpeg_rtp_frame_t;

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

static bool jpeg_marker_stands_alone(uint8_t marker)
{
    return marker == 0x01 || (marker >= 0xd0 && marker <= 0xd9);
}

/**
 * @brief Split a baseline JPEG into the pieces an RFC 2435 packet carries.
 *
 * FFmpeg, and therefore go2rtc, rebuilds the JPEG headers itself. The RTP
 * payload must be quantization tables plus entropy-coded scan data, not the
 * camera's JPEG file.
 */
static bool jpeg_parse_rtp(const uint8_t *jpg, size_t jpg_len, jpeg_rtp_frame_t *out)
{
    if (!jpg || !out || jpg_len < 4 || jpg[0] != 0xff || jpg[1] != 0xd8) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    uint8_t table_seen = 0;
    bool have_sof = false;
    size_t i = 2;

    while (i + 1 < jpg_len) {
        if (jpg[i] != 0xff) {
            return false;
        }
        while (i < jpg_len && jpg[i] == 0xff) {
            i++;
        }
        if (i >= jpg_len) {
            return false;
        }
        uint8_t marker = jpg[i++];
        if (marker == 0xd9) {
            return false;
        }
        if (jpeg_marker_stands_alone(marker)) {
            continue;
        }
        if (i + 1 >= jpg_len) {
            return false;
        }
        size_t seglen = ((size_t)jpg[i] << 8) | jpg[i + 1];
        if (seglen < 2 || i + seglen > jpg_len) {
            return false;
        }
        const uint8_t *seg = jpg + i + 2;
        size_t seg_data = seglen - 2;

        if (marker == 0xdb) {
            size_t off = 0;
            while (off < seg_data) {
                uint8_t pq_tq = seg[off++];
                uint8_t precision = (uint8_t)(pq_tq >> 4);
                uint8_t table_id = (uint8_t)(pq_tq & 0x0f);
                if (precision != 0 || table_id > 1 || off + 64 > seg_data) {
                    return false;
                }
                memcpy(out->qtables + (size_t)table_id * 64, seg + off, 64);
                table_seen |= (uint8_t)(1u << table_id);
                off += 64;
            }
        } else if (marker == 0xc0) {
            if (seg_data < 6 || seg[0] != 8 || seg[5] != 3) {
                return false;
            }
            uint16_t height = (uint16_t)(((uint16_t)seg[1] << 8) | seg[2]);
            uint16_t width = (uint16_t)(((uint16_t)seg[3] << 8) | seg[4]);
            if (width == 0 || height == 0 || width > 2040 || height > 2040) {
                return false;
            }
            if (seg_data < 6u + 3u * 3u) {
                return false;
            }
            uint8_t y_samp = 0;
            int chroma = 0;
            for (int c = 0; c < 3; c++) {
                uint8_t samp = seg[7 + c * 3];
                if (samp == 0x11) {
                    chroma++;
                } else if (samp == 0x21 || samp == 0x22) {
                    if (y_samp != 0) {
                        return false;
                    }
                    y_samp = samp;
                } else {
                    return false;
                }
            }
            if (chroma != 2) {
                return false;
            }
            if (y_samp == 0x22) {
                out->type = 1; /* 4:2:0 */
            } else if (y_samp == 0x21) {
                out->type = 0; /* 4:2:2 */
            } else {
                return false;
            }
            out->width_blocks = (uint8_t)((width + 7) / 8);
            out->height_blocks = (uint8_t)((height + 7) / 8);
            have_sof = true;
        } else if (marker == 0xdd) {
            if (seg_data < 2) {
                return false;
            }
            out->dri = (uint16_t)(((uint16_t)seg[0] << 8) | seg[1]);
        } else if (marker == 0xda) {
            if (!have_sof || (table_seen & 0x1) == 0) {
                return false;
            }
            size_t scan = i + seglen;
            size_t end = scan;
            bool saw_eoi = false;
            while (end + 1 < jpg_len) {
                if (jpg[end] != 0xff) {
                    end++;
                    continue;
                }
                uint8_t next = jpg[end + 1];
                if (next == 0x00 || (next >= 0xd0 && next <= 0xd7)) {
                    end += 2;
                    continue;
                }
                if (next == 0xff) {
                    end++;
                    continue;
                }
                if (next == 0xd9) {
                    saw_eoi = true;
                    break;
                }
                return false;
            }
            if (!saw_eoi || end == scan) {
                return false;
            }
            out->scan = jpg + scan;
            out->scan_len = end - scan;
            out->qtable_len = (table_seen & 0x2) ? 128 : 64;
            if (out->dri != 0) {
                out->type |= 0x40;
            }
            return true;
        }

        i += seglen;
    }
    return false;
}

static int send_jpeg_frame(int fd, const uint8_t *jpg, size_t jpg_len, uint32_t ts)
{
    jpeg_rtp_frame_t frame;
    if (!jpeg_parse_rtp(jpg, jpg_len, &frame)) {
        ESP_LOGW(TAG, "dropping JPEG that is not RFC 2435 baseline (%u bytes)", (unsigned)jpg_len);
        return 0;
    }

    static bool s_logged_jpeg;
    if (!s_logged_jpeg) {
        ESP_LOGI(TAG, "RFC 2435 JPEG %ux%u type %u qtables %u scan %u",
                 (unsigned)frame.width_blocks * 8, (unsigned)frame.height_blocks * 8,
                 (unsigned)(frame.type & 0x3f), (unsigned)frame.qtable_len, (unsigned)frame.scan_len);
        s_logged_jpeg = true;
    }

    size_t offset = 0;
    while (offset < frame.scan_len) {
        size_t chunk = frame.scan_len - offset;
        if (chunk > RTP_JPEG_SCAN_CHUNK) {
            chunk = RTP_JPEG_SCAN_CHUNK;
        }
        bool first = offset == 0;
        bool last = (offset + chunk) >= frame.scan_len;
        bool restart = (frame.type & 0x40) != 0;
        uint8_t pkt[12 + 8 + 4 + 4 + JPEG_QTABLE_MAX + RTP_JPEG_SCAN_CHUNK];

        write_rtp_header(pkt, last, VIDEO_PT, s_rtp_seq_v++, ts, s_rtp_ssrc_v);
        pkt[12] = 0; /* type-specific */
        pkt[13] = (uint8_t)((offset >> 16) & 0xff);
        pkt[14] = (uint8_t)((offset >> 8) & 0xff);
        pkt[15] = (uint8_t)(offset & 0xff);
        pkt[16] = frame.type;
        pkt[17] = JPEG_Q;
        pkt[18] = frame.width_blocks;
        pkt[19] = frame.height_blocks;

        size_t n = 20;
        if (restart) {
            /* F=L=1 and count 0x3FFF: packets are not aligned to restart intervals. */
            pkt[n++] = (uint8_t)(frame.dri >> 8);
            pkt[n++] = (uint8_t)(frame.dri & 0xff);
            pkt[n++] = 0xff;
            pkt[n++] = 0xff;
        }
        if (first) {
            pkt[n++] = 0; /* MBZ */
            pkt[n++] = 0; /* 8-bit coefficients */
            pkt[n++] = (uint8_t)(frame.qtable_len >> 8);
            pkt[n++] = (uint8_t)(frame.qtable_len & 0xff);
            memcpy(pkt + n, frame.qtables, frame.qtable_len);
            n += frame.qtable_len;
        }
        memcpy(pkt + n, frame.scan + offset, chunk);
        n += chunk;
        if (send_interleaved_rtp(fd, 0, pkt, n) != 0) {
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

        if (fd < 0 || !s_playing) {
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

    ESP_LOGI(TAG, "RTSP A/V ready at rtsp://<device-ip>:%d/ (MJPEG+L16, always on, no TLS)",
             RTSP_STREAM_PORT);

    while (true) {
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0) {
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
    pdm_mic_task_set_enabled(true);
    return ESP_OK;
}
