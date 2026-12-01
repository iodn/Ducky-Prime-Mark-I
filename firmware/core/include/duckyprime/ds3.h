/*
 * DuckyPrime — DuckyScript 3.0 compiled-payload VM (MK2 inject.bin).
 *
 * Clean-room interpreter for the 16-bit big-endian word stream emitted by
 * Payload Studio. The VM owns language/control/variable semantics; HID,
 * timing, LEDs, button, lock, storage and attack-mode effects are injected
 * through dp_ds3_ops_t so the core remains host-testable.
 */
#ifndef DUCKYPRIME_DS3_H
#define DUCKYPRIME_DS3_H

#include <stdbool.h>
#include <stdint.h>

#include "duckyprime/identity.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DP_DS3_MAX_VARS 1024u
#define DP_DS3_MAX_CALL_DEPTH 32u

/* Upper bound for the DuckyPrime-defined interpretation of
 * $_PAYLOAD_PARSE_SPEED. The official compiler reserves the variable
 * (0x429A / stream word 0x9A42) but neither Hak5 documentation nor the
 * compiler source defines its unit or effect. DuckyPrime therefore applies
 * a bounded, opt-in throttle: a non-zero value adds min(value, this cap)
 * milliseconds before each parsed instruction. Zero keeps the previous
 * behavior exactly. This is not claimed to match the MK2 firmware. */
#define DP_DS3_PARSE_SPEED_CAP_MS 20u

/* ATTACKMODE identity strings are emitted as a run of constant-pool
 * variable indices. Repeated characters reuse one pool entry, so a 12-digit
 * serial is 12 operands but may have only 10 distinct pool values. Older USB
 * stacks commonly cap serials at 16. Capacities are shared with the USB
 * descriptor layer in identity.h. */
#define DP_DS3_MANUFACTURER_MAX DP_IDENTITY_MANUFACTURER_MAX
#define DP_DS3_PRODUCT_MAX DP_IDENTITY_PRODUCT_MAX
#define DP_DS3_SERIAL_MAX DP_IDENTITY_SERIAL_MAX

/* Payload Studio's per-mode default identities. The VM stores VID/PID in the
 * same endian-swapped representation as literal VID_/PID_ pool values; the
 * host-order source values and default strings live in identity.h. */
#define DP_DS3_MODE_DEFAULT_VID DP_IDENTITY_BSWAP16(DP_USB_VID_DEFAULT)
#define DP_DS3_MODE_DEFAULT_PID_HID \
    DP_IDENTITY_BSWAP16(DP_USB_PID_DEFAULT_HID)
#define DP_DS3_MODE_DEFAULT_PID_STORAGE \
    DP_IDENTITY_BSWAP16(DP_USB_PID_DEFAULT_STORAGE)
#define DP_DS3_MODE_DEFAULT_PID_COMBO \
    DP_IDENTITY_BSWAP16(DP_USB_PID_DEFAULT_COMBO)
#define DP_DS3_MODE_DEFAULT_MANUFACTURER DP_IDENTITY_MANUFACTURER_DEFAULT
#define DP_DS3_MODE_DEFAULT_PRODUCT DP_IDENTITY_PRODUCT_DEFAULT
#define DP_DS3_MODE_DEFAULT_SERIAL DP_IDENTITY_SERIAL_DEFAULT

/* Catch a mismatch between the host-order IDs and the swapped VM words. */
#if DP_DS3_MODE_DEFAULT_VID != 0xEB03u || \
    DP_DS3_MODE_DEFAULT_PID_HID != 0x0124u || \
    DP_DS3_MODE_DEFAULT_PID_STORAGE != 0x0324u || \
    DP_DS3_MODE_DEFAULT_PID_COMBO != 0x2224u
#error "DS3 default identity byte-swap mismatch"
#endif

/* Bitmask of the identity operands present on the last ATTACKMODE. */
#define DP_DS3_ATTACKMODE_VID 0x01u
#define DP_DS3_ATTACKMODE_PID 0x02u
#define DP_DS3_ATTACKMODE_MAN 0x04u
#define DP_DS3_ATTACKMODE_PROD 0x08u
#define DP_DS3_ATTACKMODE_SERIAL 0x10u

