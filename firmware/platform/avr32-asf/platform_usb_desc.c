/*
 * DuckyPrime — composite USB descriptors for the AT32UC3B v1.
 *
 * Three configuration sets share one device descriptor:
 *   1 HID only        interface 0, EP1 IN
 *   2 STORAGE only    interface 0, EP2 IN / EP3 OUT
 *   3 HID + STORAGE   interface 0 = HID, interface 1 = MSC
 *
 * The descriptor structures live in RAM (UDC_DESC_STORAGE is empty on this
 * ASF port), so ATTACKMODE can change VID/PID and the active configuration
 * before the device is re-attached.
 */

#include "duckyprime/compile_assert.h"

#include "conf_usb.h"
#include "udd.h"
#include "udc_desc.h"
#include "udi_hid.h"
#include "udi_hid_kbd.h"
#include "udi_msc.h"
#include "usb_protocol_msc.h"

/* USB wire formats are fixed by the specification; the packed AVR32 structs
 * must keep their advertised bLength values. */
DP_COMPILE_ASSERT(usb_device_desc_wire_size,
                  sizeof(usb_dev_desc_t) == 18u);
DP_COMPILE_ASSERT(usb_config_desc_wire_size,
                  sizeof(usb_conf_desc_t) == 9u);
DP_COMPILE_ASSERT(usb_iface_desc_wire_size,
                  sizeof(usb_iface_desc_t) == 9u);
DP_COMPILE_ASSERT(usb_endpoint_desc_wire_size,
                  sizeof(usb_ep_desc_t) == 7u);
DP_COMPILE_ASSERT(usb_ep0_max_packet_valid,
                  USB_DEVICE_EP_CTRL_SIZE == 8u ||
                  USB_DEVICE_EP_CTRL_SIZE == 16u ||
                  USB_DEVICE_EP_CTRL_SIZE == 32u ||
                  USB_DEVICE_EP_CTRL_SIZE == 64u);

/* Device descriptor. String indexes always point at the dynamic strings in
 * platform_usb.c; the serial index is cleared at runtime when empty. */
COMPILER_WORD_ALIGNED
UDC_DESC_STORAGE usb_dev_desc_t udc_device_desc = {
	.bLength                   = sizeof(usb_dev_desc_t),
	.bDescriptorType           = USB_DT_DEVICE,
	.bcdUSB                    = LE16(USB_V2_0),
	.bDeviceClass              = 0,
	.bDeviceSubClass           = 0,
	.bDeviceProtocol           = 0,
	.bMaxPacketSize0           = USB_DEVICE_EP_CTRL_SIZE,
	.idVendor                  = LE16(USB_DEVICE_VENDOR_ID),
	.idProduct                 = LE16(USB_DEVICE_PRODUCT_ID),
	.bcdDevice                 = LE16((USB_DEVICE_MAJOR_VERSION << 8)
	                                  | USB_DEVICE_MINOR_VERSION),
	.iManufacturer             = 1,
	.iProduct                  = 2,
	.iSerialNumber             = 3,
	.bNumConfigurations        = 1
};

/* MSC interface descriptor with a caller-chosen interface number. */
#define DP_MSC_DESC(iface_number) { \
	.iface.bLength             = sizeof(usb_iface_desc_t), \
	.iface.bDescriptorType     = USB_DT_INTERFACE, \
	.iface.bInterfaceNumber    = (iface_number), \
	.iface.bAlternateSetting   = 0, \
	.iface.bNumEndpoints       = 2, \
	.iface.bInterfaceClass     = MSC_CLASS, \
	.iface.bInterfaceSubClass  = MSC_SUBCLASS_TRANSPARENT, \
	.iface.bInterfaceProtocol  = MSC_PROTOCOL_BULK, \
	.iface.iInterface          = UDI_MSC_STRING_ID, \
	.ep_in.bLength             = sizeof(usb_ep_desc_t), \
	.ep_in.bDescriptorType     = USB_DT_ENDPOINT, \
	.ep_in.bEndpointAddress    = UDI_MSC_EP_IN, \
	.ep_in.bmAttributes        = USB_EP_TYPE_BULK, \
	.ep_in.wMaxPacketSize      = LE16(UDI_MSC_EPS_SIZE_FS), \
	.ep_in.bInterval           = 0, \
	.ep_out.bLength            = sizeof(usb_ep_desc_t), \
	.ep_out.bDescriptorType    = USB_DT_ENDPOINT, \
	.ep_out.bEndpointAddress   = UDI_MSC_EP_OUT, \
	.ep_out.bmAttributes       = USB_EP_TYPE_BULK, \
	.ep_out.wMaxPacketSize     = LE16(UDI_MSC_EPS_SIZE_FS), \
	.ep_out.bInterval          = 0 }

COMPILER_PACK_SET(1);
typedef struct {
	usb_conf_desc_t conf;
	udi_hid_kbd_desc_t hid;
} dp_desc_hid_t;

typedef struct {
	usb_conf_desc_t conf;
	udi_msc_desc_t msc;
} dp_desc_msc_t;

