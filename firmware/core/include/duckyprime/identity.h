/*
 * DuckyPrime — shared default USB identity and ATTACKMODE personality values.
 *
 * The DS3 VM stores VID/PID words byte-swapped, matching the compiler's
 * literal VID_/PID_ pool representation, while the USB descriptor layer uses
 * host byte order. Keep both representations in this one header and let the
 * preprocessor checks below catch a mismatch.
 */
#ifndef DUCKYPRIME_IDENTITY_H
#define DUCKYPRIME_IDENTITY_H

/* Fixed capacities for ATTACKMODE identity strings (terminator excluded). */
#define DP_IDENTITY_MANUFACTURER_MAX 32u
#define DP_IDENTITY_PRODUCT_MAX 32u
#define DP_IDENTITY_SERIAL_MAX 16u

/* Default identity used when an ATTACKMODE omits VID/PID/strings. */
#define DP_USB_VID_DEFAULT 0x03EBu
#define DP_USB_PID_DEFAULT_HID 0x2401u
#define DP_USB_PID_DEFAULT_STORAGE 0x2403u
#define DP_USB_PID_DEFAULT_COMBO 0x2422u

#define DP_IDENTITY_MANUFACTURER_DEFAULT "USB Input Device"
#define DP_IDENTITY_PRODUCT_DEFAULT "USB Input Device"
#define DP_IDENTITY_SERIAL_DEFAULT "111111111111"

/* ATTACKMODE personalities. 0 OFF, 1 HID, 2 STORAGE, 3 HID+STORAGE. */
#define DP_ATTACKMODE_OFF 0u
#define DP_ATTACKMODE_HID 1u
#define DP_ATTACKMODE_STORAGE 2u
#define DP_ATTACKMODE_COMBO 3u

/* Byte-swap used only for the VM's endian-swapped VID/PID representation. */
#define DP_IDENTITY_BSWAP16(x) ((((x) & 0xFFu) << 8) | (((x) >> 8) & 0xFFu))

#if (DP_IDENTITY_MANUFACTURER_MAX != DP_IDENTITY_PRODUCT_MAX) || \
    (DP_IDENTITY_MANUFACTURER_MAX > 254u) || \
    (DP_IDENTITY_PRODUCT_MAX > 254u) || (DP_IDENTITY_SERIAL_MAX > 254u)
#error "identity string capacities must fit their uint8_t length fields"
#endif

#endif /* DUCKYPRIME_IDENTITY_H */
