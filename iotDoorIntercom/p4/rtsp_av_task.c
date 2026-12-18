/**
 * @file rtsp_av_task.c
 * @brief Lab RTSP server: H.264 + Opus out, Opus talkback in (no KVS).
 *
 * go2rtc opens several TCP sockets (DESCRIBE probe + ffmpeg PLAY). Only one
 * client may own capture — concurrent open steals the queue and yields black
 * video. Capture is taken on video SETUP only; a busy camera answers 453.
 */

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <fcntl.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <av_audio.h>
#include <av_video.h>
#include <rtsp_av_task.h>

static const char *TAG = "rtsp_av";

#define RTP_MAX 1400
/* Must stay well under rtsp_cli task stack (stack-guard fault at 8K+8K). */
#define RX_CAP 2048
#define RTSP_CLI_STACK 16384

static SemaphoreHandle_t s_av_lock;
static volatile int s_client_tasks = 0;
#define RTSP_MAX_CLIENTS 8

/*
 * go2rtc direction rules (pkg/rtsp): no direction attr / recvonly = producer
 * track (we send). sendonly = ONVIF backchannel (client sends) — NEVER put
 * sendonly on video/mic or go2rtc drops them ("codecs not matched").
 * trackID=3 (Opus talkback, sendonly) is always advertised; go2rtc opens it in
 * a separate RTSP session when the browser enables microphone. Opus rtpmap is
 * 48000/2; PCM capture stays 16 kHz mono.
 * Do not take the capture lock on SETUP — go2rtc probes with extra sockets.
 */
static const char *SDP =
    "v=0\r\n"
    "o=- 0 0 IN IP4 0.0.0.0\r\n"
    "s=Cosmos SKU5\r\n"
    "t=0 0\r\n"
    "a=control:*\r\n"
    "m=video 0 RTP/AVP 96\r\n"
    "a=recvonly\r\n"
    "a=rtpmap:96 H264/90000\r\n"
    "a=fmtp:96 packetization-mode=1;profile-level-id=42e01f\r\n"
    "a=control:trackID=1\r\n"
    "m=audio 0 RTP/AVP 97\r\n"
    "a=recvonly\r\n"
    "a=rtpmap:97 opus/48000/2\r\n"
    "a=fmtp:97 minptime=10;useinbandfec=1;stereo=0;sprop-stereo=0;maxplaybackrate=16000\r\n"
    "a=control:trackID=2\r\n"
    "m=audio 0 RTP/AVP 98\r\n"
    "a=sendonly\r\n"
    "a=rtpmap:98 opus/48000/2\r\n"
    "a=fmtp:98 minptime=10;useinbandfec=1;stereo=0;sprop-stereo=0\r\n"
    "a=control:trackID=3\r\n";

/** Parse "interleaved=N-M" from a SETUP request; returns N or def. */
static int rtsp_interleaved(const char *req, int def)
{
    const char *p = strstr(req, "interleaved=");
    return p ? atoi(p + 12) : def;
}

/**
 * @return 0 ok, -1 hard socket error, -2 send congested (drop video, keep session).
 * Cap wait so a fat IDR cannot block RTSP reads → go2rtc i/o timeout.
 */
