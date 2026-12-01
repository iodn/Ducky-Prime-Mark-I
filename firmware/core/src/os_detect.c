#include "duckyprime/os_detect.h"

#include <stddef.h>

/* Passive fingerprint bits. */
#define DP_FLAG_MS_OS_STRING (1u << 0)
#define DP_FLAG_MS_COMPAT (1u << 1)
#define DP_FLAG_APPLE_IDLE (1u << 2)
#define DP_FLAG_APPLE_PROTOCOL (1u << 3)
#define DP_FLAG_APPLE_LED (1u << 4)
#define DP_FLAG_CFG_LEN9 (1u << 5)
#define DP_FLAG_CFG_LEN255 (1u << 6)

/* USB constants used by the observer. Kept local so the core has no ASF
 * dependency and can be compiled by the host test suite. */
#define DP_USB_REQ_TYPE_MASK 0x60u
#define DP_USB_REQ_TYPE_STANDARD 0x00u
#define DP_USB_REQ_TYPE_CLASS 0x20u
#define DP_USB_REQ_DIR_IN 0x80u
#define DP_USB_REQ_GET_DESCRIPTOR 6u
#define DP_USB_REQ_SET_ADDRESS 5u
#define DP_USB_REQ_SET_CONFIGURATION 9u
#define DP_USB_DT_CONFIGURATION 2u
#define DP_USB_DT_STRING 3u
#define DP_USB_HID_SET_REPORT 0x09u
#define DP_USB_HID_SET_IDLE 0x0Au
#define DP_USB_HID_SET_PROTOCOL 0x0Bu

static bool dp_time_reached(uint32_t now, uint32_t deadline)
{
    /* Unsigned wrap-safe "now >= deadline". */
    return (int32_t)(now - deadline) >= 0;
}

static void dp_os_detect_clear(dp_os_detect_t *ctx)
{
    ctx->phase = DP_OS_PHASE_IDLE;
    ctx->value = DP_OS_UNKNOWN;
    ctx->flags = 0;
    ctx->long_string_mask = 0;
    ctx->lang254_count = 0;
    ctx->config_requests = 0;
    ctx->decision_config_requests = 0;
    ctx->led_reply = 0;
    ctx->ready = false;
    ctx->probed = false;
    ctx->done_notified = false;
    ctx->protocol_ms = 0;
    ctx->settle_deadline_ms = 0;
    ctx->probe_deadline_ms = 0;
    ctx->ready_deadline_ms = 0;
    ctx->ready_deadline_set = false;
}

static void dp_os_detect_notify(dp_os_detect_t *ctx)
{
    if (!ctx->done_notified) {
        ctx->done_notified = true;
        if (ctx->ops.on_done != NULL) {
            ctx->ops.on_done(ctx->value, ctx->user);
        }
    }
}

static dp_os_t dp_os_classify_passive(const dp_os_detect_t *ctx)
{
    if (ctx->flags & DP_FLAG_MS_OS_STRING) {
        return DP_OS_WINDOWS;
    }

    /* The WCID compatible-ID request is Windows-specific; it is stronger
     * than the generic string/config heuristics below. */
    if (ctx->flags & DP_FLAG_MS_COMPAT) {
        return DP_OS_WINDOWS;
    }

    if ((ctx->flags & (DP_FLAG_APPLE_IDLE | DP_FLAG_APPLE_PROTOCOL)) ==
        (DP_FLAG_APPLE_IDLE | DP_FLAG_APPLE_PROTOCOL)) {
        return (ctx->flags & DP_FLAG_APPLE_LED) ? DP_OS_IOS : DP_OS_MACOS;
    }

    if (ctx->lang254_count >= 2) {
        return DP_OS_ANDROID;
    }

    /* Provisional Linux rule. The phase machine treats LINUX as "confirm
     * with the active probe" so a cached Windows enumeration, where the 0xEE
     * request is absent, can still be corrected. */
    if ((ctx->long_string_mask &
         (uint8_t)(ctx->long_string_mask - 1u)) != 0u &&
        (ctx->flags & DP_FLAG_CFG_LEN9) != 0u &&
        (ctx->flags & DP_FLAG_CFG_LEN255) == 0u) {
        return DP_OS_LINUX;
    }

    return DP_OS_UNKNOWN;
}

void dp_os_detect_init(dp_os_detect_t *ctx,
                       const dp_os_detect_ops_t *ops,
                       void *user)
{
    if (ctx == NULL) {
        return;
    }

    if (ops != NULL) {
        ctx->ops = *ops;
    } else {
        ctx->ops.hid_key_down = NULL;
        ctx->ops.hid_key_up = NULL;
        ctx->ops.on_done = NULL;
    }
    ctx->user = user;
    ctx->suspended = false;
    dp_os_detect_clear(ctx);
}

