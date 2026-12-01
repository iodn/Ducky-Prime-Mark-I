#include "duckyprime/platform_usb.h"

#include <stddef.h>
#include <string.h>

#include "duckyprime/compile_assert.h"
#include "duckyprime/identity.h"
#include "duckyprime/platform_board.h"
#include "conf_usb.h"
#include "udd.h"
#include "udc.h"
#include "udi_hid_kbd.h"
#include "udi_msc.h"
#include "usb_protocol.h"

/* String capacities are shared with the DS3 identity parser. */
#define DP_USB_STRING_MAX DP_IDENTITY_MANUFACTURER_MAX
#define DP_USB_SERIAL_MAX DP_IDENTITY_SERIAL_MAX
#define DP_USB_STRING_DESC_MAX (2u + 2u * DP_USB_STRING_MAX)

/* USB attach / HID timing. Windows are in platform delay units; the default
 * timebase keeps one unit at 2 ms wall time to preserve validated behavior.
 * A healthy host configures within the first short window. A host/KVM
 * recovering from a disconnect or DFU jump needs about 12-14 s before it
 * accepts an edge, so the firmware keeps polling through a hold that covers
 * the recovery (a host that configures during it is not disconnected), then
 * issues one full stop/start edge after the recovery and waits a window
 * wider than the measured maximum. A second paced edge covers a host that
 * restarts its recovery. */
#define DP_USB_ATTACH_SETTLE_MS 100u
#define DP_USB_ATTACH_POLL_MS 50u
#define DP_USB_FIRST_WINDOW_UNITS 1500u     /* ~3 s real */
#define DP_USB_RECOVERY_HOLD_UNITS 6500u    /* ~13 s real; ~16 s total */
#define DP_USB_RECOVERY_WINDOW_UNITS 8500u  /* ~17 s real */
#define DP_USB_BOOT_SETTLE_MS 100u          /* port connect debounce only */
#define DP_HID_TAP_MS 8u

DP_COMPILE_ASSERT(usb_string_desc_fits_bLength,
                  DP_USB_STRING_DESC_MAX <= 255u);

static dp_os_detect_t *s_detector;
static volatile bool s_kbd_enabled;
static volatile bool s_msc_enabled;
static volatile bool s_led_reply_seen;

/* Lock-LED reports that changed state, for keystroke-reflection EXFIL. The
 * USB interrupt is the only producer; the main loop is the only consumer. */
#define DP_LOCK_RING_SIZE 16u
DP_COMPILE_ASSERT(lock_ring_fits_u8,
                  DP_LOCK_RING_SIZE >= 2u && DP_LOCK_RING_SIZE <= 256u);
static volatile uint8_t s_lock_ring[DP_LOCK_RING_SIZE];
static volatile uint8_t s_lock_head;
static volatile uint8_t s_lock_tail;
static volatile uint8_t s_lock_last;
static volatile bool s_lock_seen;
static volatile uint32_t s_now_ms;
static volatile uint8_t s_lock_state;
static volatile uint32_t s_storage_activity_ms;
/* Independent of the OS detector's phase: keeps counting configuration
 * descriptor requests for $_HOST_CONFIGURATION_REQUEST_COUNT. */
static volatile uint8_t s_config_requests;

/* Dynamic identity strings for UDC_GET_EXTRA_STRING(). The active copies are
 * only changed while the device is detached; requests in the USB interrupt
 * never observe a partly copied string. */
/* MK2 defaults from the official attack-mode documentation. */
static char s_manufacturer[DP_USB_STRING_MAX + 1u] =
    DP_IDENTITY_MANUFACTURER_DEFAULT;
static char s_product[DP_USB_STRING_MAX + 1u] =
    DP_IDENTITY_PRODUCT_DEFAULT;
static char s_serial[DP_USB_SERIAL_MAX + 1u] = DP_IDENTITY_SERIAL_DEFAULT;
static uint8_t s_string_desc[DP_USB_STRING_DESC_MAX];