static int send_all(int fd, const uint8_t *data, size_t len)
{
    size_t off = 0;
    const int64_t deadline_us = esp_timer_get_time() + 100000LL; /* 100 ms absolute */
    while (off < len) {
        int n = send(fd, data + off, len - off, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (esp_timer_get_time() > deadline_us) {
                    return -2;
                }
                vTaskDelay(pdMS_TO_TICKS(1));
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
        if (esp_timer_get_time() > deadline_us && off < len) {
            return -2;
        }
    }
    return 0;
}

static int send_fatal(int rc)
{
    return rc == -1;
}

static int send_text(int fd, const char *text)
{
    return send_all(fd, (const uint8_t *)text, strlen(text));
}

static int rtsp_cseq(const char *req)
{
    const char *p = strstr(req, "CSeq:");
    return p ? atoi(p + 5) : 0;
}

/* go2rtc resolves relative a=control against Content-Base; 0.0.0.0 breaks SETUP. */
static void rtsp_content_base(int fd, const char *req, char *host, size_t host_len)
{
    const char *p = strstr(req, "Host:");
    if (p == NULL) {
        p = strstr(req, "host:");
    }
    if (p != NULL) {
        p += 5;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        size_t i = 0;
        while (*p && *p != '\r' && *p != '\n' && i + 1 < host_len) {
            host[i++] = *p++;
        }
        host[i] = 0;
        if (i > 0) {
            return;
        }
    }
    struct sockaddr_in local = {0};
    socklen_t slen = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &slen) == 0) {
        char ip[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &local.sin_addr, ip, sizeof(ip)) != NULL &&
            strcmp(ip, "0.0.0.0") != 0) {
            snprintf(host, host_len, "%s:%d", ip, RTSP_AV_PORT);
            return;
        }
    }
    snprintf(host, host_len, "127.0.0.1:%d", RTSP_AV_PORT);
}

static int reply_ok(int fd, int cseq, const char *extra, const char *body)
{
    char hdr[512];
    int blen = body ? (int)strlen(body) : 0;
    int n = snprintf(hdr, sizeof(hdr),
                     "RTSP/1.0 200 OK\r\nCSeq: %d\r\n%sContent-Length: %d\r\n\r\n", cseq,
                     extra ? extra : "", blen);
    if (n < 0 || n >= (int)sizeof(hdr)) {
        return -1;
    }
    if (send_text(fd, hdr) != 0) {
        return -1;
    }
    if (blen > 0 && send_text(fd, body) != 0) {
        return -1;
    }
    return 0;
}

static void rtp_header(uint8_t *h, uint8_t pt, uint16_t seq, uint32_t ts, int marker)
{
    h[0] = 0x80;
    h[1] = (uint8_t)((marker ? 0x80 : 0) | (pt & 0x7f));
    h[2] = (uint8_t)(seq >> 8);
    h[3] = (uint8_t)seq;
    h[4] = (uint8_t)(ts >> 24);
    h[5] = (uint8_t)(ts >> 16);
    h[6] = (uint8_t)(ts >> 8);
    h[7] = (uint8_t)ts;
    h[8] = 0x43;
    h[9] = 0x05;
    h[10] = 0x11;
    h[11] = pt;
}

static int send_rtp(int fd, uint8_t channel, uint8_t pt, uint16_t *seq, uint32_t ts, int marker,
                    const uint8_t *payload, size_t plen)
{
    uint8_t pkt[4 + 12 + RTP_MAX];
    if (plen > RTP_MAX) {
        return -1;
    }
    pkt[0] = '$';
    pkt[1] = channel;
    uint16_t total = (uint16_t)(12 + plen);
    pkt[2] = (uint8_t)(total >> 8);
    pkt[3] = (uint8_t)total;
    rtp_header(pkt + 4, pt, *seq, ts, marker);
    memcpy(pkt + 16, payload, plen);
    int rc = send_all(fd, pkt, 4 + total);
    if (rc == 0) {
        (*seq)++;
    }
    return rc;
}

typedef int (*rtsp_audio_pump_fn)(void *ctx);

static int send_h264(int fd, uint16_t *seq, uint32_t ts, const uint8_t *nal, size_t nlen, int marker,
                     rtsp_audio_pump_fn pump, void *pump_ctx)
{
    if (nlen == 0) {
        return 0;
    }
    if (nlen <= RTP_MAX) {
        return send_rtp(fd, 0, 96, seq, ts, marker, nal, nlen);
    }
    uint8_t nal_hdr = nal[0];
    const uint8_t *src = nal + 1;
    size_t left = nlen - 1;
    int first = 1;
    int fu_n = 0;
    while (left > 0) {
        size_t chunk = left > (RTP_MAX - 2) ? (RTP_MAX - 2) : left;
        int end = (chunk == left);
        uint8_t fu[RTP_MAX];
        fu[0] = (uint8_t)((nal_hdr & 0x60) | 28);
        fu[1] = (uint8_t)((first ? 0x80 : 0) | (end ? 0x40 : 0) | (nal_hdr & 0x1f));
        memcpy(fu + 2, src, chunk);
        int rc = send_rtp(fd, 0, 96, seq, ts, end && marker, fu, chunk + 2);
        if (rc != 0) {
            return rc;
        }
        src += chunk;
        left -= chunk;
        first = 0;
        fu_n++;
        /* Large IDR FU trains starve Opus + IDLE WDT — pump and yield. */
        if (pump && (fu_n % 2) == 0) {
            rc = pump(pump_ctx);
            if (send_fatal(rc)) {
                return rc;
            }
        }
        vTaskDelay(1); /* every FU chunk — keep IDLE WDT fed under 800×800 IDRs */
    }
    return 0;
}

