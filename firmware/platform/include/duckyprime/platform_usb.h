/*
 * DuckyPrime — platform USB interface (AT32UC3B/ASF implementation).
 *
 * The ASF USB stack calls these hooks from conf_usb.h. The platform converts
 * ASF types/time into the portable core's normalized events.
 */
#ifndef DUCKYPRIME_PLATFORM_USB_H
#define DUCKYPRIME_PLATFORM_USB_H

#include <stdbool.h>
#include <stdint.h>

#include "duckyprime/os_detect.h"

#ifdef __cplusplus
extern "C" {
#endif

void platform_usb_init(void);
void platform_usb_set_os_detect(dp_os_detect_t *detector);

uint32_t platform_usb_now_ms(void);
bool platform_usb_kbd_enabled(void);
bool platform_usb_msc_enabled(void);
uint8_t platform_usb_received_led_reply(void);

/* Clear the received-lock-LED latch so payload-visible
 * $_RECEIVED_HOST_LOCK_LED_REPLY describes reports seen during payload
 * execution, not the firmware's own detection probe. */
void platform_usb_reset_led_reply(void);

/* Live count of host configuration-descriptor and MS-OS 0xEE string requests
 * since boot or the last reset; used by $_HOST_CONFIGURATION_REQUEST_COUNT
 * and the official OS_DETECTION extension. */
uint8_t platform_usb_config_requests(void);
void platform_usb_reset_config_requests(void);

/* Dequeue one changed lock-LED report (lock-state byte). Returns false when
 * no change is pending. Used for keystroke-reflection EXFIL. */
bool platform_usb_next_lock_report(uint8_t *out);

/* Drop queued lock-LED reports without encoding them (EXFIL just enabled). */
void platform_usb_discard_lock_reports(void);

/* Hooks referenced from conf_usb.h. */
void platform_usb_on_vbus(bool high);
void platform_usb_on_sof(void);
void platform_usb_on_suspend(void);
void platform_usb_on_resume(void);
bool platform_usb_on_kbd_enable(void);
void platform_usb_on_kbd_disable(void);
void platform_usb_on_led_report(uint8_t value);
void platform_usb_on_setup(uint8_t bm_request_type, uint8_t b_request,
                           uint16_t w_value, uint16_t w_index,
                           uint16_t w_length);
void platform_usb_on_remotewakeup_enable(void);
void platform_usb_on_remotewakeup_disable(void);

/* HID primitives used by the core probe and the milestone-1 report. */
void platform_hid_key_down(uint8_t keycode);
void platform_hid_key_up(uint8_t keycode);
void platform_hid_modifier_down(uint8_t modifier);
void platform_hid_modifier_up(uint8_t modifier);
void platform_hid_send_key(uint8_t modifier, uint8_t keycode);
void platform_hid_type_text(const char *text);

/* DuckyScript 3.0 KEY_HOLD / KEY_RELEASE / RESET. Modifier is the HID
 * modifier bit mask (0x01..0x08); keycode is the HID usage ID. */
void platform_hid_key_hold(uint8_t modifier, uint8_t keycode);
void platform_hid_key_release(uint8_t modifier, uint8_t keycode);
void platform_hid_release_all(void);

/* Last keyboard LED output report received from the host. Bit 0 NumLock,
 * bit 1 CapsLock, bit 2 ScrollLock. */
uint8_t platform_usb_lock_state(void);

/* Select the USB personality: 0 OFF, 1 HID, 2 STORAGE, 3 HID+STORAGE.
 * The implementation re-enumerates when the mode actually changes. */
void platform_usb_apply_attack_mode(uint16_t mode);

/* Select the USB configuration before udc_start() so the first enumeration
 * already uses it (no runtime re-attach). */
void platform_usb_set_initial_mode(uint16_t mode);

/* Apply the first ATTACKMODE's identity before udc_start(). */
void platform_usb_set_initial_identity(uint16_t vid, uint16_t pid,
                                       const char *man, const char *prod,
                                       const char *serial);

/* Apply the ATTACKMODE identity. vid/pid use the VM's documented swapped
 * representation; the implementation converts them for the descriptor.
 * NULL or empty strings keep the current value. */
void platform_usb_set_identity(uint16_t vid, uint16_t pid, const char *man,
                               const char *prod, const char *serial);

/* Called from the main loop and from long delays so a pending MSC transfer
 * makes progress while the VM is typing or sleeping. */
void platform_usb_task(void);

/* Storage-activity timestamp for WAIT_FOR_STORAGE_* (milliseconds). */
uint32_t platform_usb_storage_activity_ms(void);

/* Hooks used by the ASF MSC class and the UDC string request path. */
bool platform_usb_on_msc_enable(void);
void platform_usb_on_msc_disable(void);
void platform_usb_on_storage_activity(void);
bool platform_usb_extra_string(void);
void platform_usb_desc_select(uint16_t mode);
void platform_usb_desc_set_identity(uint16_t vid, uint16_t pid,
                                    bool serial_present);
void platform_usb_desc_set_serial(bool serial_present);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_PLATFORM_USB_H */