static char s_pending_manufacturer[DP_USB_STRING_MAX + 1u];
static char s_pending_product[DP_USB_STRING_MAX + 1u];
static char s_pending_serial[DP_USB_SERIAL_MAX + 1u];
static uint16_t s_pending_vid;
static uint16_t s_pending_pid;
static bool s_pending_identity;

/* Last personality requested through ATTACKMODE. */
static volatile uint16_t s_applied_mode = DP_ATTACKMODE_HID;
/* True while a controlled stop/start or the paced attach owns the UDC; it
 * keeps platform_usb_task() and the VBUS callback out of the transition. */
static volatile bool s_mode_transition;
/* Mirrors whether udc_start() is currently in effect, so udc_stop() is only
 * called on a running stack (the ASF PBB clock refcount is not idempotent). */
static volatile bool s_udc_started;

/* Keys and modifier bits held by KEY_HOLD, released by KEY_RELEASE or the
 * RESET builtin. The ASF HID layer deduplicates keys but not modifier bits. */
static uint8_t s_held_keys[6];
static uint8_t s_held_key_count;
static uint8_t s_held_modifiers;

/* The host is ready only when it has configured the interfaces of the new
 * personality. A bare SETUP or SOF can arrive while a host port is still
 * recovering and does not prove the endpoints are enabled. */
static bool platform_usb_configured(uint16_t mode)
{
    if (mode == DP_ATTACKMODE_OFF) {
        return false;
    }
    if ((mode & 2u) != 0u && !s_msc_enabled) {
        return false;
    }
    if ((mode & 1u) != 0u && !s_kbd_enabled) {
        return false;
    }
    return true;
}

static void platform_usb_attach_now(void);

/* Create one full disconnect/reconnect edge. udc_stop() disables the USBB
 * pad and clock; udc_start() re-enables them and udc_attach() resets EP0.
 * This is the runtime-validated re-attach mechanism; a detach-only edge can
 * leave the peripheral unable to re-attach on this port. The PBB clock
 * reference is balanced by the s_udc_started guard. */
static void platform_usb_reconnect_edge(void)
{
    if (s_udc_started) {
        udc_stop();
        s_udc_started = false;
    }
    platform_delay_ms(DP_USB_ATTACH_SETTLE_MS);
    /* udc_stop() does not run the UDI disable callbacks on this stack. */
    s_kbd_enabled = false;
    s_msc_enabled = false;
    udc_start();
    s_udc_started = true;
    platform_usb_attach_now();
}

static bool platform_usb_wait_configured(uint16_t mode, uint16_t units)
{
    uint16_t waited;

    for (waited = 0u; waited < units &&
         !platform_usb_configured(mode); waited += DP_USB_ATTACH_POLL_MS) {
        platform_delay_ms(DP_USB_ATTACH_POLL_MS);
    }
    return platform_usb_configured(mode);
}

/* Attach and reset EP0, then drop any stale interface flags. udd_attach()
 * resets the device stack; the host cannot deliver SET_CONFIGURATION for
 * this personality in the few instructions after that reset, so the clear
 * only removes a pending/previous configuration, not a real one. */
static void platform_usb_attach_now(void)
{
    udc_attach();
    s_kbd_enabled = false;
    s_msc_enabled = false;
}

/* Attach and wait until the host configures the new personality. A healthy
 * host answers in the first short window. The recovery hold keeps polling
 * (never a blind delay), so a host that configures during it is preserved;
 * an edge is only issued after it. Success always means an interface is
 * actually configured, never a bare SETUP. The last attach is left in
 * place. */