static int send_access_unit(int fd, uint16_t *seq, uint32_t ts, const uint8_t *buf, size_t len,
                            rtsp_audio_pump_fn pump, void *pump_ctx)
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
            if (nal != NULL) {
                size_t nlen = (size_t)(p - nal);
                int rc = send_h264(fd, seq, ts, nal, nlen, 0, pump, pump_ctx);
                if (rc != 0) {
                    return rc;
                }
                if (pump) {
                    rc = pump(pump_ctx);
                    if (send_fatal(rc)) {
                        return rc;
                    }
                }
            }
            p += sc;
            nal = p;
            continue;
        }
        p++;
    }
    if (nal != NULL && nal < end) {
        return send_h264(fd, seq, ts, nal, (size_t)(end - nal), 1, pump, pump_ctx);
    }
    /* No Annex-B start codes: treat as a single length-prefixed NAL only if
     * the first byte looks like a real VCL/param NAL (types 1–12). Otherwise
     * drop — sending raw garbage shows up as fake IDR (e.g. 0xa5 → type 5). */
    if (len > 0) {
        uint8_t t = buf[0] & 0x1f;
        if (t >= 1 && t <= 12) {
            return send_h264(fd, seq, ts, buf, len, 1, pump, pump_ctx);
        }
    }
    return 0;
}

typedef struct {
    int video_up;
    int audio_up;
} av_t;

typedef struct {
    int fd;
    av_t *av;
    int want_audio;
    uint16_t *aseq;
    uint32_t *ats;
} audio_pump_t;

/** Drain queued Opus with stable 48 kHz RTP timestamps (20 ms → +960). */
static int pump_opus(void *ctx)
{
    audio_pump_t *p = (audio_pump_t *)ctx;
    if (!p || !p->want_audio || !p->av || !p->av->audio_up) {
        return 0;
    }
    for (int n = 0; n < 6; n++) {
        av_audio_frame_t af = {0};
        if (av_audio_get_opus(&af, 0) != ESP_OK || !af.data || !af.len) {
            break;
        }
        uint32_t ts = *p->ats;
        *p->ats += 960;
        int rc = send_rtp(p->fd, 2, 97, p->aseq, ts, 1, af.data, af.len);
        free(af.data);
        if (send_fatal(rc)) {
            return -1;
        }
        if (rc == -2) {
            break; /* congested: skip remaining audio this tick */
        }
    }
    return 0;
}

static uint32_t s_talk_pkts;

static void play_talkback(const uint8_t *pkt, size_t len)
{
    if (len < 12) {
        return;
    }
    int cc = pkt[0] & 0x0f;
    size_t hdr = 12u + (size_t)cc * 4u;
    if (pkt[0] & 0x10) {
        if (len < hdr + 4) {
            return;
        }
        uint16_t ext_words = (uint16_t)((pkt[hdr + 2] << 8) | pkt[hdr + 3]);
        hdr += 4u + (size_t)ext_words * 4u;
    }
    if (len <= hdr) {
        return;
    }
    esp_err_t err = av_audio_play_opus(pkt + hdr, len - hdr);
    s_talk_pkts++;
    /* NO_MEM = queue full after drop-oldest (load shed). Don't cry TIMEOUT. */
    if (err == ESP_OK) {
        if ((s_talk_pkts % 200) == 1) {
            ESP_LOGI(TAG, "talkback rtp #%u payload=%u", (unsigned)s_talk_pkts,
                     (unsigned)(len - hdr));
        }
    } else if (err == ESP_ERR_NO_MEM) {
        if ((s_talk_pkts % 200) == 1) {
            ESP_LOGD(TAG, "talkback drop under load #%u", (unsigned)s_talk_pkts);
        }
    } else if ((s_talk_pkts % 50) == 1) {
        ESP_LOGW(TAG, "talkback rtp #%u play=%s", (unsigned)s_talk_pkts, esp_err_to_name(err));
    }
}