void dp_os_detect_reset(dp_os_detect_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    dp_os_detect_clear(ctx);
}

void dp_os_detect_suspend(dp_os_detect_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    ctx->suspended = true;
}

void dp_os_detect_on_setup(dp_os_detect_t *ctx,
                           const dp_usb_setup_t *setup)
{
    uint8_t type;
    uint8_t request;
    uint16_t value;
    uint16_t index;
    uint16_t length;

    if (ctx == NULL || setup == NULL) {
        return;
    }
    if (ctx->suspended) {
        return;
    }
    if (ctx->phase == DP_OS_PHASE_DONE) {
        return;
    }

    type = setup->bm_request_type;
    request = setup->b_request;
    value = setup->w_value;
    index = setup->w_index;
    length = setup->w_length;

    /* A new enumeration begins with SET_ADDRESS. */
    if (type == 0x00u && request == DP_USB_REQ_SET_ADDRESS) {
        dp_os_detect_clear(ctx);
        return;
    }

    if (type == 0x00u && request == DP_USB_REQ_SET_CONFIGURATION) {
        if ((value & 0xFFu) != 0u) {
            if (ctx->phase == DP_OS_PHASE_IDLE) {
                ctx->phase = DP_OS_PHASE_SETTLE;
                ctx->settle_deadline_ms = setup->now_ms + DP_OS_SETTLE_MS;
                ctx->ready_deadline_ms = setup->now_ms + DP_OS_READY_TIMEOUT_MS;
                ctx->ready_deadline_set = true;
            }
        } else if (ctx->phase != DP_OS_PHASE_DONE) {
            dp_os_detect_clear(ctx);
        }
        return;
    }

    if ((type & DP_USB_REQ_TYPE_MASK) == DP_USB_REQ_TYPE_STANDARD &&
        (type & DP_USB_REQ_DIR_IN) != 0u &&
        request == DP_USB_REQ_GET_DESCRIPTOR) {
        uint8_t descriptor_type = (uint8_t)(value >> 8);
        uint8_t descriptor_index = (uint8_t)value;

        if (descriptor_type == DP_USB_DT_CONFIGURATION) {
            if (ctx->config_requests < 0xFFu) {
                ctx->config_requests++;
            }
            if (length == 9u) {
                ctx->flags |= DP_FLAG_CFG_LEN9;
            }
            if (length == 255u) {
                ctx->flags |= DP_FLAG_CFG_LEN255;
            }
        } else if (descriptor_type == DP_USB_DT_STRING) {
            if (descriptor_index == 0xEEu) {
                ctx->flags |= DP_FLAG_MS_OS_STRING;
                if (ctx->config_requests < 0xFFu) {
                    ctx->config_requests++;
                }
            }
            if (length == 255u && descriptor_index < 8u) {
                ctx->long_string_mask |=
                    (uint8_t)(1u << descriptor_index);
            }
            if (descriptor_index == 0u && length == 254u) {
                if (ctx->lang254_count < 2u) {
                    ctx->lang254_count++;
                }
            }
        }
        return;
    }

    /* Microsoft OS-compatible ID descriptor (WCID). */
    if (type == 0xC0u && value == 0u && index == 4u && length >= 16u) {
        ctx->flags |= DP_FLAG_MS_COMPAT;
    }

    /* HID class requests. */
    if ((type & DP_USB_REQ_TYPE_MASK) == DP_USB_REQ_TYPE_CLASS) {
        switch (request) {
        case DP_USB_HID_SET_IDLE:
            if ((value >> 8) != 0u) {
                ctx->flags |= DP_FLAG_APPLE_IDLE;
            }
            break;

        case DP_USB_HID_SET_PROTOCOL:
            if (value == 1u) {
                ctx->flags |= DP_FLAG_APPLE_PROTOCOL;
                ctx->protocol_ms = setup->now_ms;
            }
            break;

        case DP_USB_HID_SET_REPORT:
            if (value == 0x0200u && length == 1u &&
                index == DP_OS_HID_INTERFACE &&
                (ctx->flags & DP_FLAG_APPLE_PROTOCOL) != 0u &&
                (uint32_t)(setup->now_ms - ctx->protocol_ms) <=
                    DP_OS_APPLE_LED_GRACE_MS) {
                ctx->flags |= DP_FLAG_APPLE_LED;
            }
            break;

        default:
            break;
        }
    }
}

void dp_os_detect_on_led_report(dp_os_detect_t *ctx, uint8_t leds)
{
    (void)leds;

    if (ctx == NULL) {
        return;
    }
    if (ctx->suspended) {
        return;
    }
    ctx->led_reply = 1u;
    ctx->ready = true;
}