static void platform_usb_attach_confirmed(uint16_t mode)
{
    if (mode == DP_ATTACKMODE_OFF) {
        udc_detach();
        return;
    }

    s_kbd_enabled = false;
    s_msc_enabled = false;
    platform_usb_attach_now();
    if (platform_usb_wait_configured(mode, DP_USB_FIRST_WINDOW_UNITS)) {
        return;
    }
    if (platform_usb_wait_configured(mode, DP_USB_RECOVERY_HOLD_UNITS)) {
        return;
    }
    platform_usb_reconnect_edge();
    if (platform_usb_wait_configured(mode, DP_USB_RECOVERY_WINDOW_UNITS)) {
        return;
    }
    platform_usb_reconnect_edge();
    (void)platform_usb_wait_configured(mode, DP_USB_RECOVERY_WINDOW_UNITS);
}

void platform_usb_init(void)
{
    /* Match the original firmware's model: read the card/payload in
     * app_init, then start USB. There is no protocol reason to defer the
     * attach; only the host port's short connect debounce matters. A fixed
     * multi-second settle was tried during bring-up but did not address the
     * real problem (this host/KVM needs ~12-14 s after a disconnect), so the
     * paced attach handles that instead of delaying every boot. */
    platform_delay_ms(DP_USB_BOOT_SETTLE_MS);
    /* Keep platform_usb_task() and the VBUS callback out of the UDC while
     * the paced attach owns it. */
    s_mode_transition = true;
    udc_start();
    s_udc_started = true;
    /* This product is bus-powered: VBUS is present whenever the firmware
     * runs. Attach explicitly for a non-OFF personality instead of relying
     * on a VBUS transition edge that may already have occurred while the
     * DFU bootloader was running. An initial ATTACKMODE OFF must stay
     * detached until the payload attaches it; force DETACH because a
     * bootloader that was itself attached can leave the reset value cleared
     * when dfu-programmer start jumps without a power-on reset. The helper
     * also detaches for mode 0. */
    platform_usb_attach_confirmed(s_applied_mode);
    s_mode_transition = false;
}

void platform_usb_set_os_detect(dp_os_detect_t *detector)
{
    s_detector = detector;
}

uint32_t platform_usb_now_ms(void)
{
    return s_now_ms;
}

bool platform_usb_kbd_enabled(void)
{
    return s_kbd_enabled;
}

bool platform_usb_msc_enabled(void)
{
    return s_msc_enabled;
}

uint8_t platform_usb_received_led_reply(void)
{
    return s_led_reply_seen ? 1u : 0u;
}

void platform_usb_reset_led_reply(void)
{
    s_led_reply_seen = false;
}

uint8_t platform_usb_config_requests(void)
{
    return s_config_requests;
}

void platform_usb_reset_config_requests(void)
{
    irqflags_t flags = cpu_irq_save();

    s_config_requests = 0u;
    cpu_irq_restore(flags);
}

bool platform_usb_next_lock_report(uint8_t *out)
{
    irqflags_t flags;

    if (out == NULL) {
        return false;
    }
    /* Cheap lock-free empty check: the ISR only advances head, so a stale
     * empty observation merely defers a just-queued report to the next poll.
     * The re-check below still runs under the interrupt mask. */
    if (s_lock_head == s_lock_tail) {
        return false;
    }
    /* The USB interrupt must not advance tail between the empty check and
     * the dequeue, or an entry could be read twice. */
    flags = cpu_irq_save();
    if (s_lock_tail == s_lock_head) {
        cpu_irq_restore(flags);
        return false;
    }
    *out = s_lock_ring[s_lock_tail];
    s_lock_tail = (uint8_t)((s_lock_tail + 1u) % DP_LOCK_RING_SIZE);
    cpu_irq_restore(flags);
    return true;
}

void platform_usb_discard_lock_reports(void)
{
    irqflags_t flags = cpu_irq_save();

    s_lock_tail = s_lock_head;
    cpu_irq_restore(flags);
}

void platform_usb_on_vbus(bool high)
{
    /* VBUS monitoring is compiled in, but this callback is deliberately a
     * no-op. Attach and detach are managed explicitly by platform_usb_init,
     * platform_usb_apply_attack_mode and the paced attach path; a VBUS
     * transition must not reset or detach an enumeration in progress. The
     * stock 2012 firmware compiled this callback out. */
    (void)high;
}