static esp_err_t av_open(av_t *av)
{
    memset(av, 0, sizeof(*av));
    esp_err_t err = av_video_init();
    if (err != ESP_OK) {
        return err;
    }
    err = av_video_start();
    if (err != ESP_OK) {
        return err;
    }
    av->video_up = 1;

    if (av_audio_acquire() != ESP_OK) {
        ESP_LOGW(TAG, "audio acquire failed");
    } else {
        av->audio_up = 1;
    }
    return ESP_OK;
}

static void av_close(av_t *av)
{
    if (av->audio_up) {
        av_audio_release();
        av->audio_up = 0;
    }
    if (av->video_up) {
        av_video_stop();
        av->video_up = 0;
    }
}

static void client_task(void *arg)
{
    int fd = (int)(intptr_t)arg;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    int sndbuf = 64 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    uint8_t rx[RX_CAP];
    size_t rx_len = 0;
    uint32_t video_drops = 0;
    int playing = 0;
    int want_video = 0;
    int want_audio = 0;
    int want_talk = 0;
    int talk_ch = 4;
    int talk_acquired = 0;
    int lock_held = 0;
    int media_up = 0; /* 0 none, 1 open, 2 pending after PLAY */
    av_t av = {0};
    uint16_t vseq = 0;
    uint16_t aseq = 0;
    uint32_t ats = 0; /* Opus RTP clock @ 48 kHz, +960 per 20 ms frame */
    int64_t t0_us = 0;
    /* Short idle for DESCRIBE/SETUP probes so go2rtc cannot exhaust client slots. */
    int64_t idle_deadline_us = esp_timer_get_time() + 5000000LL;
    int done = 0;

    while (!done) {
        /* Drain socket first so GET_PARAMETER / talkback keep up during video. */
        for (int drain = 0; drain < 8 && !done; drain++) {
            uint8_t tmp[512];
            int n = recv(fd, tmp, sizeof(tmp), 0);
            if (n <= 0) {
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                    done = 1;
                }
                break;
            }
            idle_deadline_us = esp_timer_get_time() + (playing ? 45000000LL : 5000000LL);
            if (rx_len + (size_t)n > sizeof(rx)) {
                rx_len = 0;
            }
            memcpy(rx + rx_len, tmp, (size_t)n);
            rx_len += (size_t)n;

            while (rx_len > 0 && !done) {
                if (rx[0] == '$') {
                    if (rx_len < 4) {
                        break;
                    }
                    uint16_t plen = (uint16_t)((rx[2] << 8) | rx[3]);
                    size_t need = 4u + (size_t)plen;
                    if (rx_len < need) {
                        break;
                    }
                    uint8_t ch = rx[1];
                    if (want_talk && ch == (uint8_t)talk_ch && plen >= 12) {
                        play_talkback(rx + 4, plen);
                    }
                    memmove(rx, rx + need, rx_len - need);
                    rx_len -= need;
                    continue;
                }

                rx[rx_len < sizeof(rx) ? rx_len : sizeof(rx) - 1] = 0;
                char *end = strstr((char *)rx, "\r\n\r\n");
                if (end == NULL) {
                    break;
                }
                size_t msg_len = (size_t)(end - (char *)rx) + 4;
                *end = 0;
                char *req = (char *)rx;
                int cseq = rtsp_cseq(req);
                ESP_LOGD(TAG, "RX %.12s cseq=%d", req, cseq);
                if (strncmp(req, "OPTIONS", 7) == 0) {
                    reply_ok(fd, cseq, "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN\r\n", NULL);
                } else if (strncmp(req, "DESCRIBE", 8) == 0) {
                    char host[64];
                    char extra[192];
                    rtsp_content_base(fd, req, host, sizeof(host));
                    snprintf(extra, sizeof(extra),
                             "Content-Type: application/sdp\r\nContent-Base: rtsp://%s/\r\n", host);
                    reply_ok(fd, cseq, extra, SDP);
                } else if (strncmp(req, "SETUP", 5) == 0) {
                    if (strstr(req, "RTP/AVP/TCP") == NULL && strstr(req, "interleaved=") == NULL) {
                        char unsup[128];
                        snprintf(unsup, sizeof(unsup),
                                 "RTSP/1.0 461 Unsupported transport\r\nCSeq: %d\r\n\r\n", cseq);
                        send_text(fd, unsup);
                    } else {
                        int track = strstr(req, "trackID=1") ? 1 : strstr(req, "trackID=3") ? 3 : 2;
                        int ch = rtsp_interleaved(req, track == 1 ? 0 : (track == 2 ? 2 : 4));
                        if (track == 1) {
                            want_video = 1;
                        } else if (track == 3) {
                            want_talk = 1;
                            talk_ch = ch;
                            ESP_LOGI(TAG, "talkback SETUP interleaved=%d", talk_ch);
                        } else {
                            want_audio = 1;
                        }
                        char transport[160];
                        snprintf(transport, sizeof(transport),
                                 "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d%s\r\n"
                                 "Session: cosmos1\r\n",
                                 ch, ch + 1, track == 3 ? ";mode=record" : ";mode=play");
                        reply_ok(fd, cseq, transport, NULL);
                    }
                } else if (strncmp(req, "PLAY", 4) == 0) {
                    if (!want_video && !want_audio && want_talk) {
                        if (!talk_acquired && av_audio_acquire() == ESP_OK) {
                            talk_acquired = 1;
                        }
                        playing = 1;
                        reply_ok(fd, cseq, "Session: cosmos1\r\n", NULL);
                        ESP_LOGI(TAG, "PLAY talkback-only ch=%d", talk_ch);
                    } else if (!want_video && !want_audio) {
                        char bad[128];
                        snprintf(bad, sizeof(bad),
                                 "RTSP/1.0 454 Session Not Found\r\nCSeq: %d\r\n\r\n", cseq);
                        send_text(fd, bad);
                    } else if (!lock_held && s_av_lock != NULL) {
                        if (xSemaphoreTake(s_av_lock, pdMS_TO_TICKS(3000)) != pdTRUE) {
                            char busy[128];
                            snprintf(busy, sizeof(busy),
                                     "RTSP/1.0 453 Not Enough Bandwidth\r\nCSeq: %d\r\n\r\n", cseq);
                            send_text(fd, busy);
                        } else {
                            lock_held = 1;
                            media_up = 2;
                            playing = 1;
                            reply_ok(fd, cseq, "Session: cosmos1\r\n", NULL);
                        }
                    } else {
                        playing = 1;
                        reply_ok(fd, cseq, "Session: cosmos1\r\n", NULL);
                    }
                } else if (strncmp(req, "GET_PARAMETER", 13) == 0 ||
                           strncmp(req, "SET_PARAMETER", 13) == 0) {
                    reply_ok(fd, cseq, "Session: cosmos1\r\n", NULL);
                } else if (strncmp(req, "TEARDOWN", 8) == 0) {
                    reply_ok(fd, cseq, NULL, NULL);
                    done = 1;
                } else {
                    char bad[96];
                    snprintf(bad, sizeof(bad), "RTSP/1.0 501 Not Implemented\r\nCSeq: %d\r\n\r\n",
                             cseq);
                    send_text(fd, bad);
                }
                memmove(rx, rx + msg_len, rx_len - msg_len);
                rx_len -= msg_len;
            }
        }

        if (done) {
            break;
        }

        if (media_up == 2) {
            if (av_open(&av) != ESP_OK) {
                ESP_LOGE(TAG, "media open failed");
                break;
            }
            media_up = 1;
            av_video_request_keyframe();
            ESP_LOGI(TAG, "media ready (after PLAY)");
        }
        if (playing && media_up == 1 && t0_us == 0) {
            t0_us = esp_timer_get_time();
            ESP_LOGI(TAG, "PLAY — sending H264%s", want_audio ? "+Opus" : "");
        }
        if (!playing && esp_timer_get_time() > idle_deadline_us) {
            ESP_LOGW(TAG, "idle DESCRIBE client — closing");
            break;
        }
        if (playing && media_up == 1) {
            int64_t elapsed_us = esp_timer_get_time() - t0_us;
            if (elapsed_us < 0) {
                elapsed_us = 0;
            }
            uint32_t vts = (uint32_t)((elapsed_us * 90000LL) / 1000000LL);
            audio_pump_t pump = {
                .fd = fd,
                .av = &av,
                .want_audio = want_audio,
                .aseq = &aseq,
                .ats = &ats,
            };
            if (send_fatal(pump_opus(&pump))) {
                break;
            }
            av_video_frame_t vf = {0};
            if (want_video && av_video_get_h264(&vf, 0) == ESP_OK && vf.data && vf.len) {
                int vrc = send_access_unit(fd, &vseq, vts, vf.data, vf.len, pump_opus, &pump);
                free(vf.data);
                if (send_fatal(vrc)) {
                    break;
                }
                if (vrc == -2) {
                    video_drops++;
                    av_video_request_keyframe(); /* next AU must be IDR+SPS/PPS */
                    if ((video_drops % 30) == 1) {
                        ESP_LOGW(TAG, "TCP congested — dropped video AU (#%u)",
                                 (unsigned)video_drops);
                    }
                }
            }
            if (send_fatal(pump_opus(&pump))) {
                break;
            }
        }
        /* Pace ~15 fps; always yield so Hosted/Matter keep running. */
        vTaskDelay(pdMS_TO_TICKS(playing && media_up == 1 ? 10 : 5));
    }

    ESP_LOGI(TAG, "client gone talk_pkts=%u video_drops=%u", (unsigned)s_talk_pkts,
             (unsigned)video_drops);
    if (media_up == 1) {
        av_close(&av);
    }
    if (talk_acquired) {
        av_audio_release();
        talk_acquired = 0;
    }
    if (lock_held && s_av_lock != NULL) {
        xSemaphoreGive(s_av_lock);
        lock_held = 0;
    }
    close(fd);
    if (s_client_tasks > 0) {
        s_client_tasks--;
    }
    vTaskDelete(NULL);
}