#define DP_DS3_LED_OFF 0u
#define DP_DS3_LED_GREEN 1u
#define DP_DS3_LED_RED 2u

/* Host lock LED bits (HID output report) and the usage codes that toggle
 * them. Shared by the VM reflection code and the application's restore /
 * wait handlers. */
#define DP_DS3_LOCK_NUM_MASK 0x01u
#define DP_DS3_LOCK_CAPS_MASK 0x02u
#define DP_DS3_LOCK_SCROLL_MASK 0x04u
#define DP_DS3_LOCK_CAPS_KEYCODE 0x39u
#define DP_DS3_LOCK_NUM_KEYCODE 0x53u
#define DP_DS3_LOCK_SCROLL_KEYCODE 0x47u

/* Index used by the wait-lock callback: Caps, Num, Scroll. */
#define DP_DS3_LOCK_COUNT 3u
#define DP_DS3_LOCK_INDEX_CAPS 0u
#define DP_DS3_LOCK_INDEX_NUM 1u
#define DP_DS3_LOCK_INDEX_SCROLL 2u

/* Wait-lock mode: wait until the lock is on, off, or changed. */
#define DP_DS3_LOCK_WAIT_ON 0u
#define DP_DS3_LOCK_WAIT_OFF 1u
#define DP_DS3_LOCK_WAIT_CHANGE 2u

/* Normalize a saved lock variable to the host's 0/1 lock state. The VM keeps
 * $_SAVED_* as 16-bit values and payloads may write any of them, so only zero
 * means "off"; a narrowing cast to uint8_t would turn e.g. 0x0100 into off. */
static inline uint8_t dp_ds3_lock_saved_on(uint16_t value)
{
    return value != 0u ? 1u : 0u;
}

/* Per-mode default PID used when ATTACKMODE omits one. Host-order PIDs are
 * byte-swapped by the same macros the compiler literals use. */
static inline uint16_t dp_ds3_mode_default_pid(uint16_t mode)
{
    if (mode == DP_ATTACKMODE_STORAGE) {
        return DP_DS3_MODE_DEFAULT_PID_STORAGE;
    }
    if (mode == DP_ATTACKMODE_COMBO) {
        return DP_DS3_MODE_DEFAULT_PID_COMBO;
    }
    return DP_DS3_MODE_DEFAULT_PID_HID;
}

/* Bit returned by dp_ds3_ops_t.poll. */
#define DP_DS3_POLL_BUTTON_PRESS 0x01u

/* Random-access payload source.
 *
 * A resident source sets data to the payload bytes and leaves read NULL. A
 * streamed source sets data NULL and provides read(), which must copy exactly
 * count bytes starting at byte offset into dst and return true. The callback
 * must return false for a short read, a file-size change or any I/O error.
 * The VM then sets io_error, stops at the next instruction boundary and
 * releases keys; it never substitutes zero bytes and continues. The VM only
 * calls read() with offset + count <= length. The callback context must
 * outlive the VM. */
typedef bool (*dp_ds3_source_read_fn)(void *ctx, uint16_t offset,
                                      uint8_t *dst, uint16_t count);

typedef struct {
    const uint8_t *data;            /* resident bytes, NULL when streamed */
    dp_ds3_source_read_fn read;     /* required when data == NULL */
    void *ctx;
    uint16_t length;                /* payload size in bytes (may be odd) */
} dp_ds3_source_t;

