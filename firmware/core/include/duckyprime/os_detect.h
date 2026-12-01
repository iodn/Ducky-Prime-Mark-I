/*
 * DuckyPrime — host OS detection core.
 *
 * The detector consumes normalized USB SETUP events, LED output reports and a
 * millisecond clock. It never touches hardware directly: the HID probe actions
 * and the completion callback are injected by the platform layer. That keeps
 * the whole state machine testable on the host.
 *
 * Signals (same family as TapDucky's Android USB fingerprint classifier):
 *   Windows : GET_DESCRIPTOR(STRING, 0xEE) / Microsoft WCID request
 *   Apple   : HID SET_IDLE with non-zero duration + SET_PROTOCOL(1)
 *             iOS additionally sends a 1-byte LED SET_REPORT within 250 ms
 *   Android : language string read with wLength 254, twice
 *   Linux   : 255-byte string reads, 9-byte configuration header read and no
 *             255-byte configuration read (provisional; confirmed by probe)
 *
 * If the passive pass is UNKNOWN or only the weaker Linux rule matched, the
 * detector runs the Hak5 OS_DETECTION-style active probe: toggle CapsLock,
 * wait for the host's LED output report, and split Windows/Linux with the
 * enumeration request count. No reply means macOS. CapsLock is restored.
 */
#ifndef DUCKYPRIME_OS_DETECT_H
#define DUCKYPRIME_OS_DETECT_H

#include <stdbool.h>
#include <stdint.h>

#include "duckyprime/os.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Tunables (override with -D or a platform config header) ------------ */
#ifndef DP_OS_SETTLE_MS
#define DP_OS_SETTLE_MS 1500u
#endif
#ifndef DP_OS_PROBE_KEY_MS
#define DP_OS_PROBE_KEY_MS 5u
#endif
#ifndef DP_OS_PROBE_REPLY_MS
#define DP_OS_PROBE_REPLY_MS 500u
#endif
#ifndef DP_OS_APPLE_LED_GRACE_MS
#define DP_OS_APPLE_LED_GRACE_MS 250u
#endif
#ifndef DP_OS_READY_TIMEOUT_MS
#define DP_OS_READY_TIMEOUT_MS 2500u
#endif
#ifndef DP_OS_WINDOWS_CONFIG_REQS
#define DP_OS_WINDOWS_CONFIG_REQS 2u
#endif
#ifndef DP_OS_HID_INTERFACE
#define DP_OS_HID_INTERFACE 0u
#endif

#define DP_OS_CAPS_LOCK_KEYCODE 0x39u

/* Normalized SETUP packet. All multi-byte fields are host order; the
 * platform converts the USB little-endian fields before calling the core. */
typedef struct {
    uint8_t bm_request_type;
    uint8_t b_request;
    uint16_t w_value;
    uint16_t w_index;
    uint16_t w_length;
    uint32_t now_ms;
} dp_usb_setup_t;

typedef struct {
    /* Send one HID keyboard report with this keycode held/released. Used
     * only for the CapsLock probe. May be NULL in tests. */
    void (*hid_key_down)(uint8_t keycode);
    void (*hid_key_up)(uint8_t keycode);
    /* Called exactly once when detection reaches a final result. */
    void (*on_done)(dp_os_t os, void *user);
} dp_os_detect_ops_t;

typedef enum {
    DP_OS_PHASE_IDLE = 0,
    DP_OS_PHASE_SETTLE,
    DP_OS_PHASE_PROBE_DOWN,
    DP_OS_PHASE_PROBE_WAIT,
    DP_OS_PHASE_RESTORE_DOWN,
    DP_OS_PHASE_DONE
} dp_os_detect_phase_t;

typedef enum {
    DP_OS_SOURCE_PASSIVE = 0,
    DP_OS_SOURCE_PROBE
} dp_os_source_t;

typedef struct {
    dp_os_detect_phase_t phase;
    dp_os_t value;

    uint8_t flags;
    uint8_t long_string_mask;
    uint8_t lang254_count;
    uint8_t config_requests;
    uint8_t decision_config_requests;
    uint8_t led_reply;

    bool ready;
    bool probed;
    bool done_notified;
    /* Set when a payload takes over the keyboard: stops all further passive
     * observation and active CapsLock probing. Reset only by init. */
    bool suspended;

    uint32_t protocol_ms;
    uint32_t settle_deadline_ms;
    uint32_t probe_deadline_ms;
    uint32_t ready_deadline_ms;
    bool ready_deadline_set;

    dp_os_detect_ops_t ops;
    void *user;
} dp_os_detect_t;

void dp_os_detect_init(dp_os_detect_t *ctx,
                       const dp_os_detect_ops_t *ops,
                       void *user);

/* Clear all observation and timing state. Keeps the injected ops/user and the
 * suspended flag. */
void dp_os_detect_reset(dp_os_detect_t *ctx);

/* Freeze the detector. Called when a payload starts so a payload that began
 * in OFF/STORAGE mode cannot be disturbed by a late active probe after it
 * switches to HID. The current result remains readable. */
void dp_os_detect_suspend(dp_os_detect_t *ctx);

/* Feed one SETUP packet. The platform calls this before UDC/UDI dispatch. */
void dp_os_detect_on_setup(dp_os_detect_t *ctx,
                           const dp_usb_setup_t *setup);

/* Feed a host keyboard LED output report (the one-byte CapsLock/NumLock/
 * ScrollLock report). Also marks the host as ready. */
void dp_os_detect_on_led_report(dp_os_detect_t *ctx, uint8_t leds);

/* Advance timers. Call once per millisecond (USB SOF in the firmware). */
void dp_os_detect_tick(dp_os_detect_t *ctx, uint32_t now_ms);

bool dp_os_detect_done(const dp_os_detect_t *ctx);
dp_os_t dp_os_detect_result(const dp_os_detect_t *ctx);
dp_os_source_t dp_os_detect_source(const dp_os_detect_t *ctx);
/* Live count of counted descriptor requests seen so far. */
uint8_t dp_os_detect_config_requests(const dp_os_detect_t *ctx);

/* Count sampled at the final classification: the passive SETTLE deadline for
 * a strong result, or the PROBE_WAIT deadline for a probe result. This is the
 * value the classifier actually used and what the report prints. */
uint8_t dp_os_detect_decision_config_requests(const dp_os_detect_t *ctx);

/* 1 if the host sent a keyboard LED output report during the active probe. */
uint8_t dp_os_detect_received_led_reply(const dp_os_detect_t *ctx);

bool dp_os_detect_host_ready(const dp_os_detect_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_OS_DETECT_H */
