#include "duckyprime/os.h"

#include <string.h>

typedef struct {
    dp_os_t os;
    const char *name;
    uint8_t led_code;
} dp_os_entry_t;

static const dp_os_entry_t dp_os_table[] = {
    {DP_OS_UNKNOWN, "UNKNOWN", 9},
    {DP_OS_WINDOWS, "WINDOWS", 1},
    {DP_OS_MACOS, "MACOS", 2},
    {DP_OS_LINUX, "LINUX", 3},
    {DP_OS_ANDROID, "ANDROID", 4},
    {DP_OS_IOS, "IOS", 5},
    /* Extension-only result; see os.h. Blink code follows the numeric value
     * of the compiler's $_OS constant (6). */
    {DP_OS_CHROMEOS, "CHROMEOS", 6},
};

const char *dp_os_name(dp_os_t os)
{
    size_t i;

    for (i = 0; i < sizeof(dp_os_table) / sizeof(dp_os_table[0]); i++) {
        if (dp_os_table[i].os == os) {
            return dp_os_table[i].name;
        }
    }
    return "UNKNOWN";
}

uint8_t dp_os_led_code(dp_os_t os)
{
    size_t i;

    for (i = 0; i < sizeof(dp_os_table) / sizeof(dp_os_table[0]); i++) {
        if (dp_os_table[i].os == os) {
            return dp_os_table[i].led_code;
        }
    }
    return 9;
}

bool dp_os_from_name(const char *name, dp_os_t *out)
{
    size_t i;

    if (name == NULL || out == NULL) {
        return false;
    }
    for (i = 0; i < sizeof(dp_os_table) / sizeof(dp_os_table[0]); i++) {
        if (strcmp(name, dp_os_table[i].name) == 0) {
            *out = dp_os_table[i].os;
            return true;
        }
    }
    return false;
}
