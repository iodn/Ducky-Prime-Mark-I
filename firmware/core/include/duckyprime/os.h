/*
 * DuckyPrime — host OS model.
 *
 * The core is platform-independent: no ASF, no AVR32 headers, no I/O.
 * It is compiled both for the AT32UC3B firmware and for host unit tests.
 */
#ifndef DUCKYPRIME_OS_H
#define DUCKYPRIME_OS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DP_OS_UNKNOWN = 0,
    DP_OS_WINDOWS,
    DP_OS_MACOS,
    DP_OS_LINUX,
    DP_OS_ANDROID,
    DP_OS_IOS,
    /* Matches the official OS_DETECTION extension's CHROMEOS constant and
     * the compiler's $_OS value 6. The native pre-payload detector never
     * returns it: ChromeOS's documented advanced branch needs a second
     * enumeration plus NumLock/ScrollLock LED tests, which this detector
     * cannot initiate. The value exists so the extension's write to $_OS,
     * dp_os_name()/dp_os_from_name() and reports agree end to end. */
    DP_OS_CHROMEOS
} dp_os_t;

/* Human-readable upper-case name, e.g. "WINDOWS". Never NULL. */
const char *dp_os_name(dp_os_t os);

/* LED blink code used by the milestone-1 test build:
 * 1=Windows, 2=macOS, 3=Linux, 4=Android, 5=iOS, 6=ChromeOS (extension-only;
 * the native detector never returns DP_OS_CHROMEOS), 9=unknown. */
uint8_t dp_os_led_code(dp_os_t os);

/* Parse a name produced by dp_os_name(). Returns false if unknown. */
bool dp_os_from_name(const char *name, dp_os_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_OS_H */