void platform_usb_on_sof(void)
{
    s_now_ms++;
    if (s_detector != NULL) {
        dp_os_detect_tick(s_detector, s_now_ms);
    }
}

void platform_usb_on_suspend(void)
{
}

void platform_usb_on_resume(void)
{
}

bool platform_usb_on_kbd_enable(void)
{
    /* ASF re-enumeration resets its HID report; drop our tracking too so a
     * later HOLD/tap does not think a key or modifier is still asserted. */
    s_held_key_count = 0u;
    s_held_modifiers = 0u;
    s_kbd_enabled = true;
    return true;
}

void platform_usb_on_kbd_disable(void)
{
    s_held_key_count = 0u;
    s_held_modifiers = 0u;
    s_kbd_enabled = false;
}

void platform_usb_on_led_report(uint8_t value)
{
    uint8_t next;

    s_led_reply_seen = true;
    s_lock_state = value;
    /* The first report must be queued even when it is 0x00: the host may have
     * started with a lock on and never reported it before this change. */
    if (!s_lock_seen || value != s_lock_last) {
        s_lock_seen = true;
        s_lock_last = value;
        next = (uint8_t)((s_lock_head + 1u) % DP_LOCK_RING_SIZE);
        if (next == s_lock_tail) {
            s_lock_tail = (uint8_t)((s_lock_tail + 1u) % DP_LOCK_RING_SIZE);
        }
        s_lock_ring[s_lock_head] = value;
        s_lock_head = next;
    }
    if (s_detector != NULL) {
        dp_os_detect_on_led_report(s_detector, value);
    }
}

uint8_t platform_usb_lock_state(void)
{
    return s_lock_state;
}

bool platform_usb_on_msc_enable(void)
{
    /* Enable the interface even when no card is present so the host's
     * SET_CONFIGURATION succeeds; TEST UNIT READY then reports NO_PRESENT. */
    s_msc_enabled = true;
    return true;
}

void platform_usb_on_msc_disable(void)
{
    s_msc_enabled = false;
}

void platform_usb_on_storage_activity(void)
{
    /* Called from the USB interrupt as well as the main loop. s_now_ms is
     * written only by the SOF handler, so this read is safe here; do not call
     * platform_now_ms(), whose cycle accumulator is not ISR-reentrant. */
    s_storage_activity_ms = s_now_ms;
}

uint32_t platform_usb_storage_activity_ms(void)
{
    return s_storage_activity_ms;
}

