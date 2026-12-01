#include "duckyprime/storage_policy.h"

#include <stddef.h>

#define DP_FNV1A_OFFSET 2166136261u
#define DP_FNV1A_PRIME 16777619u

#define DP_VOLUME_LABEL_LEN 11u

static char label_upper(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

void dp_seedfile_encode(uint32_t seed, uint8_t out[DP_SEEDFILE_LEN])
{
    if (out == NULL) {
        return;
    }
    out[0] = (uint8_t)(seed & 0xFFu);
    out[1] = (uint8_t)((seed >> 8) & 0xFFu);
    out[2] = (uint8_t)((seed >> 16) & 0xFFu);
    out[3] = (uint8_t)((seed >> 24) & 0xFFu);
}

bool dp_seedfile_should_store(bool seed_present, bool storage_ready,
                              bool exported)
{
    return !seed_present && storage_ready && !exported;
}

uint32_t dp_seedfile_fold(const uint8_t *data, uint16_t length)
{
    uint32_t hash = DP_FNV1A_OFFSET;
    uint16_t i;

    if (data == NULL) {
        return hash;
    }
    for (i = 0u; i < length; i++) {
        hash ^= data[i];
        hash *= DP_FNV1A_PRIME;
    }
    return hash;
}

bool dp_volume_label_matches(const char *current, const char *wanted)
{
    uint16_t i;

    if (current == NULL || wanted == NULL || wanted[0] == '\0') {
        return false;
    }
    for (i = 0u; i < DP_VOLUME_LABEL_LEN; i++) {
        char have = current[i];
        char want = wanted[i];

        if (want == '\0') {
            /* The whole wanted label was matched; the rest of the FAT field
             * must be padding or end of string. */
            while (current[i] == ' ') {
                i++;
            }
            return current[i] == '\0';
        }
        if (have == '\0' || have == ' ') {
            return false;               /* current label is shorter */
        }
        if (label_upper(have) != label_upper(want)) {
            return false;
        }
    }
    /* An 11-byte wanted label is allowed but not used here. */
    return wanted[i] == '\0';
}