typedef struct {
    /* Completed key tap: HID modifier bits and HID keycode. */
    void (*key)(uint8_t modifier, uint8_t keycode);
    /* Millisecond delay. */
    void (*delay_ms)(uint32_t ms);
    /* Optional LED callback. */
    void (*led)(uint8_t led);

    /* ENABLE_SYSTEM_LEDS / DISABLE_SYSTEM_LEDS. Explicit LED_* commands
     * disable automatic patterns; re-enabling clears that override. */
    void (*system_leds)(uint8_t enabled);

    /* HOLD/RELEASE and RESET. */
    void (*key_hold)(uint8_t modifier, uint8_t keycode);
    void (*key_release)(uint8_t modifier, uint8_t keycode);
    void (*release_all)(void);

    /* Low-level KEY_DOWN/KEY_UP/MOD_DOWN/MOD_UP commands. May be NULL. */
    void (*key_down)(uint8_t keycode);
    void (*key_up)(uint8_t keycode);
    void (*modifier_down)(uint8_t modifier);
    void (*modifier_up)(uint8_t modifier);

    /* Optional live host keyboard-lock state (bit 0 NumLock, bit 1 CapsLock,
     * bit 2 ScrollLock). When set, the VM refreshes $_CAPSLOCK_ON and
     * friends before evaluating them. Required for a correct reflection
     * baseline: without it, the first changed report after enabling EXFIL is
     * compared against zero. */
    uint8_t (*lock_state)(void);

    /* Optional live latch for $_RECEIVED_HOST_LOCK_LED_REPLY: return nonzero
     * once any HID OUT lock-LED report has been received. */
    uint8_t (*led_reply)(void);

    /* Optional live $_STORAGE_ACTIVE value. */
    uint8_t (*storage_active)(void);

    /* Optional live $_HOST_CONFIGURATION_REQUEST_COUNT (configuration
     * descriptor and MS-OS 0xEE string requests). Writing the variable to 0
     * resets the platform counter, as the official OS_DETECTION extension
     * does before re-enumerating. */
    uint8_t (*config_requests)(void);
    void (*reset_config_requests)(void);

    /* Button / lock / storage / attack-mode effects. May be NULL. */
    void (*wait_button)(void);
    void (*wait_lock)(uint8_t lock, uint8_t mode);
    void (*wait_storage)(uint8_t activity);
    void (*storage_hide)(uint8_t hide);
    void (*exfil)(uint16_t value);
    void (*attackmode)(uint16_t mode);

    /* Polled before every instruction. Returns DP_DS3_POLL_* flags. The
     * application owns debounce and the $_BUTTON_TIMEOUT cooldown. */
    uint8_t (*poll)(void);

    /* Called when the button is pressed, the button is enabled, and the
     * payload has no BUTTON_DEF. The MK2 default is to stop injection and
     * enter arming mode (ATTACKMODE STORAGE); the VM stops afterwards. */
    void (*button_default)(void);

    /* Retoggle the host's Caps/Num/Scroll locks to the saved values. Called
     * by RESTORE_HOST_KEYBOARD_LOCK_STATE with the full 16-bit
     * $_SAVED_*_ON values (payload-writable); the handler treats non-zero as
     * "on", as dp_ds3_lock_saved_on() does. May be NULL. */
    void (*restore_locks)(uint16_t caps, uint16_t num, uint16_t scroll);

    /* Append one packed byte of keystroke-reflection loot. May be NULL. */
    void (*loot_byte)(uint8_t value);

    /* Called only on $_EXFIL_MODE_ENABLED transitions: before enabling (a
     * platform discards queued reports, then the VM takes the live baseline)
     * and after disabling (the partial byte is already flushed). May be
     * NULL. */
    void (*exfil_mode)(uint8_t enabled);
} dp_ds3_ops_t;

