/**
 * @file evt_service_task.h
 * @brief P4 event aggregator — GPIO events → Matter (local) or legacy bridge.
 */

#ifndef EVT_SERVICE_TASK_H_
#define EVT_SERVICE_TASK_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#include <driver/gpio.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>

/** Publish doorbell/PIR/tamper snapshot (flags = which fields changed). */
typedef void (*evt_security_io_publisher_t)(uint8_t doorbell, uint8_t pir, uint8_t tamper, uint8_t flags);

/* Match legacy bridge_cmd_defs.h bit layout (ADR-016 bridge). */
#define EVT_SEC_FLAG_DOORBELL 0x01u
#define EVT_SEC_FLAG_PIR      0x02u
#define EVT_SEC_FLAG_TAMPER   0x04u

#define LED_PIN          GPIO_NUM_22 /*!< P4 GPIO22 — status LED (event aggregator) */
/** Software debounce for doorbell + tamper only (PIR uses TRIGGER_TIME_MS). */
#define DEBOUNCE_TIME_MS 30

#define EVT_SERVICE_TASK_STACK_SIZE 3072
#define EVT_SERVICE_TASK_PRIORITY   5
#define EVT_SERVICE_TASK_CORE_ID    0

typedef enum {
    EVT_SOURCE_PIR,
    EVT_SOURCE_DOORBELL,
    EVT_SOURCE_PANIC, /*!< Tamper open — starts local siren; CLEARED does not stop it */
    EVT_SOURCE_ALARM, /*!< BRIDGE_CMD_SET_SIREN — TRIGGERED starts, CLEARED stops */
    EVT_SOURCE_MAX,
} evt_source_t;

typedef enum {
    EVT_TYPE_TRIGGERED,
    EVT_TYPE_SUSTAINED,
    EVT_TYPE_CLEARED,
} evt_type_t;

typedef struct {
    evt_source_t source;
    evt_type_t type;
    uint32_t timestamp;
    int value;
} evt_service_event_t;

esp_err_t evt_service_init(void);
/** Prefer local Matter publisher (ADR-017). NULL falls back to Hosted bridge if enabled. */
void evt_service_set_security_publisher(evt_security_io_publisher_t cb);
/**
 * Matter Identify UX: blink status LED (GPIO22) while active; restore event
 * LED state on stop. HA "Identify device" uses this. Auto-stops after ~15 s
 * if STOP never arrives.
 */
void evt_service_identify(bool active);
/** Short blink burst (EFFECT); always auto-stops. */
void evt_service_identify_pulse(uint32_t duration_ms);
esp_err_t evt_service_post(evt_service_event_t *evt);
esp_err_t evt_service_post_from_isr(evt_service_event_t *evt, BaseType_t *woken);

#ifdef __cplusplus
}
#endif

#endif /* EVT_SERVICE_TASK_H_ */
