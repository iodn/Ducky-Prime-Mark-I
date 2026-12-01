/*
 * DuckyPrime — milestone-1 test report.
 *
 * Produces a plain ASCII line that the device types into the focused host
 * window, e.g.:
 *
 *     DUCKYPRIME OS WINDOWS CFG 4
 *
 * Only A-Z, space, digits and CR/LF are used so the line is typeable with the
 * standard US HID keymap regardless of punctuation layout.
 */
#ifndef DUCKYPRIME_REPORT_H
#define DUCKYPRIME_REPORT_H

#include <stddef.h>
#include <stdint.h>

#include "duckyprime/os.h"
#include "duckyprime/os_detect.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Format the report into buf. Always NUL-terminates when cap > 0.
 * Returns the number of characters written (excluding NUL). */
size_t dp_report_format(char *buf, size_t cap, dp_os_t os,
                        uint8_t config_requests, dp_os_source_t source);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_REPORT_H */
