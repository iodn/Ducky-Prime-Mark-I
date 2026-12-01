#include "app.h"

#include <stddef.h>
#include <string.h>

#include "duckyprime/compile_assert.h"
#include "duckyprime/ds3.h"
#include "duckyprime/os.h"
#include "duckyprime/os_detect.h"
#include "duckyprime/payload.h"
#include "duckyprime/platform_board.h"
#include "duckyprime/platform_storage.h"
#include "duckyprime/platform_usb.h"
#include "duckyprime/report.h"
#include "duckyprime/storage_policy.h"

#define APP_PAYLOAD_MAX 16384u
#define APP_LOOT_MAX 2048u
#define APP_SEED_MAX 512u
/* Random-access window for a DS3 payload streamed from the card. It lives in
 * the same static RAM as the resident payload buffer (see s_payload_ram), so
 * no static RAM is added; 1 KB keeps most VM refills to one SD read. */
#define APP_STREAM_CACHE_SIZE 1024u

/* Two independent masks: the automatic green/red LED outputs and the host
 * lock bits used by reflection/restore. */
#define APP_LED_GREEN_MASK 0x01u
#define APP_LED_RED_MASK 0x02u

/* Wall-clock values owned by the app state machine (frozen behavior). */
#define APP_VM_TICK_MS 1u
#define APP_LEGACY_STEP_MS 2u
#define APP_WAIT_POLL_MS 10u
#define APP_LOCK_REPORT_WAIT_MS 250u
#define APP_LED_PHASE_MS 250u
#define APP_ERROR_FLASH_MS 500u
#define APP_REFLECTION_SETTLE_MS 500u
#define APP_STORAGE_PROBE_MS 1000u

/* Lengths are carried in uint16_t and through uint16_t storage APIs. */
DP_COMPILE_ASSERT(app_payload_capacity_fits_u16,
                  APP_PAYLOAD_MAX >= 2u && APP_PAYLOAD_MAX <= 65535u);
DP_COMPILE_ASSERT(app_loot_capacity_fits_u16,
                  APP_LOOT_MAX >= 4u && APP_LOOT_MAX <= 65535u);
DP_COMPILE_ASSERT(app_seed_capacity_fits_u16,
                  APP_SEED_MAX >= 8u && APP_SEED_MAX <= 65535u);
#if defined(__AVR32__) || defined(__avr32__)
/* RAM layout: boot-time ATTACKMODE snapshot measured 94 B on AVR32. */
DP_COMPILE_ASSERT(app_initial_attackmode_size,
                  sizeof(dp_ds3_first_attackmode_t) == 94u);
#endif

/* These root names are also the atomic-write slots in
 * platform/avr32-asf/platform_storage.c; keep both lists in sync. */
#define APP_PAYLOAD_GENERIC "A:\\inject.bin"
#define APP_PAYLOAD_LEGACY "A:\\inject.ds1"
#define APP_LOOT_NAME "A:\\loot.bin"
#define APP_SEED_NAME "A:\\seed.bin"
#define APP_VOLUME_LABEL "DUCKY"

static dp_os_detect_t s_detector;
static volatile bool s_done_pending;
static bool s_reported;
static uint32_t s_last_button_ms;
static bool s_button_press_seen;
static bool s_button_was_down;
static volatile bool s_button_event_pending;
static bool s_vm_running;

/* Executing a >16 KB DS3 payload keeps only a small random-access window.
 * The window state and the resident payload are mutually exclusive, so they
 * share the existing 16 KB static buffer instead of adding RAM. cache[] is
 * first so it stays 4-byte aligned for ASF's direct sector path. */
typedef struct {
    uint8_t cache[APP_STREAM_CACHE_SIZE];
    uint32_t size;              /* exact FAT size captured when loaded */
    uint16_t cache_offset;      /* file offset of cache[0] */
    uint16_t cache_length;      /* valid bytes in cache[] */
    bool cache_valid;
} app_stream_state_t;

DP_COMPILE_ASSERT(app_stream_state_fits_payload,
                  sizeof(app_stream_state_t) <= APP_PAYLOAD_MAX);

static union {
    uint8_t bytes[APP_PAYLOAD_MAX];
    app_stream_state_t stream;
} s_payload_ram;

#define s_payload (s_payload_ram.bytes)

static uint16_t s_payload_len;
static bool s_has_payload;
static bool s_payload_in_ram;
static bool s_payload_streamed;
/* True when platform_storage_init() found a ready card at boot. A later
 * metadata failure is repaired by app_storage_restore_ready(); a card that
 * was absent at boot gets only a short delay-free probe before USB starts. */
static bool s_storage_initialized;
static bool s_legacy_stream;
static const char *s_payload_name;
static dp_payload_kind_t s_payload_kind;
static bool s_payload_hidden;
static uint32_t s_seed;
/* Boot-time PRNG seed shared by the pre-enumeration identity peek and the
 * runtime VM, so *_RANDOM identity draws are consistent and vary per boot
 * (or are deterministic with seed.bin). */
static uint32_t s_boot_seed;
/* Full seed.bin contents, kept so HIDE can delete and RESTORE can rewrite the
 * file byte-exactly. The PRNG still uses only the leading bytes. */
static uint8_t s_seed_bytes[APP_SEED_MAX] __attribute__((aligned(4)));
static uint16_t s_seed_file_len;
static bool s_seed_present;
static bool s_seed_restorable;
static dp_ds3_t s_vm;

static void app_attackmode(uint16_t mode);
static void app_sample_button(void);
static void app_drain_lock_reports(void);
static void app_led_tick(void);
static void app_loot_flush(void);
static uint8_t app_storage_active(void);
static void app_storage_probe_tick(void);

/* MK2 EXFIL appends the raw little-endian value of each variable to loot.bin.
 * Bytes are batched into one FAT append per 512-byte sector. */
static uint8_t s_loot[APP_LOOT_MAX] __attribute__((aligned(4)));
static uint16_t s_loot_len;
static bool s_loot_error;
static bool s_loot_overflow;

/* Explicit LED_* commands disable the automatic patterns until the payload
 * executes ENABLE_SYSTEM_LEDS. */
static bool s_led_explicit;
static uint8_t s_led_explicit_value;
static uint8_t s_led_applied;         /* bit 0 green, bit 1 red */
static bool s_led_error_active;
static uint32_t s_led_error_ms;

/* Hot-plug recovery probe pacing. */
static bool s_storage_probe_started;
static uint32_t s_last_storage_probe_ms;

/* Ignore host lock-LED traffic briefly after a re-enumeration: the host may
 * reset and restore its LED state while reconfiguring the keyboard. */
static bool s_reflection_settle;
static uint32_t s_reflection_settle_ms;

/* Current USB mode from the last ATTACKMODE: 0 OFF, 1 HID, 2 STORAGE,
 * 3 composite. HIDE is refused while the card is exported. */
static uint16_t s_attack_mode = DP_ATTACKMODE_HID;
static uint8_t s_last_attackmode_operands;
static uint16_t s_initial_mode = DP_ATTACKMODE_HID;
static bool s_initial_mode_consumed;
static dp_ds3_first_attackmode_t s_initial_attackmode;
static bool s_initial_attackmode_valid;

static void app_delay_ms(uint32_t ms)
{
    /* Tick at 1 ms so a button press, lock report or LED phase during a long
     * delay is not lost. */
    while (ms > 0u) {
        platform_delay_ms(APP_VM_TICK_MS);
        ms--;
        app_led_tick();
        app_storage_probe_tick();
        if (s_vm_running) {
            app_sample_button();
            app_drain_lock_reports();
            if (s_button_event_pending && s_vm.button_enabled != 0u &&
                !s_vm.button_running) {
                /* Let the VM dispatch BUTTON_DEF (or the arming default) now
                 * instead of after the whole DELAY. */
                break;
            }
        }
    }
}

static void app_set_led_mask(uint8_t mask)
{
    if (mask == s_led_applied) {
        return;                     /* avoid GPIO churn per VM instruction */
    }
    s_led_applied = mask;
    if ((mask & APP_LED_GREEN_MASK) != 0u) {
        platform_led_on(0);
    } else {
        platform_led_off(0);
    }
    if ((mask & APP_LED_RED_MASK) != 0u) {
        platform_led_on(1);
    } else {
        platform_led_off(1);
    }
}

