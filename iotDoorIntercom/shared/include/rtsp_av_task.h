#ifndef RTSP_AV_TASK_H
#define RTSP_AV_TASK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <esp_err.h>

/** Lab RTSP (TCP interleaved). Matter Live View / WebRTC is deferred. */
#define RTSP_AV_PORT 8554

/**
 * @brief Start the SKU5 lab RTSP server (call once after the netif exists).
 *
 * URL: rtsp://&lt;p4-ip&gt;:8554/
 * Keep 8554: ESP-Hosted C6 allowlist forwards it to the P4 (554 is not listed).
 * Outbound: H.264 (trackID=1) + Opus mic (trackID=2), both recvonly in SDP.
 * Inbound talkback: ONVIF backchannel trackID=3 (sendonly Opus) → ES8311.
 */
esp_err_t rtsp_av_task_start(void);

#ifdef __cplusplus
}
#endif

#endif /* RTSP_AV_TASK_H */
