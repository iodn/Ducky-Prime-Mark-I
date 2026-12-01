/**
 * \file
 * \brief DuckyPrime USB device configuration (AT32UC3B v1, ASF UDC/UDI).
 *
 * The ASF stack is a platform implementation detail. All application-visible
 * events are routed to duckyprime/platform_usb.h.
 */
#ifndef _CONF_USB_H_
#define _CONF_USB_H_

#include "compiler.h"
#include "usb_protocol.h"
#include "duckyprime/identity.h"

/* ---- Device identity --------------------------------------------------- */
/* Atmel reference VID/PID used by the original v1 firmware. This project
 * does not own a USB vendor ID; replace these for a production build.
 * The shared defaults live in duckyprime/identity.h so the DS3 ATTACKMODE
 * fallback and the static descriptor cannot drift. Runtime ATTACKMODE
 * changes overwrite the RAM descriptor. */
#define USB_DEVICE_VENDOR_ID        DP_USB_VID_DEFAULT
#define USB_DEVICE_PRODUCT_ID       DP_USB_PID_DEFAULT_HID
#define USB_DEVICE_MAJOR_VERSION    0
#define USB_DEVICE_MINOR_VERSION    1
#define USB_DEVICE_POWER            100
#define USB_DEVICE_ATTR             USB_CONFIG_ATTR_BUS_POWERED

/* The static USB_DEVICE_*_NAME macros are deliberately not defined: the
 * strings are built at runtime by platform_usb_extra_string() so ATTACKMODE
 * can change them. */

/* ---- Composite device -------------------------------------------------- */
/* HID IN EP1, MSC IN EP2, MSC OUT EP3. Interface numbers are per mode in
 * platform_usb_desc.c. */
#define USB_DEVICE_MAX_EP           3

/* ---- Mass storage interface -------------------------------------------- */
#define UDI_MSC_GLOBAL_VENDOR_ID    'D', 'u', 'c', 'k', 'y', 'P', 'r', 'i'
#define UDI_MSC_GLOBAL_PRODUCT_VERSION '1', '.', '0', '0'
#define UDI_MSC_ENABLE_EXT()        platform_usb_on_msc_enable()
#define UDI_MSC_DISABLE_EXT()       platform_usb_on_msc_disable()
#define UDI_MSC_NOTIFY_TRANS_EXT()  platform_usb_on_storage_activity()
#define UDI_MSC_EP_IN               (2 | USB_EP_DIR_IN)
#define UDI_MSC_EP_OUT              (3 | USB_EP_DIR_OUT)
#define UDI_MSC_IFACE_NUMBER        1

/* Dynamic string descriptors 1..3. */
#define UDC_GET_EXTRA_STRING()      platform_usb_extra_string()

/* ---- UDC callbacks ----------------------------------------------------- */
#define UDC_VBUS_EVENT(b_vbus_high)  platform_usb_on_vbus(b_vbus_high)
#define UDC_SOF_EVENT()              platform_usb_on_sof()
#define UDC_SUSPEND_EVENT()          platform_usb_on_suspend()
#define UDC_RESUME_EVENT()           platform_usb_on_resume()
#define UDC_REMOTEWAKEUP_ENABLE()    platform_usb_on_remotewakeup_enable()
#define UDC_REMOTEWAKEUP_DISABLE()   platform_usb_on_remotewakeup_disable()

/* Observe every SETUP packet before UDC/UDI dispatch. This is the only
 * addition to the vendored ASF USB stack (see THIRD_PARTY.md). */
#define USB_DEVICE_SETUP_OBSERVER(req) \
    platform_usb_on_setup((req)->bmRequestType, (req)->bRequest, \
                          (req)->wValue, (req)->wIndex, (req)->wLength)

/* ---- HID keyboard interface ------------------------------------------- */
#define UDI_HID_KBD_ENABLE_EXT()    platform_usb_on_kbd_enable()
#define UDI_HID_KBD_DISABLE_EXT()   platform_usb_on_kbd_disable()
#define UDI_HID_KBD_CHANGE_LED(v)   platform_usb_on_led_report(v)

/* The includes of classes and other headers must be at the end of this file
 * to avoid compile errors. */
#include "udi_hid_kbd_conf.h"
#include "udi_msc.h"
#include "duckyprime/platform_usb.h"

#endif /* _CONF_USB_H_ */