static void app_set_led(uint8_t led)
{
    if (led == DP_DS3_LED_GREEN) {
        app_set_led_mask(APP_LED_GREEN_MASK);
    } else if (led == DP_DS3_LED_RED) {
        app_set_led_mask(APP_LED_RED_MASK);
    } else {
        app_set_led_mask(0u);
    }
}

/* Short red indication for a failed storage action. */
static void app_error_led(void)
{
    s_led_error_active = true;
    s_led_error_ms = platform_now_ms();
    app_set_led(DP_DS3_LED_RED);
}

/* Explicit LED_* command from the payload: takes ownership of the LEDs until
 * ENABLE_SYSTEM_LEDS is executed. */
static void app_led(uint8_t led)
{
    s_led_explicit = true;
    s_led_explicit_value = led;
    app_set_led(led);
}

static void app_system_leds(uint8_t enabled)
{
    if (enabled != 0u) {
        s_led_explicit = false;
    }
}

/* 250 ms blink phase used by the injecting/exfil LED patterns. The original
 * expression is (now / 250) & 1; that constant divide sits in the VM poll
 * path because app_led_tick runs before every instruction. Cache the next
 * boundary and the phase bit instead: the common call is two compares, and
 * the divide runs only when a 250 ms boundary is crossed (or once at first
 * use, to match the absolute expression). The returned sequence is identical
 * for every monotonic `now`. */
static bool s_blink_phase_valid;
static uint8_t s_blink_on;
static uint32_t s_blink_next_ms;
static uint32_t s_blink_last_ms;

static inline __attribute__((always_inline))
uint8_t app_blink_led(uint32_t now)
{
    /* A non-forward, wrapped or implausibly large timestamp is recomputed
     * from the absolute expression, so the phase is exact for every uint32
     * millisecond value (the counter wraps after ~49.7 days). Gaps below
     * 2^31 ms take the incremental path. */
    if (!s_blink_phase_valid || now < s_blink_last_ms ||
        (uint32_t)(now - s_blink_last_ms) >= 0x80000000u) {
        uint32_t phases = now / APP_LED_PHASE_MS;

        s_blink_on = (uint8_t)(phases & 1u);
        s_blink_next_ms = (phases + 1u) * APP_LED_PHASE_MS;
        s_blink_phase_valid = true;
    } else if ((uint32_t)(now - s_blink_next_ms) < 0x80000000u) {
        uint32_t steps =
            ((now - s_blink_next_ms) / APP_LED_PHASE_MS) + 1u;

        s_blink_on = (uint8_t)((s_blink_on + (steps & 1u)) & 1u);
        s_blink_next_ms += steps * APP_LED_PHASE_MS;
    }
    s_blink_last_ms = now;
    return s_blink_on != 0u ? DP_DS3_LED_GREEN : DP_DS3_LED_OFF;
}

/* Default MK2 patterns: red solid when there is no usable payload or card,
 * green solid when idle, green blinking while injecting/exfiltrating, a fast
 * red/green flash on storage activity, and the optional continuous storage
 * display. Exact MK2 blink rates are undocumented; 250 ms phases are used. */
static void app_led_tick(void)
{
    /* Refresh the accumulator on every call: this runs before every VM
     * instruction and must satisfy platform_now_ms()'s once-per-COUNT-wrap
     * contract even when the patterns below never look at the time. The
     * sub-millisecond fast path makes this a compare and a call. */
    uint32_t now = platform_now_ms();
    uint32_t activity;
    uint8_t led;

    /* Fatal status wins over an explicit payload LED: a missing payload or
     * card, or lost loot, must be visible. */
    if (!s_has_payload || !platform_storage_ready() || s_loot_error ||
        s_loot_overflow) {
        app_set_led(DP_DS3_LED_RED);
        return;
    }
    if (s_led_error_active) {
        if ((uint32_t)(now - s_led_error_ms) < APP_ERROR_FLASH_MS) {
            app_set_led(DP_DS3_LED_RED);
            return;
        }
        s_led_error_active = false;
    }
    if (s_led_explicit) {
        /* Re-assert after a transient error flash. */
        app_set_led(s_led_explicit_value);
        return;
    }
    if (s_vm.valid && s_vm.system_leds_enabled == 0u) {
        return;                         /* automatic patterns disabled */
    }
    /* Documented MK2 lock bindings: Caps and Scroll share the green LED,
     * Num uses red. Enabling any binding takes precedence over the other
     * automatic patterns (fatal status, the transient error flash, an
     * explicit LED_* command and disabled system LEDs still win above).
     * Both LEDs can be on when a green-bound lock and Num are active. */
    if (s_vm.led_show_caps != 0u || s_vm.led_show_num != 0u ||
        s_vm.led_show_scroll != 0u) {
        uint8_t locks = platform_usb_lock_state();
        uint8_t mask = 0u;

        if ((s_vm.led_show_caps != 0u &&
             (locks & DP_DS3_LOCK_CAPS_MASK) != 0u) ||
            (s_vm.led_show_scroll != 0u &&
             (locks & DP_DS3_LOCK_SCROLL_MASK) != 0u)) {
            mask |= APP_LED_GREEN_MASK;
        }
        if (s_vm.led_show_num != 0u &&
            (locks & DP_DS3_LOCK_NUM_MASK) != 0u) {
            mask |= APP_LED_RED_MASK;
        }
        app_set_led_mask(mask);
        return;
    }
    if (s_vm.led_show_storage_activity != 0u) {
        led = app_storage_active() != 0u ? DP_DS3_LED_RED : DP_DS3_LED_GREEN;
    } else if (s_vm.exfil_mode_enabled != 0u &&
               s_vm.exfil_leds_enabled != 0u) {
        led = app_blink_led(now);
    } else if (s_vm_running && s_vm.injecting_leds_enabled != 0u) {
        led = app_blink_led(now);
    } else if (s_vm.storage_leds_enabled != 0u &&
               (activity = platform_usb_storage_activity_ms()) != 0u &&
               (uint32_t)(platform_usb_now_ms() - activity) < 100u) {
        led = ((now / 50u) & 1u) != 0u ? DP_DS3_LED_GREEN
                                       : DP_DS3_LED_RED;
    } else {
        led = DP_DS3_LED_GREEN;
    }
    app_set_led(led);
}

/* One bounded probe per second while the card is unavailable. Called from
 * delays and waits, never from the HID typing path, so a missing card cannot
 * stutter injection. */
static void app_storage_probe_tick(void)
{
    uint32_t now;

    if (platform_storage_ready()) {
        s_storage_probe_started = false;
        s_last_storage_probe_ms = 0u;
        return;
    }
    if (s_attack_mode >= DP_ATTACKMODE_STORAGE) {
        /* The host owns the card over MSC; do not interleave SPI with its
         * transfers. Readiness is reprobed after returning to HID/OFF. */
        return;
    }
    now = platform_now_ms();
    if (!s_storage_probe_started ||
        (uint32_t)(now - s_last_storage_probe_ms) >= APP_STORAGE_PROBE_MS) {
        s_storage_probe_started = true;
        s_last_storage_probe_ms = now;
        (void)platform_storage_probe();
    }
}

static void app_on_os_done(dp_os_t os, void *user)
{
    (void)os;
    (void)user;
    /* Runs in the USB SOF interrupt: only set a flag here. */
    s_done_pending = true;
}

/* MK2 generates a low-entropy seed when seed.bin is absent. There is no
 * hardware RNG on the v1; mix the USB/boot timing and host behaviour observed
 * so far, then whiten. This is intentionally not a claim of MK2's algorithm. */
static uint32_t app_entropy_seed(void)
{
    uint32_t hash = platform_now_ms();

    hash ^= platform_cycle_count();
    hash ^= platform_usb_now_ms() << 1;
    hash ^= (uint32_t)dp_os_detect_config_requests(&s_detector) << 17;
    hash ^= (uint32_t)platform_usb_lock_state() << 24;
    hash ^= (uint32_t)s_payload_len << 8;
    hash ^= platform_button_pressed() ? 0x9E3779B9u : 0u;
    hash ^= hash >> 16;
    hash *= 0x7FEB352Du;
    hash ^= hash >> 15;
    hash *= 0x846CA68Bu;
    hash ^= hash >> 16;
    return hash != 0u ? hash : 0xA5A5F00Du;
}