static void platform_usb_copy_string(char *dst, size_t capacity,
                                     const char *src)
{
    size_t i = 0u;

    if (src == NULL || src[0] == '\0') {
        return;
    }
    while (src[i] != '\0' && i + 1u < capacity) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

void platform_usb_set_identity(uint16_t vid, uint16_t pid, const char *man,
                               const char *prod, const char *serial)
{
    /* The VM stores $_CURRENT_VID/PID endian-swapped, like the compiler's
     * literal VID_/PID_ pool values. Zero IDs are invalid; strings still
     * update so a RESTORE_ATTACKMODE without SAVE cannot leave them stale. */
    s_pending_vid = DP_IDENTITY_BSWAP16(vid);
    s_pending_pid = DP_IDENTITY_BSWAP16(pid);
    memcpy(s_pending_manufacturer, s_manufacturer,
           sizeof(s_pending_manufacturer));
    memcpy(s_pending_product, s_product, sizeof(s_pending_product));
    memcpy(s_pending_serial, s_serial, sizeof(s_pending_serial));
    platform_usb_copy_string(s_pending_manufacturer,
                             sizeof(s_pending_manufacturer), man);
    platform_usb_copy_string(s_pending_product, sizeof(s_pending_product),
                             prod);
    if (serial != NULL) {
        s_pending_serial[0] = '\0';
        platform_usb_copy_string(s_pending_serial, sizeof(s_pending_serial),
                                 serial);
    }
    s_pending_identity = true;
}

/* Commit the pending identity. Only called while the USB device is detached,
 * so UDC_GET_EXTRA_STRING() cannot see a partly updated string. */
static void platform_usb_commit_identity(void)
{
    if (!s_pending_identity) {
        return;
    }
    memcpy(s_manufacturer, s_pending_manufacturer, sizeof(s_manufacturer));
    memcpy(s_product, s_pending_product, sizeof(s_product));
    memcpy(s_serial, s_pending_serial, sizeof(s_serial));
    if (s_pending_vid != 0u && s_pending_pid != 0u) {
        platform_usb_desc_set_identity(s_pending_vid, s_pending_pid,
                                       s_serial[0] != '\0');
    } else {
        /* Keep the last valid IDs but still advertise the new strings. */
        platform_usb_desc_set_serial(s_serial[0] != '\0');
    }
    s_pending_identity = false;
}

bool platform_usb_extra_string(void)
{
    const char *text;
    uint8_t string_index = (uint8_t)(udd_g_ctrlreq.req.wValue & 0xFFu);
    uint8_t length;
    uint8_t i;

    switch (string_index) {
    case 1u:
        text = s_manufacturer;
        break;
    case 2u:
        text = s_product;
        break;
    case 3u:
        text = s_serial;
        break;
    default:
        return false;
    }

    length = (uint8_t)strlen(text);
    if (length > DP_USB_STRING_MAX) {
        length = DP_USB_STRING_MAX;
    }
    s_string_desc[0] = (uint8_t)(2u + 2u * length);
    s_string_desc[1] = USB_DT_STRING;
    for (i = 0u; i < length; i++) {
        s_string_desc[2u + 2u * i] = (uint8_t)text[i];
        s_string_desc[3u + 2u * i] = 0u;
    }
    udd_set_setup_payload(s_string_desc, s_string_desc[0]);
    return true;
}

void platform_usb_task(void)
{
    if (!s_udc_started || s_mode_transition) {
        return;
    }
    if (s_applied_mode == DP_ATTACKMODE_STORAGE ||
        s_applied_mode == DP_ATTACKMODE_COMBO) {
        (void)udi_msc_process_trans();
    }
}

void platform_usb_set_initial_identity(uint16_t vid, uint16_t pid,
                                       const char *man, const char *prod,
                                       const char *serial)
{
    /* Safe before udc_start(): no USB interrupt can observe a torn string. */
    platform_usb_set_identity(vid, pid, man, prod, serial);
    platform_usb_commit_identity();
}

void platform_usb_set_initial_mode(uint16_t mode)
{
    if (mode > DP_ATTACKMODE_COMBO) {
        mode = DP_ATTACKMODE_HID;
    }
    s_applied_mode = mode;
    platform_usb_desc_select(mode);
}

void platform_usb_apply_attack_mode(uint16_t mode)
{
    if (mode > DP_ATTACKMODE_COMBO) {
        mode = DP_ATTACKMODE_HID;
    }

    /* Never leave a held key across re-enumeration. A full UDC stop/start
     * re-initializes the USBB clock and pads like power-on; detaching only
     * the pull-up left the peripheral unable to re-attach on this port. */
    s_mode_transition = true;
    platform_hid_release_all();
    s_kbd_enabled = false;
    /* udc_stop() does not run the UDI disable callbacks on this stack; clear
     * the interface flags so OFF never reports stale storage/keyboard state. */
    s_msc_enabled = false;
    /* udc_stop() disables the USBB PBB module through the ASF clock
     * refcount. Calling it again on an already stopped stack, as a runtime
     * ATTACKMODE OFF followed by HID/STORAGE does, decrements that uint8_t
     * count past zero; the next udc_start() then skips re-enabling the
     * bridge and the first USBB register access hangs. Stop only a running
     * stack. */
    if (s_udc_started) {
        udc_stop();
        s_udc_started = false;
    }
    platform_delay_ms(DP_USB_ATTACH_SETTLE_MS);
    /* A pending USB interrupt can still deliver SET_CONFIGURATION between the
     * clear above and udc_stop(). Clear again while the UDC is stopped so the
     * new personality can only be confirmed by its own traffic. */
    s_kbd_enabled = false;
    s_msc_enabled = false;

    platform_usb_commit_identity();
    platform_usb_desc_select(mode);
    s_applied_mode = mode;

    if (mode == DP_ATTACKMODE_OFF) {
        s_mode_transition = false;
        return;
    }
    udc_start();
    s_udc_started = true;
    platform_usb_attach_confirmed(mode);
    s_mode_transition = false;
}

void platform_usb_on_setup(uint8_t bm_request_type, uint8_t b_request,
                           uint16_t w_value, uint16_t w_index,
                           uint16_t w_length)
{
    dp_usb_setup_t ev;

    /* Count host configuration requests independently of the detector phase,
     * so $_HOST_CONFIGURATION_REQUEST_COUNT stays live during a payload and
     * after the official OS_DETECTION extension resets it. */
    if ((bm_request_type & 0x80u) != 0u &&
        (bm_request_type & 0x60u) == 0u && b_request == 6u) {
        uint8_t descriptor_type = (uint8_t)(w_value >> 8);
        uint8_t descriptor_index = (uint8_t)w_value;

        if (descriptor_type == 2u ||
            (descriptor_type == 3u && descriptor_index == 0xEEu)) {
            if (s_config_requests < 0xFFu) {
                s_config_requests++;
            }
        }
    }

    if (s_detector == NULL) {
        return;
    }
    /* udd_g_ctrlreq.req fields are already converted to host byte order by
     * usbb_device.c (le16_to_cpu). Do not swap them again. */
    ev.bm_request_type = bm_request_type;
    ev.b_request = b_request;
    ev.w_value = w_value;
    ev.w_index = w_index;
    ev.w_length = w_length;
    ev.now_ms = s_now_ms;
    dp_os_detect_on_setup(s_detector, &ev);
}

void platform_usb_on_remotewakeup_enable(void)
{
}

void platform_usb_on_remotewakeup_disable(void)
{
}

static bool platform_key_is_held(uint8_t keycode)
{
    uint8_t i;

    for (i = 0u; i < s_held_key_count; i++) {
        if (s_held_keys[i] == keycode) {
            return true;
        }
    }
    return false;
}

void platform_hid_key_down(uint8_t keycode)
{
    irqflags_t flags;

    if (keycode == 0u) {
        return;
    }
    /* The USB interrupt may reset the tracking arrays on re-enumeration. */
    flags = cpu_irq_save();
    if (!platform_key_is_held(keycode) && udi_hid_kbd_down(keycode) &&
        s_held_key_count < (uint8_t)sizeof(s_held_keys)) {
        s_held_keys[s_held_key_count] = keycode;
        s_held_key_count++;
    }
    cpu_irq_restore(flags);
}

void platform_hid_key_up(uint8_t keycode)
{
    irqflags_t flags;
    uint8_t i;

    if (keycode == 0u) {
        return;
    }
    flags = cpu_irq_save();
    udi_hid_kbd_up(keycode);
    for (i = 0u; i < s_held_key_count; i++) {
        if (s_held_keys[i] == keycode) {
            s_held_keys[i] = s_held_keys[s_held_key_count - 1u];
            s_held_key_count--;
            break;
        }
    }
    cpu_irq_restore(flags);
}

void platform_hid_modifier_down(uint8_t modifier)
{
    irqflags_t flags;

    if (modifier == 0u) {
        return;
    }
    flags = cpu_irq_save();
    udi_hid_kbd_modifier_down(modifier);
    s_held_modifiers |= modifier;
    cpu_irq_restore(flags);
}

void platform_hid_modifier_up(uint8_t modifier)
{
    irqflags_t flags;

    if (modifier == 0u) {
        return;
    }
    flags = cpu_irq_save();
    udi_hid_kbd_modifier_up(modifier);
    s_held_modifiers &= (uint8_t)~modifier;
    if (modifier == 0xFFu) {
        s_held_modifiers = 0u;
    }
    cpu_irq_restore(flags);
}

void platform_hid_send_key(uint8_t modifier, uint8_t keycode)
{
    uint8_t extra;
    bool held;

    if (modifier == 0u && keycode == 0u) {
        return;
    }

    /* Merge this tap with keys/modifiers already held by HOLD or the
     * low-level KEY_DOWN/MOD_DOWN commands. A tap must not release a held
     * modifier or a held key. */
    extra = (uint8_t)(modifier & (uint8_t)~s_held_modifiers);
    held = keycode != 0u && platform_key_is_held(keycode);

    if (extra != 0u) {
        platform_hid_modifier_down(extra);
    }
    if (keycode != 0u && !held) {
        platform_hid_key_down(keycode);
    }
    platform_delay_ms(DP_HID_TAP_MS);
    if (keycode != 0u && !held) {
        platform_hid_key_up(keycode);
    }
    if (extra != 0u) {
        platform_hid_modifier_up(extra);
    }
    platform_delay_ms(DP_HID_TAP_MS);
}

void platform_hid_key_hold(uint8_t modifier, uint8_t keycode)
{
    platform_hid_modifier_down(modifier);
    platform_hid_key_down(keycode);
}

void platform_hid_key_release(uint8_t modifier, uint8_t keycode)
{
    platform_hid_key_up(keycode);
    platform_hid_modifier_up(modifier);
}

void platform_hid_release_all(void)
{
    uint16_t key;

    /* KEY_DOWN does not necessarily leave an entry in s_held_keys after an
     * ASF report-full condition, so walk every usage and let the ASF up path
     * remove whatever is actually in the report. */
    for (key = 1u; key <= 0xFFu; key++) {
        platform_hid_key_up((uint8_t)key);
    }
    s_held_key_count = 0u;
    platform_hid_modifier_up(0xFFu);
    s_held_modifiers = 0u;
}

void platform_hid_type_text(const char *text)
{
    bool last_was_cr = false;

    if (text == NULL) {
        return;
    }

    while (*text != '\0') {
        char c = *text++;
        uint8_t key = 0;
        uint8_t mod = 0;

        if (c == '\n' && last_was_cr) {
            last_was_cr = false;
            continue;
        }
        last_was_cr = (c == '\r');

        if (c >= 'A' && c <= 'Z') {
            key = (uint8_t)(0x04u + (c - 'A'));
            mod = 0x02u;
        } else if (c >= 'a' && c <= 'z') {
            key = (uint8_t)(0x04u + (c - 'a'));
        } else if (c >= '1' && c <= '9') {
            key = (uint8_t)(0x1Eu + (c - '1'));
        } else if (c == '0') {
            key = 0x27u;
        } else {
            switch (c) {
            case ' ':
                key = 0x2Cu;
                break;
            case '\r':
            case '\n':
                key = 0x28u;
                break;
            case '-':
                key = 0x2Du;
                break;
            case '=':
                key = 0x2Eu;
                break;
            case '_':
                key = 0x2Du;
                mod = 0x02u;
                break;
            case ':':
                key = 0x33u;
                mod = 0x02u;
                break;
            case ';':
                key = 0x33u;
                break;
            case '.':
                key = 0x37u;
                break;
            case ',':
                key = 0x36u;
                break;
            case '/':
                key = 0x38u;
                break;
            default:
                continue;
            }
        }

        if (key != 0u) {
            platform_hid_send_key(mod, key);
        }
    }
}
