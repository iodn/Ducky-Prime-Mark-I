#include "duckyprime/report.h"

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} dp_sb_t;

static void dp_sb_init(dp_sb_t *sb, char *buf, size_t cap)
{
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if (cap > 0) {
        buf[0] = '\0';
    }
}

static void dp_sb_char(dp_sb_t *sb, char c)
{
    if (sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    }
}

static void dp_sb_str(dp_sb_t *sb, const char *s)
{
    while (*s != '\0') {
        dp_sb_char(sb, *s++);
    }
}

static void dp_sb_u8(dp_sb_t *sb, uint8_t value)
{
    char digits[3];
    uint8_t n = 0;
    uint8_t i;

    if (value >= 100u) {
        digits[n++] = (char)('0' + (value / 100u));
    }
    if (value >= 10u) {
        digits[n++] = (char)('0' + ((value / 10u) % 10u));
    }
    digits[n++] = (char)('0' + (value % 10u));
    for (i = 0; i < n; i++) {
        dp_sb_char(sb, digits[i]);
    }
}

size_t dp_report_format(char *buf, size_t cap, dp_os_t os,
                        uint8_t config_requests, dp_os_source_t source)
{
    dp_sb_t sb;

    if (buf == NULL || cap == 0) {
        return 0;
    }
    dp_sb_init(&sb, buf, cap);
    dp_sb_str(&sb, "DUCKYPRIME OS ");
    dp_sb_str(&sb, dp_os_name(os));
    dp_sb_str(&sb, " CFG ");
    dp_sb_u8(&sb, config_requests);
    if (source == DP_OS_SOURCE_PROBE) {
        dp_sb_str(&sb, " PROBE");
    }
    dp_sb_str(&sb, "\r\n");
    return sb.len;
}