/* Snapshot seed.bin for HIDE/RESTORE. Missing file is normal; an I/O failure
 * returns false so the caller can fail closed. Files larger than the backup
 * buffer are present but not restorable. One platform call reports presence,
 * size and bytes so a present seed costs one mount/scan instead of a size
 * lookup followed by a second full load. */
static bool app_seed_snapshot(void)
{
    uint32_t seed_size = 0u;
    uint16_t got = 0u;
    bool present = false;

    s_seed_file_len = 0u;
    s_seed_present = false;
    s_seed_restorable = true;
    if (platform_storage_snapshot(APP_SEED_NAME, s_seed_bytes,
                                  (uint16_t)sizeof(s_seed_bytes), &got,
                                  &seed_size, &present)) {
        s_seed_present = true;
        s_seed_file_len = got;
        return true;
    }
    if (present) {
        s_seed_present = true;
        /* An empty seed is legal and restorable; a non-empty file that did
         * not fit or could not be read completely is present but cannot be
         * replayed. */
        if (seed_size > 0u) {
            s_seed_restorable = false;
        }
        return true;
    }
    return platform_storage_ready();
}

static void app_loot_flush(void)
{
    if (s_loot_len == 0u || s_loot_error) {
        return;
    }
    if (s_attack_mode >= DP_ATTACKMODE_STORAGE) {
        /* The host may have the FAT mounted; keep the batch in RAM and write
         * it after the payload returns to HID/OFF. Never race host caching. */
        return;
    }
    if (!platform_storage_ready()) {
        /* A hot-swapped or initializing card is not a failed write: keep the
         * batch and let the probe tick/main loop retry once the card is
         * ready. A genuinely missing card stays red and keeps the buffer. */
        return;
    }
    if (!platform_storage_append(APP_LOOT_NAME, s_loot, s_loot_len)) {
        s_loot_error = true;
        s_loot_len = 0u;
        app_error_led();
        return;
    }
    s_loot_len = 0u;
    /* A real write drained the episode; later values are accepted again. */
    s_loot_overflow = false;
}

/* Make room for `extra` bytes. In an exported mode a full buffer preserves
 * the chronological prefix and sets a sticky overflow instead of touching
 * the FAT. */
static bool app_loot_reserve(uint16_t extra)
{
    if (s_loot_overflow || s_loot_error) {
        return false;
    }
    if ((uint32_t)s_loot_len + extra > sizeof(s_loot)) {
        if (s_attack_mode >= DP_ATTACKMODE_STORAGE) {
            s_loot_overflow = true;
            app_set_led(DP_DS3_LED_RED);
            return false;
        }
        app_loot_flush();
        if (s_loot_error || s_loot_overflow) {
            return false;
        }
        if ((uint32_t)s_loot_len + extra > sizeof(s_loot)) {
            /* The flush deferred because the card is not ready; this value
             * cannot join the preserved prefix, so signal the stream gap. */
            s_loot_overflow = true;
            app_set_led(DP_DS3_LED_RED);
            return false;
        }
    }
    return true;
}

static void app_exfil(uint16_t value)
{
    if (!app_loot_reserve(2u)) {
        return;
    }
    s_loot[s_loot_len] = (uint8_t)(value & 0xFFu);
    s_loot_len++;
    s_loot[s_loot_len] = (uint8_t)(value >> 8);
    s_loot_len++;
    if (s_loot_len == sizeof(s_loot) && s_attack_mode < DP_ATTACKMODE_STORAGE) {
        app_loot_flush();
    }
}

/* Keystroke-reflection loot arrives already bit-packed (MSB-first, partial
 * tail left-aligned), so append it raw. */
static void app_loot_byte(uint8_t value)
{
    if (!app_loot_reserve(1u)) {
        return;
    }
    s_loot[s_loot_len] = value;
    s_loot_len++;
    if (s_loot_len == sizeof(s_loot) && s_attack_mode < DP_ATTACKMODE_STORAGE) {
        app_loot_flush();
    }
}

/* Consume HID OUT lock-LED reports queued by the USB interrupt. While the
 * payload has EXFIL enabled these are the reflection bits; before that the
 * reports are discarded so enabling EXFIL never replays pre-arm changes. */
static void app_drain_lock_reports(void)
{
    uint8_t leds;
    bool settling = false;

    /* The ring feeds keystroke reflection only. While EXFIL is disabled
     * dp_ds3_host_lock_report() discards every report anyway, and enabling
     * EXFIL discards the queued pre-arm reports and rebaselines the live
     * lock state (app_exfil_mode()/ds3_reflection_enable()). Skipping the
     * drain here therefore cannot change reflection data; it removes a
     * call and the ring's volatile loads from every VM instruction and
     * every delay/LED poll. The settle window is still drained so its
     * deadline is processed and cleared. */
    if (s_vm.exfil_mode_enabled == 0u && !s_reflection_settle) {
        return;
    }
    if (s_reflection_settle) {
        if ((uint32_t)(platform_now_ms() - s_reflection_settle_ms) <
            APP_REFLECTION_SETTLE_MS) {
            settling = true;
        } else {
            /* First drain after the window: discard the reports that queued
             * while no drain ran, then clear the flag. */
            settling = true;
            s_reflection_settle = false;
        }
    }
    while (platform_usb_next_lock_report(&leds)) {
        if (!settling) {
            dp_ds3_host_lock_report(&s_vm, leds);
        }
    }
    if (settling) {
        dp_ds3_rebaseline_reflection(&s_vm);
    }
}

/* Enabling EXFIL baselines on the live lock state; reports already queued
 * describe changes that happened before the arm point and must not become
 * data. */
static void app_exfil_mode(uint8_t enabled)
{
    if (enabled != 0u) {
        platform_usb_discard_lock_reports();
    }
}

/* Sample the button and remember a debounced press. Called before every VM
 * instruction and once per millisecond during VM delays, so a press during a
 * DELAY is not missed. */
static void app_sample_button(void)
{
    bool down = platform_button_pressed();

    if (down && !s_button_was_down) {
        uint32_t now = platform_now_ms();

        /* Any press edge is visible to the payload, even when the cooldown
         * rejects it as a BUTTON_DEF trigger. */
        s_vm.button_push_received = 1u;
        if (!s_button_press_seen || s_vm.button_timeout == 0u ||
            (uint32_t)(now - s_last_button_ms) >= s_vm.button_timeout) {
            s_last_button_ms = now;
            s_button_press_seen = true;
            s_button_event_pending = true;
        }
    }
    s_button_was_down = down;
}

static uint8_t app_poll(void)
{
    app_led_tick();
    app_drain_lock_reports();
    app_sample_button();
    if (s_button_event_pending) {
        s_button_event_pending = false;
        return DP_DS3_POLL_BUTTON_PRESS;
    }
    return 0u;
}

static void app_button_default(void)
{
    /* The MK2 default action is arming mode: stop injection and expose the
     * card. The VM stops itself after this callback. This path bypasses the
     * VM's ATTACKMODE handler, which is what normally applies the per-mode
     * defaults; reset the identity here so the arming personality is the
     * STORAGE default 03EB:2403 rather than the HID identity that was active
     * when the button was pressed. */
    s_vm.current_attackmode = DP_ATTACKMODE_STORAGE;
    s_vm.current_vid = DP_DS3_MODE_DEFAULT_VID;
    s_vm.current_pid = DP_DS3_MODE_DEFAULT_PID_STORAGE;
    s_vm.manufacturer_len = 0u;
    s_vm.product_len = 0u;
    s_vm.serial_len = 0u;
    s_vm.attackmode_operands = 0u;
    s_vm.attackmode_restore = 0u;
    /* Force this personality even when the initial personality is already
     * STORAGE and its first ATTACKMODE has not executed yet: otherwise the
     * initial-mode early return restores the peeked identity and the
     * duplicate check skips the apply, so a custom initial storage identity
     * would survive the arming default. */
    s_initial_mode_consumed = true;
    s_last_attackmode_operands = 0xFFu;
    app_attackmode(DP_ATTACKMODE_STORAGE);
}