void dp_os_detect_tick(dp_os_detect_t *ctx, uint32_t now_ms)
{
    if (ctx == NULL) {
        return;
    }
    if (ctx->suspended) {
        return;
    }

    if (ctx->ready_deadline_set && !ctx->ready &&
        dp_time_reached(now_ms, ctx->ready_deadline_ms)) {
        ctx->ready = true;
    }

    switch (ctx->phase) {
    case DP_OS_PHASE_SETTLE:
        if (!dp_time_reached(now_ms, ctx->settle_deadline_ms)) {
            break;
        }
        ctx->decision_config_requests = ctx->config_requests;
        ctx->value = dp_os_classify_passive(ctx);
        if (ctx->value != DP_OS_UNKNOWN && ctx->value != DP_OS_LINUX) {
            ctx->probed = false;
            ctx->phase = DP_OS_PHASE_DONE;
            dp_os_detect_notify(ctx);
            break;
        }
        /* Confirm UNKNOWN/provisional-LINUX with the active probe. */
        ctx->led_reply = 0;
        ctx->phase = DP_OS_PHASE_PROBE_DOWN;
        ctx->probe_deadline_ms = now_ms + DP_OS_PROBE_KEY_MS;
        if (ctx->ops.hid_key_down != NULL) {
            ctx->ops.hid_key_down(DP_OS_CAPS_LOCK_KEYCODE);
        }
        break;

    case DP_OS_PHASE_PROBE_DOWN:
        if (!dp_time_reached(now_ms, ctx->probe_deadline_ms)) {
            break;
        }
        if (ctx->ops.hid_key_up != NULL) {
            ctx->ops.hid_key_up(DP_OS_CAPS_LOCK_KEYCODE);
        }
        ctx->phase = DP_OS_PHASE_PROBE_WAIT;
        ctx->probe_deadline_ms = now_ms + DP_OS_PROBE_REPLY_MS;
        break;

    case DP_OS_PHASE_PROBE_WAIT:
        if (!dp_time_reached(now_ms, ctx->probe_deadline_ms)) {
            break;
        }
        ctx->decision_config_requests = ctx->config_requests;
        if (ctx->led_reply) {
            ctx->value = (ctx->config_requests > DP_OS_WINDOWS_CONFIG_REQS)
                             ? DP_OS_WINDOWS
                             : DP_OS_LINUX;
        } else {
            ctx->value = DP_OS_MACOS;
        }
        ctx->probed = true;
        ctx->phase = DP_OS_PHASE_RESTORE_DOWN;
        ctx->probe_deadline_ms = now_ms + DP_OS_PROBE_KEY_MS;
        if (ctx->ops.hid_key_down != NULL) {
            ctx->ops.hid_key_down(DP_OS_CAPS_LOCK_KEYCODE);
        }
        break;

    case DP_OS_PHASE_RESTORE_DOWN:
        if (!dp_time_reached(now_ms, ctx->probe_deadline_ms)) {
            break;
        }
        if (ctx->ops.hid_key_up != NULL) {
            ctx->ops.hid_key_up(DP_OS_CAPS_LOCK_KEYCODE);
        }
        ctx->phase = DP_OS_PHASE_DONE;
        dp_os_detect_notify(ctx);
        break;

    case DP_OS_PHASE_IDLE:
    case DP_OS_PHASE_DONE:
    default:
        break;
    }
}

bool dp_os_detect_done(const dp_os_detect_t *ctx)
{
    return ctx != NULL && ctx->phase == DP_OS_PHASE_DONE;
}

dp_os_t dp_os_detect_result(const dp_os_detect_t *ctx)
{
    return ctx != NULL ? ctx->value : DP_OS_UNKNOWN;
}

dp_os_source_t dp_os_detect_source(const dp_os_detect_t *ctx)
{
    if (ctx == NULL || !ctx->probed) {
        return DP_OS_SOURCE_PASSIVE;
    }
    return DP_OS_SOURCE_PROBE;
}

uint8_t dp_os_detect_config_requests(const dp_os_detect_t *ctx)
{
    return ctx != NULL ? ctx->config_requests : 0u;
}

uint8_t dp_os_detect_decision_config_requests(const dp_os_detect_t *ctx)
{
    return ctx != NULL ? ctx->decision_config_requests : 0u;
}

uint8_t dp_os_detect_received_led_reply(const dp_os_detect_t *ctx)
{
    return ctx != NULL ? ctx->led_reply : 0u;
}

bool dp_os_detect_host_ready(const dp_os_detect_t *ctx)
{
    return ctx != NULL && ctx->ready;
}