static void listen_task(void *arg)
{
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv < 0) {
        ESP_LOGE(TAG, "socket failed");
        vTaskDelete(NULL);
        return;
    }
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(RTSP_AV_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 4) != 0) {
        ESP_LOGE(TAG, "bind/listen :%d failed errno=%d", RTSP_AV_PORT, errno);
        close(srv);
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "RTSP ready rtsp://<ip>:%d/  (H264+Opus)", RTSP_AV_PORT);

    while (1) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (s_client_tasks >= RTSP_MAX_CLIENTS) {
            ESP_LOGW(TAG, "too many RTSP clients — dropping");
            close(fd);
            continue;
        }
        s_client_tasks++;
        /* Pin to CPU1 so fat H264 sends cannot starve IDLE0 (task_wdt). */
        if (xTaskCreatePinnedToCore(client_task, "rtsp_cli", RTSP_CLI_STACK,
                                    (void *)(intptr_t)fd, 3, NULL, 1) != pdPASS) {
            s_client_tasks--;
            close(fd);
            ESP_LOGE(TAG, "client task create failed");
        }
    }
}

esp_err_t rtsp_av_task_start(void)
{
    if (s_av_lock == NULL) {
        s_av_lock = xSemaphoreCreateMutex();
        if (s_av_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (xTaskCreatePinnedToCore(listen_task, "rtsp_listen", 4096, NULL, 5, NULL, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