static void app_attackmode(uint16_t mode)
{
    const char *man;
    const char *prod;
    const char *serial;
    uint16_t vid;
    uint16_t pid;
    bool was_exported;

    if (mode > DP_ATTACKMODE_COMBO) {
        mode = DP_ATTACKMODE_HID;
    }
    /* A streamed payload reads the card between instructions. Never let the
     * host own the card (MSC export) while the reader is live: stop the VM
     * before platform_usb_apply_attack_mode(), release keys in dp_ds3_run()
     * and show the error indication. This is a behavior difference from a
     * resident payload and is documented in docs/refactor/d73-streaming.md. */
    if (s_payload_streamed && mode >= DP_ATTACKMODE_STORAGE) {
        app_error_led();
        dp_ds3_stop(&s_vm);
        return;
    }
    was_exported = s_attack_mode >= DP_ATTACKMODE_STORAGE;
    /* The first ATTACKMODE was already applied before udc_start(), so the
     * device is enumerated in that mode; do not re-attach for it. */
    if (s_initial_attackmode_valid && mode == s_initial_mode &&
        !s_initial_mode_consumed) {
        s_initial_mode_consumed = true;
        s_attack_mode = mode;
        /* Keep the VM's identity variables equal to the identity that was
         * pre-applied before enumeration (important for *_RANDOM forms). */
        s_vm.current_attackmode = mode;
        s_vm.current_vid = s_initial_attackmode.vid;
        s_vm.current_pid = s_initial_attackmode.pid;
        memcpy(s_vm.manufacturer, s_initial_attackmode.manufacturer,
               sizeof(s_vm.manufacturer));
        memcpy(s_vm.product, s_initial_attackmode.product,
               sizeof(s_vm.product));
        memcpy(s_vm.serial, s_initial_attackmode.serial,
               sizeof(s_vm.serial));
        s_vm.manufacturer_len = s_initial_attackmode.manufacturer_len;
        s_vm.product_len = s_initial_attackmode.product_len;
        s_vm.serial_len = s_initial_attackmode.serial_len;
        s_last_attackmode_operands = s_vm.attackmode_operands;
        return;
    }
    /* Payload Studio ignores a duplicate identical (bare) mode command: the
     * previous applied command was also bare and the mode is unchanged. A
     * RESTORE_ATTACKMODE, or a bare command after an explicit identity, must
     * still be applied because it changes the identity/defaults. */
    if (mode == s_attack_mode && s_vm.attackmode_operands == 0u &&
        s_last_attackmode_operands == 0u && s_vm.attackmode_restore == 0u) {
        return;
    }
    /* Nothing may append to the FAT once the host can mount it. Flush what
     * is already buffered while the previous mode is still safe. */
    if (mode >= DP_ATTACKMODE_STORAGE &&
        s_attack_mode < DP_ATTACKMODE_STORAGE) {
        if (s_loot_len > 0u && !s_loot_error &&
            !platform_storage_ready()) {
            /* Last chance before the host owns the card: a hot-swapped card
             * may need the presence/init walk for the buffered loot. */
            platform_storage_revalidate();
        }
        app_loot_flush();
    }
    s_attack_mode = mode;
    man = s_vm.manufacturer_len != 0u ? s_vm.manufacturer
                                      : DP_DS3_MODE_DEFAULT_MANUFACTURER;
    prod = s_vm.product_len != 0u ? s_vm.product
                                  : DP_DS3_MODE_DEFAULT_PRODUCT;
    serial = s_vm.serial_len != 0u ? s_vm.serial
                                   : DP_DS3_MODE_DEFAULT_SERIAL;
    /* The no-payload fallback runs before any VM exists; use the per-mode
     * default identity instead of the zero VM fields. */
    vid = s_vm.current_vid;
    pid = s_vm.current_pid;
    if (vid == 0u) {
        vid = DP_DS3_MODE_DEFAULT_VID;
    }
    if (pid == 0u) {
        pid = dp_ds3_mode_default_pid(mode);
    }
    platform_usb_set_identity(vid, pid, man, prod, serial);
    platform_usb_apply_attack_mode(mode);
    if (was_exported && mode < DP_ATTACKMODE_STORAGE) {
        /* The host owned the card while it was exported and may have
         * removed or replaced it. Revalidate before any firmware storage
         * operation; the probe tick would otherwise trust the stale ready
         * state and the first post-hot-plug access would fail. */
        platform_storage_revalidate();
        s_storage_probe_started = false;
        s_last_storage_probe_ms = 0u;
    }
    s_last_attackmode_operands = s_vm.attackmode_restore != 0u
                                     ? 0xFFu
                                     : s_vm.attackmode_operands;
    /* Re-enumeration may make the host reset or resend its lock-LED state.
     * Drop those reports and rebaseline so they are not encoded as
     * keystroke-reflection data. */
    platform_usb_discard_lock_reports();
    dp_ds3_rebaseline_reflection(&s_vm);
    s_reflection_settle = true;
    s_reflection_settle_ms = platform_now_ms();
    /* Back in a mode where the firmware owns the FAT: write out anything the
     * payload produced while the card was exported. A successful flush ends
     * the overflow episode (the stream has an unavoidable gap, already
     * signalled by the red LED, but later loot is accepted again). */
    if (mode < DP_ATTACKMODE_STORAGE) {
        app_loot_flush();
        if (s_loot_len == 0u && !s_loot_error) {
            s_loot_overflow = false;
        }
    }
}

/* Retoggle Caps/Num/Scroll to the saved state. The saved values are 16-bit
 * VM variables writable by the payload, so non-zero means "on" (a narrowed
 * uint8_t would make e.g. 0x0100 restore as off). Each lock is tapped at most
 * three times and given 250 ms to be reported, so a host that does not send
 * LED reports cannot hang the payload. */
static void app_restore_locks(uint16_t caps, uint16_t num, uint16_t scroll)
{
    static const uint8_t masks[DP_DS3_LOCK_COUNT] = {
        DP_DS3_LOCK_CAPS_MASK, DP_DS3_LOCK_NUM_MASK, DP_DS3_LOCK_SCROLL_MASK
    };
    static const uint8_t keys[DP_DS3_LOCK_COUNT] = {
        DP_DS3_LOCK_CAPS_KEYCODE, DP_DS3_LOCK_NUM_KEYCODE,
        DP_DS3_LOCK_SCROLL_KEYCODE
    };
    uint8_t wants[DP_DS3_LOCK_COUNT];
    uint8_t i;
    uint8_t attempt;

    wants[DP_DS3_LOCK_INDEX_CAPS] = dp_ds3_lock_saved_on(caps);
    wants[DP_DS3_LOCK_INDEX_NUM] = dp_ds3_lock_saved_on(num);
    wants[DP_DS3_LOCK_INDEX_SCROLL] = dp_ds3_lock_saved_on(scroll);
    for (i = 0u; i < DP_DS3_LOCK_COUNT; i++) {
        for (attempt = 0u; attempt < 3u; attempt++) {
            uint8_t current = platform_usb_lock_state();
            uint16_t waited = 0u;

            if ((((current & masks[i]) != 0u) ? 1u : 0u) == wants[i]) {
                break;
            }
            platform_hid_send_key(0u, keys[i]);
            while (waited < APP_LOCK_REPORT_WAIT_MS) {
                current = platform_usb_lock_state();
                if ((((current & masks[i]) != 0u) ? 1u : 0u) == wants[i]) {
                    break;
                }
                app_delay_ms(APP_WAIT_POLL_MS);
                waited = (uint16_t)(waited + APP_WAIT_POLL_MS);
            }
        }
    }
}

/* Delete a target and verify it is gone. A missing target is success only on
 * a readable card; a remove that reports failure but leaves no entry also
 * satisfies the goal. False means the target still exists or the card became
 * unreadable, so HIDE must not claim success. */
static bool app_storage_delete_verified(const char *name)
{
    if (!platform_storage_exists(name)) {
        return platform_storage_ready();
    }
    (void)platform_storage_remove(name);
    if (!platform_storage_ready()) {
        return false;
    }
    return !platform_storage_exists(name);
}