typedef struct {
	usb_conf_desc_t conf;
	udi_hid_kbd_desc_t hid;
	udi_msc_desc_t msc;
} dp_desc_combo_t;
COMPILER_PACK_RESET();

#define DP_CONF_HID { \
	.bLength             = sizeof(usb_conf_desc_t), \
	.bDescriptorType     = USB_DT_CONFIGURATION, \
	.wTotalLength        = LE16(sizeof(dp_desc_hid_t)), \
	.bNumInterfaces      = 1, \
	.bConfigurationValue = 1, \
	.iConfiguration      = 0, \
	.bmAttributes        = USB_CONFIG_ATTR_MUST_SET | USB_DEVICE_ATTR, \
	.bMaxPower           = USB_CONFIG_MAX_POWER(USB_DEVICE_POWER) }

#define DP_CONF_MSC { \
	.bLength             = sizeof(usb_conf_desc_t), \
	.bDescriptorType     = USB_DT_CONFIGURATION, \
	.wTotalLength        = LE16(sizeof(dp_desc_msc_t)), \
	.bNumInterfaces      = 1, \
	.bConfigurationValue = 1, \
	.iConfiguration      = 0, \
	.bmAttributes        = USB_CONFIG_ATTR_MUST_SET | USB_DEVICE_ATTR, \
	.bMaxPower           = USB_CONFIG_MAX_POWER(USB_DEVICE_POWER) }

#define DP_CONF_COMBO { \
	.bLength             = sizeof(usb_conf_desc_t), \
	.bDescriptorType     = USB_DT_CONFIGURATION, \
	.wTotalLength        = LE16(sizeof(dp_desc_combo_t)), \
	.bNumInterfaces      = 2, \
	.bConfigurationValue = 1, \
	.iConfiguration      = 0, \
	.bmAttributes        = USB_CONFIG_ATTR_MUST_SET | USB_DEVICE_ATTR, \
	.bMaxPower           = USB_CONFIG_MAX_POWER(USB_DEVICE_POWER) }

/* HID interface is 0 in both HID-only and composite; MSC is 0 in
 * storage-only and 1 in composite. */
COMPILER_WORD_ALIGNED
UDC_DESC_STORAGE dp_desc_hid_t dp_desc_hid = {
	.conf = DP_CONF_HID,
	.hid = UDI_HID_KBD_DESC,
};

COMPILER_WORD_ALIGNED
UDC_DESC_STORAGE dp_desc_msc_t dp_desc_msc = {
	.conf = DP_CONF_MSC,
	.msc = DP_MSC_DESC(0),
};

COMPILER_WORD_ALIGNED
UDC_DESC_STORAGE dp_desc_combo_t dp_desc_combo = {
	.conf = DP_CONF_COMBO,
	.hid = UDI_HID_KBD_DESC,
	.msc = DP_MSC_DESC(1),
};

UDC_DESC_STORAGE udi_api_t *dp_apis_hid[1] = {
	&udi_api_hid_kbd,
};

UDC_DESC_STORAGE udi_api_t *dp_apis_msc[1] = {
	&udi_api_msc,
};

UDC_DESC_STORAGE udi_api_t *dp_apis_combo[2] = {
	&udi_api_hid_kbd,
	&udi_api_msc,
};

UDC_DESC_STORAGE udc_config_speed_t dp_cfg_hid[1] = {{
	.desc = (usb_conf_desc_t UDC_DESC_STORAGE *)&dp_desc_hid,
	.udi_apis = dp_apis_hid,
}};

UDC_DESC_STORAGE udc_config_speed_t dp_cfg_msc[1] = {{
	.desc = (usb_conf_desc_t UDC_DESC_STORAGE *)&dp_desc_msc,
	.udi_apis = dp_apis_msc,
}};

UDC_DESC_STORAGE udc_config_speed_t dp_cfg_combo[1] = {{
	.desc = (usb_conf_desc_t UDC_DESC_STORAGE *)&dp_desc_combo,
	.udi_apis = dp_apis_combo,
}};

UDC_DESC_STORAGE udc_config_t udc_config = {
	.confdev_lsfs = &udc_device_desc,
	.conf_lsfs = dp_cfg_hid,
};

void platform_usb_desc_select(uint16_t mode)
{
	switch (mode) {
	case DP_ATTACKMODE_STORAGE:
		udc_config.conf_lsfs = dp_cfg_msc;
		break;
	case DP_ATTACKMODE_COMBO:
		udc_config.conf_lsfs = dp_cfg_combo;
		break;
	case DP_ATTACKMODE_HID:
	default:
		udc_config.conf_lsfs = dp_cfg_hid;
		break;
	}
}

void platform_usb_desc_set_identity(uint16_t vid, uint16_t pid,
                                    bool serial_present)
{
	udc_device_desc.idVendor = CPU_TO_LE16(vid);
	udc_device_desc.idProduct = CPU_TO_LE16(pid);
	udc_device_desc.iSerialNumber = serial_present ? 3u : 0u;
}

void platform_usb_desc_set_serial(bool serial_present)
{
	udc_device_desc.iSerialNumber = serial_present ? 3u : 0u;
}