typedef struct {
    dp_ds3_source_t source;         /* resident buffer or streamed callback */
    uint16_t pc;                    /* byte offset into payload */
    uint16_t code_start;            /* byte offset after the constant pool */

    uint16_t vars[DP_DS3_MAX_VARS];
    uint16_t call_stack[DP_DS3_MAX_CALL_DEPTH];
    uint8_t call_depth;

    uint16_t os;                    /* $_OS numeric value */
    uint16_t jitter_enabled;        /* $_JITTER_ENABLED */
    uint16_t jitter_max;            /* $_JITTER_MAX */
    uint16_t host_config_requests;  /* $_HOST_CONFIGURATION_REQUEST_COUNT */
    uint16_t received_led_reply;    /* $_RECEIVED_HOST_LOCK_LED_REPLY */

    uint16_t button_enabled;
    uint16_t button_user_defined;
    uint16_t button_push_received;
    uint16_t button_timeout;
    uint16_t button_handler_pc;      /* first byte of the current BUTTON_DEF body */
    uint16_t button_handler_end;     /* first byte after its END_BUTTON */
    uint16_t button_return_pc;       /* interrupted pc while a handler runs */
    uint16_t button_return_end;
    uint8_t button_call_base;        /* call depth at handler entry */
    bool button_running;

    uint16_t led_show_storage_activity;
    /* Documented MK2 lock-LED bindings. The compiler does not reserve the
     * names; tools/payloadstudio_compile.js injects the DuckyPrime
     * extension tokens (0x42A5..0x42A7) before encoding. Default FALSE. */
    uint16_t led_show_caps;
    uint16_t led_show_num;
    uint16_t led_show_scroll;
    uint16_t system_leds_enabled;
    uint16_t storage_leds_enabled;
    uint16_t injecting_leds_enabled;
    uint16_t exfil_leds_enabled;

    uint16_t caps_lock_on;
    uint16_t num_lock_on;
    uint16_t scroll_lock_on;
    uint16_t saved_caps_lock_on;
    uint16_t saved_num_lock_on;
    uint16_t saved_scroll_lock_on;

    uint16_t exfil_mode_enabled;
    uint8_t reflection_locks;       /* last lock state seen in exfil mode */
    uint8_t reflection_bits;        /* MSB-first partial loot byte */
    uint8_t reflection_count;       /* bits in reflection_bits (0..7) */
    uint16_t storage_activity_timeout;
    /* $_PAYLOAD_PARSE_SPEED. Semantics are undocumented; see
     * DP_DS3_PARSE_SPEED_CAP_MS. */
    uint16_t payload_parse_speed;
    uint16_t current_vid;
    uint16_t current_pid;
    uint16_t current_attackmode;
    uint8_t attackmode_operands;    /* DP_DS3_ATTACKMODE_* bits */
    uint8_t attackmode_restore;     /* set while RESTORE_ATTACKMODE applies */
    uint16_t storage_active;

    char manufacturer[DP_DS3_MANUFACTURER_MAX + 1u];
    char product[DP_DS3_PRODUCT_MAX + 1u];
    char serial[DP_DS3_SERIAL_MAX + 1u];
    uint8_t manufacturer_len;
    uint8_t product_len;
    uint8_t serial_len;

    uint16_t saved_attackmode;
    uint16_t saved_vid;
    uint16_t saved_pid;
    char saved_manufacturer[DP_DS3_MANUFACTURER_MAX + 1u];
    char saved_product[DP_DS3_PRODUCT_MAX + 1u];
    char saved_serial[DP_DS3_SERIAL_MAX + 1u];
    uint8_t saved_manufacturer_len;
    uint8_t saved_product_len;
    uint8_t saved_serial_len;

    uint16_t random_min;
    uint16_t random_max;
    uint16_t random_seed;
    uint16_t last_random_value;

    uint32_t rand_state;
    uint8_t inject_mod_pending;
    bool valid;
    bool stopped;
    /* A source read failed (short read, I/O error or a changed file). The VM
     * stops and dp_ds3_run() releases keys instead of executing a truncated or
     * stale stream. Never cleared by the VM; re-init to run a new payload. */
    bool io_error;
    dp_ds3_ops_t ops;
} dp_ds3_t;

/* Initialize the VM, load the initial 0xE8E8 constant pool, and set defaults
 * for the compiler-defined internal variables. `length` is in bytes. This is
 * the resident-RAM entry point; it behaves exactly as before. */
bool dp_ds3_init(dp_ds3_t *vm, const uint8_t *payload, uint16_t length,
                 const dp_ds3_ops_t *ops, uint16_t os_value);

/* Initialize from an explicit source. The descriptor is copied, so `source`
 * need not outlive the call; a streamed source's callback context must. */
bool dp_ds3_init_source(dp_ds3_t *vm, const dp_ds3_source_t *source,
                        const dp_ds3_ops_t *ops, uint16_t os_value);