static void app_storage_hide(uint8_t hide)
{
    /* Modes 0 (OFF) and 1 (HID) do not export the card; 2 (STORAGE) and
     * 3 (composite) do. Never hide a streamed payload without a RAM copy. */
    if (!s_has_payload || !s_payload_in_ram ||
        s_attack_mode >= DP_ATTACKMODE_STORAGE) {
        app_error_led();
        return;
    }
    if (hide) {
        bool present;

        if (s_payload_hidden) {
            /* HIDE already ran, but an uncertain earlier delete or a failed
             * RESTORE can have left a target, and an interrupted RESTORE can
             * have left slot files. Cancel both slots first, then delete and
             * verify any surviving target. Never return success while a
             * target is still on the card. */
            bool ok;

            if (!platform_storage_ready()) {
                app_error_led();
                return;
            }
            if (!platform_storage_cancel(s_payload_name) ||
                !platform_storage_cancel(APP_SEED_NAME)) {
                app_error_led();
                return;
            }
            ok = app_storage_delete_verified(s_payload_name);
            ok = app_storage_delete_verified(APP_SEED_NAME) && ok;
            if (!ok) {
                app_error_led();
            }
            return;
        }
        if (!platform_storage_ready()) {
            app_error_led();
            return;
        }
        /* Re-snapshot seed.bin now: the host may have written or replaced it
         * over MSC since boot. Refuse when it cannot be backed up. */
        if (!app_seed_snapshot()) {
            app_error_led();
            return;
        }
        if (s_seed_present && !s_seed_restorable) {
            app_error_led();
            return;
        }

        /* Cancel BOTH slots before deleting either target. A power loss
         * between the two deletes must not leave seed artifacts that the next
         * boot recovery could replay; cancelling the seed after the payload
         * delete would leave exactly that window. */
        if (!platform_storage_cancel(s_payload_name) ||
            !platform_storage_cancel(APP_SEED_NAME)) {
            app_error_led();
            return;
        }

        /* Delete the payload first: it is the primary secret. If the seed
         * cannot then be deleted, the payload is already gone and RESTORE
         * can repair both files from RAM after the card recovers. */
        present = platform_storage_exists(s_payload_name);
        if (!present && !platform_storage_ready()) {
            /* Unknown whether the file is gone; let RESTORE normalize. */
            s_payload_hidden = true;
            app_error_led();
            return;
        }
        if (present) {
            bool removed = platform_storage_remove(s_payload_name);
            bool ready_now = platform_storage_ready();
            bool still_there =
                ready_now && platform_storage_exists(s_payload_name);

            if (!removed && ready_now && still_there) {
                /* Known failure: the payload is still on the card. */
                app_error_led();
                return;
            }
            if (!ready_now || still_there) {
                /* The delete may have succeeded even when remove/verify
                 * reported an error (card pulled, entry already gone). Mark
                 * hidden so RESTORE can rewrite it from RAM. */
                s_payload_hidden = true;
                app_error_led();
                return;
            }
        }

        /* Both slots were cancelled before the payload delete, so the seed
         * target can be removed directly; no stale seed write remains to
         * replay. */
        present = platform_storage_exists(APP_SEED_NAME);
        if (!present && !platform_storage_ready()) {
            s_payload_hidden = true;
            app_error_led();
            return;
        }
        if (present) {
            if (!platform_storage_remove(APP_SEED_NAME) ||
                platform_storage_exists(APP_SEED_NAME) ||
                !platform_storage_ready()) {
                /* The payload is gone; keep hidden set so RESTORE can put
                 * both files back after recovery. */
                s_payload_hidden = true;
                app_error_led();
                return;
            }
        }
        s_payload_hidden = true;
    } else {
        if (!s_payload_hidden) {
            return;
        }
        /* RESTORE writes the running payload with its current variable
         * values, then the original seed bytes. A payload with no leading
         * constant pool has no variables to serialize; its original bytes
         * are still a valid restore. */
        (void)dp_ds3_update_pool(&s_vm, s_payload, s_payload_len);
        if (!platform_storage_write(s_payload_name, s_payload,
                                    s_payload_len)) {
            app_error_led();
            return;
        }
        if (s_seed_present) {
            /* If a read-only seed survived HIDE with the right bytes, leave
             * it alone; otherwise write and verify the backup. */
            bool seed_ok = platform_storage_verify(APP_SEED_NAME, s_seed_bytes,
                                                   s_seed_file_len);

            if (!seed_ok) {
                seed_ok =
                    platform_storage_write(APP_SEED_NAME, s_seed_bytes,
                                           s_seed_file_len) &&
                    platform_storage_verify(APP_SEED_NAME, s_seed_bytes,
                                            s_seed_file_len);
            }
            if (!seed_ok) {
                /* Do not claim a partial restore: remove the payload again. */
                (void)platform_storage_remove(s_payload_name);
                app_error_led();
                return;
            }
        }
        s_payload_hidden = false;
    }
}

/* Delay inside WAIT_FOR_BUTTON_PRESS. The press this wait consumes must not
 * also be sampled as a BUTTON_DEF event, so sample_button is deliberately
 * skipped; LEDs and EXFIL reflection still run. */
static void app_wait_tick(void)
{
    platform_delay_ms(APP_WAIT_POLL_MS);
    app_led_tick();
    app_storage_probe_tick();
    app_drain_lock_reports();
}

static void app_wait_button(void)
{
    /* WAIT_FOR_BUTTON_PRESS blocks until a press. $_BUTTON_TIMEOUT is the
     * debounce/cooldown before another press counts, not a wait timeout. */
    uint32_t cooldown = s_vm.button_timeout;

    /* A press consumed by this wait must not also invoke BUTTON_DEF. */
    s_button_event_pending = false;

    /* A button already held when the wait starts was still a press; record it
     * for $_BUTTON_PUSH_RECEIVED before waiting for a fresh edge. */
    if (platform_button_pressed()) {
        s_vm.button_push_received = 1u;
    }

    for (;;) {
        uint32_t now;

        /* Require a fresh press, not a button already held at entry. */
        while (platform_button_pressed()) {
            app_wait_tick();
        }
        while (!platform_button_pressed()) {
            app_wait_tick();
        }

        now = platform_now_ms();
        /* The variable means "has ever been pressed", so count the edge even
         * when the cooldown rejects it for WAIT purposes. */
        s_vm.button_push_received = 1u;

        if (s_button_press_seen && cooldown != 0u &&
            (uint32_t)(now - s_last_button_ms) < cooldown) {
            while (platform_button_pressed()) {
                app_wait_tick();
            }
            continue;
        }

        s_last_button_ms = now;
        s_button_press_seen = true;

        while (platform_button_pressed()) {
            app_wait_tick();
        }
        s_button_was_down = false;
        s_button_event_pending = false;
        return;
    }
}

/* $_STORAGE_ACTIVE: true while the mass-storage interface is exported or the
 * card was accessed within $_STORAGE_ACTIVITY_TIMEOUT. */
static uint8_t app_storage_active(void)
{
    uint32_t activity = platform_usb_storage_activity_ms();

    if (platform_usb_msc_enabled()) {
        return 1u;
    }
    if (activity == 0u) {
        return 0u;                  /* no storage access since boot */
    }
    return (uint32_t)(platform_usb_now_ms() - activity) <
           s_vm.storage_activity_timeout
               ? 1u
               : 0u;
}

static void app_wait_storage(uint8_t activity)
{
    if (activity != 0u) {
        /* Wait for a new MSC/FAT access after the wait starts. */
        uint32_t start = platform_usb_storage_activity_ms();

        while (platform_usb_storage_activity_ms() == start) {
            app_delay_ms(APP_WAIT_POLL_MS);
        }
    } else {
        /* Wait until no storage access has happened for the configured
         * inactivity timeout. Both values come from the USB SOF millisecond
         * counter, so they share one time base. */
        while ((uint32_t)(platform_usb_now_ms() -
                          platform_usb_storage_activity_ms()) <
               s_vm.storage_activity_timeout) {
            app_delay_ms(APP_WAIT_POLL_MS);
        }
    }
}

static void app_wait_lock(uint8_t lock, uint8_t mode)
{
    uint8_t mask = lock == DP_DS3_LOCK_INDEX_CAPS
                       ? DP_DS3_LOCK_CAPS_MASK
                       : (lock == DP_DS3_LOCK_INDEX_NUM
                              ? DP_DS3_LOCK_NUM_MASK
                              : DP_DS3_LOCK_SCROLL_MASK);
    uint8_t initial = (platform_usb_lock_state() & mask) != 0u ? 1u : 0u;

    for (;;) {
        uint8_t current =
            (platform_usb_lock_state() & mask) != 0u ? 1u : 0u;

        if ((mode == DP_DS3_LOCK_WAIT_ON && current != 0u) ||
            (mode == DP_DS3_LOCK_WAIT_OFF && current == 0u) ||
            (mode == DP_DS3_LOCK_WAIT_CHANGE && current != initial)) {
            break;
        }
        app_delay_ms(APP_WAIT_POLL_MS);
    }
}

/* A metadata write can fail on a card that is still readable and latch the
 * storage layer as not ready. Injection only needs read access, so re-probe
 * before treating the card as unusable. Bounded and main-context only. */
static void app_storage_restore_ready(void)
{
    if (!platform_storage_ready()) {
        platform_storage_revalidate();
    }
}

/* Invalidate the window so the next read re-selects the file and verifies
 * its FAT size. Called before classification, the pre-USB peek and the VM
 * init so a host-side replacement between those phases cannot silently mix
 * file versions that happen to have the same size. */
static void app_stream_reset(uint32_t size)
{
    app_stream_state_t *stream = &s_payload_ram.stream;

    stream->size = size;
    stream->cache_offset = 0u;
    stream->cache_length = 0u;
    stream->cache_valid = false;
}

/* Read exactly count bytes at an absolute file offset. A cache miss re-selects
 * and reopens the file through platform_storage_range_read(), which verifies
 * the FAT size, seeks with file_seek(FSSEEK_SET) and returns false on a size
 * change, short read or I/O error. The VM then stops and releases keys. */
static bool app_stream_read(void *ctx, uint16_t offset, uint8_t *dst,
                            uint16_t count)
{
    app_stream_state_t *stream = (app_stream_state_t *)ctx;
    uint32_t absolute;
    uint32_t remaining;
    uint16_t want;

    if (stream == NULL || dst == NULL) {
        return false;
    }
    if (count == 0u) {
        return true;
    }
    absolute = offset;
    if (absolute + (uint32_t)count > stream->size) {
        return false;
    }
    if (stream->cache_valid && absolute >= stream->cache_offset &&
        absolute + (uint32_t)count <=
            (uint32_t)stream->cache_offset + stream->cache_length) {
        memcpy(dst, &stream->cache[absolute - stream->cache_offset],
               (size_t)count);
        return true;
    }
    remaining = stream->size - absolute;
    want = remaining > (uint32_t)sizeof(stream->cache)
               ? (uint16_t)sizeof(stream->cache)
               : (uint16_t)remaining;
    if (want < count) {
        stream->cache_valid = false;
        return false;
    }
    if (!platform_storage_range_read(s_payload_name, stream->size, absolute,
                                     stream->cache, want)) {
        stream->cache_valid = false;
        return false;
    }
    stream->cache_offset = offset;
    stream->cache_length = want;
    stream->cache_valid = true;
    memcpy(dst, stream->cache, (size_t)count);
    return true;
}

/* Classify and prepare a >16 KB inject.bin without loading it. A DS3 payload
 * is streamed only in the safe initial modes; legacy files reuse the existing
 * forward stream player. On any read/classification/peek failure the payload
 * is dropped so app_run() takes the fail-closed report + storage path. */
static void app_load_streamed(uint32_t file_size)
{
    app_stream_state_t *stream = &s_payload_ram.stream;
    dp_payload_kind_t kind = DP_PAYLOAD_KIND_DS3;
    dp_ds3_source_t source;

    s_has_payload = true;
    s_payload_in_ram = false;
    s_payload_name = APP_PAYLOAD_GENERIC;
    s_payload_len = (uint16_t)file_size;
    s_legacy_stream = false;
    s_payload_streamed = false;

    app_stream_reset(file_size);
    if (!dp_payload_detect_source((uint16_t)file_size, app_stream_read,
                                  stream, &kind)) {
        s_has_payload = false;
        return;
    }
    if (kind == DP_PAYLOAD_KIND_AMBIGUOUS) {
        kind = DP_PAYLOAD_KIND_DS3;
    }
    s_payload_kind = kind;
    if (kind == DP_PAYLOAD_KIND_LEGACY) {
        s_legacy_stream = true;
        return;
    }

    s_payload_streamed = true;
    s_boot_seed = (s_seed != 0u) ? s_seed : app_entropy_seed();
    if (s_seed == 0u) {
        (void)platform_storage_seed_ensure(
            s_boot_seed, s_seed_present,
            s_attack_mode >= DP_ATTACKMODE_STORAGE);
        app_storage_restore_ready();
    }

    source.data = NULL;
    source.read = app_stream_read;
    source.ctx = stream;
    source.length = (uint16_t)file_size;
    app_stream_reset(file_size);
    {
        dp_ds3_first_attackmode_t parsed;

        if (dp_ds3_peek_first_attackmode_source(&s_vm, &source, s_boot_seed,
                                                &parsed)) {
            if (parsed.mode >= DP_ATTACKMODE_STORAGE) {
                /* The reader must never coexist with host ownership of the
                 * card. Reject an initial STORAGE/composite personality
                 * before USB starts rather than enumerate into it. */
                s_has_payload = false;
                s_payload_streamed = false;
                return;
            }
            s_initial_mode = parsed.mode;
            s_initial_attackmode = parsed;
            s_initial_attackmode_valid = true;
        } else if (s_vm.io_error) {
            s_has_payload = false;
            s_payload_streamed = false;
        }
    }
}

static void app_load_payload(void)
{
    uint32_t file_size;

    s_has_payload = false;
    s_payload_in_ram = false;
    s_payload_streamed = false;
    s_legacy_stream = false;
    s_payload_name = APP_PAYLOAD_GENERIC;
    s_payload_kind = DP_PAYLOAD_KIND_DS3;
    s_seed = 0u;
    s_boot_seed = 0u;
    s_seed_file_len = 0u;
    s_seed_present = false;
    s_seed_restorable = true;
    s_storage_initialized = false;
    s_initial_mode = DP_ATTACKMODE_HID;
    memset(&s_initial_attackmode, 0, sizeof(s_initial_attackmode));
    s_initial_attackmode_valid = false;

    if (!platform_storage_init()) {
        return;
    }
    s_storage_initialized = true;

    /* Complete any RESTORE interrupted by a power loss/mode change. This is
     * best effort: a write-failing or locked card must still inject from its
     * readable payload, so restore readiness and continue on read access. */
    (void)platform_storage_recover();
    app_storage_restore_ready();

    /* Snapshot seed.bin so HIDE can delete it and RESTORE can rewrite the
     * exact current bytes. The PRNG takes the leading bytes. */
    if (!app_seed_snapshot()) {
        app_storage_restore_ready();
        if (!app_seed_snapshot()) {
            return;                     /* card is genuinely unreadable */
        }
    }
    if (s_seed_present && s_seed_file_len > 0u) {
        s_seed = dp_seedfile_fold(s_seed_bytes,
                                  s_seed_file_len > 8u ? 8u
                                                       : s_seed_file_len);
    } else if (s_seed_present && !s_seed_restorable) {
        /* A seed too large to back up is still valid for the PRNG. */
        uint8_t prefix[8];
        uint16_t got = 0u;

        if (platform_storage_read_prefix(APP_SEED_NAME, prefix,
                                         (uint16_t)sizeof(prefix),
                                         &got) &&
            got > 0u) {
            s_seed = dp_seedfile_fold(prefix, got);
        }
    }

    /* An explicit INJECT.DS1 always means the 2012 format; auto-detection
     * cannot separate a simple legacy payload from a simple DS3 one because
     * both use the same keystroke and delay bytes. A legacy file too large
     * for RAM is streamed from the card at 2 ms per step, like the 2012
     * firmware. */
    if (platform_storage_size(APP_PAYLOAD_LEGACY, &file_size) &&
        file_size >= 2u) {
        s_has_payload = true;
        s_payload_name = APP_PAYLOAD_LEGACY;
        s_payload_kind = DP_PAYLOAD_KIND_LEGACY;
        if (file_size <= (uint32_t)sizeof(s_payload) &&
            platform_storage_load(APP_PAYLOAD_LEGACY, s_payload,
                                  (uint16_t)sizeof(s_payload),
                                  &s_payload_len) &&
            s_payload_len >= 2u) {
            s_payload_in_ram = true;
        } else {
            s_legacy_stream = true;
        }
        return;
    }

    if (platform_storage_load(APP_PAYLOAD_GENERIC, s_payload,
                              (uint16_t)sizeof(s_payload), &s_payload_len) &&
        s_payload_len >= 2u) {
        s_has_payload = true;
        s_payload_in_ram = true;
        s_payload_kind = dp_payload_detect(s_payload, s_payload_len);
        /* Delay units are ambiguous between the formats; DS3 milliseconds
         * are the only safe default for compiler output. */
        if (s_payload_kind == DP_PAYLOAD_KIND_AMBIGUOUS) {
            s_payload_kind = DP_PAYLOAD_KIND_DS3;
        }
        if (s_payload_kind == DP_PAYLOAD_KIND_DS3) {
            dp_ds3_first_attackmode_t parsed;

            /* Shared with the runtime VM below. */
            s_boot_seed = (s_seed != 0u) ? s_seed : app_entropy_seed();
            if (s_seed == 0u) {
                /* D62: the card had no seed.bin, so the generated session
                 * seed is persisted for the next boot. This runs before USB
                 * starts and never overwrites an existing file. A failure is
                 * best effort and must not latch a readable card as unusable
                 * for the payload that is already in RAM. */
                (void)platform_storage_seed_ensure(
                    s_boot_seed, s_seed_present,
                    s_attack_mode >= DP_ATTACKMODE_STORAGE);
                app_storage_restore_ready();
            }
            if (dp_ds3_peek_first_attackmode(&s_vm, s_payload, s_payload_len,
                                             s_boot_seed, &parsed)) {
                s_initial_mode = parsed.mode;
                s_initial_attackmode = parsed;
                s_initial_attackmode_valid = true;
            }
        }
    } else if (platform_storage_size(APP_PAYLOAD_GENERIC, &file_size) &&
               file_size > (uint32_t)sizeof(s_payload) &&
               file_size <= 0xFFFFu) {
        /* 16,385..65,535 bytes: classify and stream without a RAM copy.
         * Larger files fail closed into the report + storage fallback. */
        app_load_streamed(file_size);
    }
}