/* Parsed first ATTACKMODE, used to configure USB before enumeration. */
typedef struct {
    uint16_t mode;                       /* 0 OFF, 1 HID, 2 STORAGE, 3 COMBO */
    uint16_t vid;                        /* VM's endian-swapped representation */
    uint16_t pid;
    char manufacturer[DP_DS3_MANUFACTURER_MAX + 1u];
    char product[DP_DS3_PRODUCT_MAX + 1u];
    char serial[DP_DS3_SERIAL_MAX + 1u];
    uint8_t manufacturer_len;
    uint8_t product_len;
    uint8_t serial_len;
    bool has_identity;                   /* VID/PID or any string present */
} dp_ds3_first_attackmode_t;

/* If the first instruction after the constant pool is ATTACKMODE, parse its
 * mode and identity parameters. Used to configure USB before enumeration.
 * `scratch` is a caller-provided VM (about 2.6 KB) that is overwritten, so
 * the target does not need to place a full VM on the stack. `seed` is applied
 * before parsing so *_RANDOM identity draws match the runtime VM's draws when
 * the runtime uses the same seed. */
bool dp_ds3_peek_first_attackmode(dp_ds3_t *scratch, const uint8_t *payload,
                                  uint16_t length, uint32_t seed,
                                  dp_ds3_first_attackmode_t *out);

/* Streamed equivalent. A callback read failure during the pool scan or the
 * ATTACKMODE parse returns false with scratch->io_error set; a payload whose
 * first instruction is not ATTACKMODE returns false without io_error. */
bool dp_ds3_peek_first_attackmode_source(dp_ds3_t *scratch,
                                         const dp_ds3_source_t *source,
                                         uint32_t seed,
                                         dp_ds3_first_attackmode_t *out);

/* Backwards-compatible mode-only helper. */
bool dp_ds3_peek_attackmode(dp_ds3_t *scratch, const uint8_t *payload,
                            uint16_t length, uint32_t seed, uint16_t *mode);

/* Streamed mode-only helper. */
bool dp_ds3_peek_attackmode_source(dp_ds3_t *scratch,
                                   const dp_ds3_source_t *source,
                                   uint32_t seed, uint16_t *mode);

/* Request an orderly stop after the current instruction. Safe to call from an
 * ops callback, e.g. when a streamed payload asks for a mode that would hand
 * the card to the host. dp_ds3_run() releases keys before returning. */
void dp_ds3_stop(dp_ds3_t *vm);

/* Replace the deterministic default PRNG seed with a seed.bin-derived value.
 * seed == 0 keeps the built-in fallback. Call after dp_ds3_init(). */
void dp_ds3_set_seed(dp_ds3_t *vm, uint32_t seed);

/* Feed a changed HID OUT lock-LED state to the running VM. While
 * $_EXFIL_MODE_ENABLED is true, NumLock changes append bit 1, CapsLock
 * changes append bit 0 (MSB-first) and a ScrollLock change flushes the
 * partial byte as the end-of-stream marker. */
void dp_ds3_host_lock_report(dp_ds3_t *vm, uint8_t leds);

/* Re-baseline reflection_locks from the live lock_state callback without
 * emitting or flushing bits. Call after a USB re-enumeration while EXFIL is
 * enabled so host re-enumeration LED reports are not encoded as data. */
void dp_ds3_rebaseline_reflection(dp_ds3_t *vm);

/* Flush a partial reflection byte (zero-padded MSB-first) at payload end or
 * STOP. RESTART continues the stream and does not call this. */
void dp_ds3_flush_reflection(dp_ds3_t *vm);

/* Rewrite the initial E8E8 constant pool in `payload` from the VM's current
 * variable values, as RESTORE_PAYLOAD must persist the running values.
 * Returns false when the payload has no well-formed leading pool. */
bool dp_ds3_update_pool(const dp_ds3_t *vm, uint8_t *payload,
                        uint16_t length);

/* Execute until the payload ends or STOP_PAYLOAD is reached. */
bool dp_ds3_run(dp_ds3_t *vm);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_DS3_H */