void app_init(void)
{
    dp_os_detect_ops_t ops;

    memset(&ops, 0, sizeof(ops));
    ops.hid_key_down = platform_hid_key_down;
    ops.hid_key_up = platform_hid_key_up;
    ops.on_done = app_on_os_done;
    dp_os_detect_init(&s_detector, &ops, NULL);
    platform_usb_set_os_detect(&s_detector);

    s_done_pending = false;
    s_reported = false;
    s_last_button_ms = 0u;
    s_button_press_seen = false;
    s_button_was_down = false;
    s_button_event_pending = false;
    s_vm_running = false;
    s_payload_streamed = false;
    s_loot_len = 0u;
    s_loot_error = false;
    s_loot_overflow = false;
    s_payload_hidden = false;
    s_attack_mode = DP_ATTACKMODE_HID;
    s_last_attackmode_operands = 0u;
    s_initial_mode = DP_ATTACKMODE_HID;
    s_initial_mode_consumed = false;
    s_initial_attackmode_valid = false;
    s_led_explicit = false;
    s_led_explicit_value = DP_DS3_LED_OFF;
    s_led_applied = 0xFFu;
    s_led_error_active = false;
    s_led_error_ms = 0u;
    s_storage_probe_started = false;
    s_last_storage_probe_ms = 0u;
    s_reflection_settle = false;
    s_reflection_settle_ms = 0u;

    /* The payload is read before USB so the first ATTACKMODE can select the
     * initial USB configuration directly, avoiding a runtime re-attach. */
    app_load_payload();
    platform_usb_set_initial_mode(s_initial_mode);
    if (s_initial_attackmode_valid) {
        platform_usb_set_initial_identity(
            s_initial_attackmode.vid, s_initial_attackmode.pid,
            s_initial_attackmode.manufacturer_len != 0u
                ? s_initial_attackmode.manufacturer
                : DP_DS3_MODE_DEFAULT_MANUFACTURER,
            s_initial_attackmode.product_len != 0u
                ? s_initial_attackmode.product
                : DP_DS3_MODE_DEFAULT_PRODUCT,
            s_initial_attackmode.serial_len != 0u
                ? s_initial_attackmode.serial
                : DP_DS3_MODE_DEFAULT_SERIAL);
    }

    /* Metadata writes are best effort and run only after the payload has
     * been read into RAM, so a locked or write-failing card can still inject.
     * This is still before platform_usb_init(): the host never owns the FAT
     * during the label write. */
    if (s_storage_initialized) {
        app_storage_restore_ready();
    } else {
        /* Boot found no ready card and app_load_payload() already returned,
         * so no injection can depend on this retry. The generic revalidate
         * walk costs five presence probes plus 10 delay units after each
         * failure (100 ms of frozen delay) before USB starts. A few
         * delay-free probes still catch a card that just finished its
         * presence transition, at the cost of a few SPI commands. */
        uint8_t tries;

        for (tries = 0u; tries < 3u; tries++) {
            if (platform_storage_probe()) {
                break;
            }
        }
    }
    if (platform_storage_ready()) {
        (void)platform_storage_label_ensure(APP_VOLUME_LABEL);
        app_storage_restore_ready();
    }
}

void app_start(void)
{
    s_button_was_down = platform_button_pressed();
}

static void app_report(void)
{
    char line[64];
    dp_os_t os = dp_os_detect_result(&s_detector);

    dp_report_format(line, sizeof(line), os,
                     dp_os_detect_decision_config_requests(&s_detector),
                     dp_os_detect_source(&s_detector));

    platform_led_blink_code(dp_os_led_code(os));
    platform_hid_type_text(line);
    platform_led_on(1);
    s_led_applied = 0xFFu;      /* direct LED use invalidates the cache */
}

static bool app_legacy_read_word(void *user, uint16_t *word)
{
    uint16_t *position = (uint16_t *)user;

    if ((uint32_t)*position + 2u > s_payload_len) {
        return false;
    }
    *word = (uint16_t)(s_payload[*position] |
                       ((uint16_t)s_payload[*position + 1u] << 8));
    *position = (uint16_t)(*position + 2u);
    return true;
}

static bool app_legacy_stream_read_word(void *user, uint16_t *word)
{
    uint8_t low;
    uint8_t high;

    (void)user;
    if (!platform_storage_stream_read_byte(&low) ||
        !platform_storage_stream_read_byte(&high)) {
        return false;
    }
    *word = (uint16_t)(((uint16_t)high << 8) | low);
    return true;
}

/* The 2012 HID stack accepted usage codes 0xE0..0xE7 as keys; a modern HID
 * report must carry them in the modifier byte instead. */
static void app_legacy_key_down(uint8_t key)
{
    if (key >= 0xE0u && key <= 0xE7u) {
        platform_hid_modifier_down((uint8_t)(1u << (key - 0xE0u)));
    } else {
        platform_hid_key_down(key);
    }
}

static void app_legacy_key_up(uint8_t key)
{
    if (key >= 0xE0u && key <= 0xE7u) {
        platform_hid_modifier_up((uint8_t)(1u << (key - 0xE0u)));
    } else {
        platform_hid_key_up(key);
    }
}

/* One state-machine step per 2 ms tick, matching the 2012 process_frame
 * cadence. The payload was loaded into RAM before USB started. */
static void app_run_legacy(void)
{
    dp_payload_reader_t reader;
    dp_payload_t payload;
    uint16_t position = 0u;

    if (s_legacy_stream) {
        if (!platform_storage_stream_open(s_payload_name)) {
            app_error_led();
            return;
        }
        reader.read_word = app_legacy_stream_read_word;
        reader.user = NULL;
    } else {
        reader.read_word = app_legacy_read_word;
        reader.user = &position;
    }
    dp_payload_init(&payload, &reader);

    while (!dp_payload_done(&payload)) {
        dp_payload_event_t ev = dp_payload_step(&payload);

        switch (ev.type) {
        case DP_PAYLOAD_EVENT_KEY_DOWN:
            app_legacy_key_down(ev.value);
            break;
        case DP_PAYLOAD_EVENT_KEY_UP:
            app_legacy_key_up(ev.value);
            break;
        case DP_PAYLOAD_EVENT_MOD_DOWN:
            platform_hid_modifier_down(ev.value);
            break;
        case DP_PAYLOAD_EVENT_MOD_UP:
            platform_hid_modifier_up(ev.value);
            break;
        default:
            break;
        }
        if (!dp_payload_done(&payload)) {
            platform_delay_ms(APP_LEGACY_STEP_MS);
            app_led_tick();
        }
    }
    if (s_legacy_stream) {
        platform_storage_stream_close();
    }
    platform_hid_release_all();
}

void app_run(void)
{
    bool ready;

    if (s_initial_mode == DP_ATTACKMODE_OFF) {
        /* ATTACKMODE OFF starts with no USB; the payload itself decides when
         * to bring an interface up. */
        ready = true;
    } else if (s_initial_mode == DP_ATTACKMODE_STORAGE) {
        /* Storage-only has no keyboard to wait for. Run the payload
         * immediately after the storage personality is selected; its own
         * DELAYs cover host enumeration, and HIDE/EXFIL are already guarded
         * while the card is exported. Waiting for the UDI enable callback was
         * unreliable across host resets and could stall the payload for a
         * minute or more. */
        ready = true;
    } else {
        ready = s_done_pending &&
                dp_os_detect_done(&s_detector) &&
                dp_os_detect_host_ready(&s_detector) &&
                platform_usb_kbd_enabled();
    }
    if (!s_reported && ready) {
        if (s_has_payload && s_payload_kind == DP_PAYLOAD_KIND_LEGACY) {
            /* The payload owns the keyboard now; a late OS probe must not
             * interleave keystrokes. */
            dp_os_detect_suspend(&s_detector);
            app_run_legacy();
        } else if (s_has_payload) {
            dp_ds3_ops_t ops;
            uint8_t leds;
            bool initialized;

            memset(&ops, 0, sizeof(ops));
            ops.key = platform_hid_send_key;
            ops.delay_ms = app_delay_ms;
            ops.led = app_led;
            ops.system_leds = app_system_leds;
            ops.key_hold = platform_hid_key_hold;
            ops.key_release = platform_hid_key_release;
            ops.release_all = platform_hid_release_all;
            ops.key_down = platform_hid_key_down;
            ops.key_up = platform_hid_key_up;
            ops.modifier_down = platform_hid_modifier_down;
            ops.modifier_up = platform_hid_modifier_up;
            ops.lock_state = platform_usb_lock_state;
            ops.led_reply = platform_usb_received_led_reply;
            ops.storage_active = app_storage_active;
            ops.config_requests = platform_usb_config_requests;
            ops.reset_config_requests = platform_usb_reset_config_requests;
            ops.restore_locks = app_restore_locks;
            ops.wait_button = app_wait_button;
            ops.wait_lock = app_wait_lock;
            ops.wait_storage = app_wait_storage;
            ops.exfil = app_exfil;
            ops.loot_byte = app_loot_byte;
            ops.exfil_mode = app_exfil_mode;
            ops.storage_hide = app_storage_hide;
            ops.attackmode = app_attackmode;
            ops.poll = app_poll;
            ops.button_default = app_button_default;

            if (s_payload_streamed) {
                dp_ds3_source_t source;

                /* Force the first read to re-select the file and verify its
                 * FAT size, so a payload replaced after the boot-time peek is
                 * rejected instead of executed from a mixed stream. */
                app_stream_reset(s_payload_ram.stream.size);
                source.data = NULL;
                source.read = app_stream_read;
                source.ctx = &s_payload_ram.stream;
                source.length = (uint16_t)s_payload_ram.stream.size;
                initialized = dp_ds3_init_source(&s_vm, &source, &ops,
                            (uint16_t)dp_os_detect_result(&s_detector));
            } else {
                initialized = dp_ds3_init(&s_vm, s_payload, s_payload_len,
                            &ops,
                            (uint16_t)dp_os_detect_result(&s_detector));
            }
            if (initialized) {
                /* Snapshot host-visible state that DuckyScript 3.0 exposes
                 * through internal variables. */
                leds = platform_usb_lock_state();
                s_vm.host_config_requests = platform_usb_config_requests();
                /* The latch is reset below; do not carry the native detector's
                 * probe replies into payload-visible state. */
                s_vm.received_led_reply = 0u;
                s_vm.caps_lock_on =
                    (leds & DP_DS3_LOCK_CAPS_MASK) != 0u ? 1u : 0u;
                s_vm.num_lock_on =
                    (leds & DP_DS3_LOCK_NUM_MASK) != 0u ? 1u : 0u;
                s_vm.scroll_lock_on =
                    (leds & DP_DS3_LOCK_SCROLL_MASK) != 0u ? 1u : 0u;
                s_vm.button_push_received =
                    platform_button_pressed() ? 1u : 0u;
                if (s_boot_seed != 0u) {
                    dp_ds3_set_seed(&s_vm, s_boot_seed);
                } else if (s_seed != 0u) {
                    dp_ds3_set_seed(&s_vm, s_seed);
                } else {
                    /* No seed.bin: generate a low-entropy session seed like
                     * the MK2 instead of reusing a fixed constant. */
                    dp_ds3_set_seed(&s_vm, app_entropy_seed());
                }
                /* The payload now owns the keyboard: stop the native OS
                 * detector so a payload that started in OFF/STORAGE mode is
                 * not disturbed by a late CapsLock probe after it switches
                 * to HID. $_OS was captured above. */
                dp_os_detect_suspend(&s_detector);
                s_button_event_pending = false;
                /* Reports that arrived during enumeration predate the payload;
                 * discard them so EXFIL starts from the live lock state. The
                 * latch is reset so a payload's own OS detection sees a clean
                 * "host replied to my LED report" state. */
                platform_usb_discard_lock_reports();
                platform_usb_reset_led_reply();
                s_vm_running = true;
                (void)dp_ds3_run(&s_vm);
                s_vm_running = false;
                /* A source read failed (short read, size change or card I/O
                 * error). The VM has already stopped and released keys;
                 * show the error indication and never continue the stream. */
                if (s_vm.io_error) {
                    app_error_led();
                }
                /* A card lost during the payload may already be back; give
                 * the final flush one chance to write. Do not poke the SD
                 * while the host owns it in an exported mode. */
                if (!platform_storage_ready() &&
                    s_attack_mode < DP_ATTACKMODE_STORAGE) {
                    (void)platform_storage_probe();
                }
                /* A partial reflection byte at STOP/end is zero-padded; the
                 * official end-of-stream marker is the host's ScrollLock. */
                dp_ds3_flush_reflection(&s_vm);
                app_loot_flush();
            } else {
                app_report();
                /* The file exists but cannot run as DS3: keep the error
                 * indication instead of falling through to idle green. Drop
                 * the stream flag first so the fallback may export the card;
                 * no reader can run after this point. */
                s_has_payload = false;
                s_payload_streamed = false;
                app_attackmode(DP_ATTACKMODE_STORAGE);
            }
        } else {
            app_report();
            /* MK2 fallback for a missing/invalid payload: expose the card so
             * the user can repair or replace it. */
            app_attackmode(DP_ATTACKMODE_STORAGE);
        }
        s_reported = true;
    }

    /* Service MSD OUT/IN transfers requested by the host. During a payload
     * this also happens from every platform_delay_ms tick. */
    platform_usb_task();

    /* Bounded hot-plug recovery: at most one probe per second while storage
     * is unavailable. A failed write is never retried and the card is never
     * formatted; the host owns filesystem repair. */
    app_storage_probe_tick();
    /* Retry a deferred loot batch after a hot-plug/probe recovery. */
    if (s_loot_len > 0u && s_attack_mode < DP_ATTACKMODE_STORAGE &&
        platform_storage_ready()) {
        app_loot_flush();
    }
    app_led_tick();

    /* The USB interrupt drives detection and injection. Keep the main loop
     * non-blocking; a WFI idle path can be added after hardware validation. */
}
