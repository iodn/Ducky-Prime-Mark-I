/*
 * DuckyPrime — legacy DuckyScript token player (milestone 2 foundation).
 *
 * The 2012 encoder produces a stream of 16-bit little-endian words:
 *   [keycode, modifier]   one keystroke (modifier may be 0)
 *   [0x00, delay]         delay in 2 ms state-machine ticks
 *   EOF, or 0xFEFE        end of payload
 *
 * The core owns no file I/O and no HID calls. The platform supplies words and
 * consumes events. One dp_payload_step() call is one 2 ms tick, matching the
 * original firmware's process_frame cadence.
 */
#ifndef DUCKYPRIME_PAYLOAD_H
#define DUCKYPRIME_PAYLOAD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Result of classifying an inject.bin-style file. The two formats are
 * byte-compatible for keystrokes, but not for delays: DuckyScript 3.0 delay
 * chunks are milliseconds, while the 2012 format counts 2 ms ticks. A stream
 * made only of keystrokes and delay chunks is therefore genuinely ambiguous;
 * callers should prefer DS3 unless the user selected the legacy format. */
typedef enum {
    DP_PAYLOAD_KIND_DS3 = 0,  /* valid DS3 structure with DS3-only opcodes */
    DP_PAYLOAD_KIND_LEGACY,   /* valid 2012 word stream, not a valid DS3 one */
    DP_PAYLOAD_KIND_AMBIGUOUS /* valid as both; DS3 delay units assumed */
} dp_payload_kind_t;

/* Structurally classify data. Never reads outside data[0..length). */
dp_payload_kind_t dp_payload_detect(const uint8_t *data, uint16_t length);

/* Random-access source used only by the classifier. read() must copy exactly
 * count bytes from byte offset and return true; the classifier never asks for
 * offset + count > length. A false return aborts classification (I/O error or
 * short read) and dp_payload_detect_source() returns false, leaving *kind
 * untouched; malformed content is never confused with a read failure. */
typedef bool (*dp_payload_read_fn)(void *ctx, uint16_t offset, uint8_t *dst,
                                   uint16_t count);

/* Classify a payload without holding it in RAM. Returns true and writes *kind
 * when the whole stream was walked; false on a source read failure. */
bool dp_payload_detect_source(uint16_t length, dp_payload_read_fn read,
                              void *ctx, dp_payload_kind_t *kind);

typedef enum {
    DP_PAYLOAD_EVENT_NONE = 0,
    DP_PAYLOAD_EVENT_KEY_DOWN,
    DP_PAYLOAD_EVENT_KEY_UP,
    DP_PAYLOAD_EVENT_MOD_DOWN,
    DP_PAYLOAD_EVENT_MOD_UP,
    DP_PAYLOAD_EVENT_DONE
} dp_payload_event_type_t;

typedef struct {
    dp_payload_event_type_t type;
    uint8_t value;
} dp_payload_event_t;

typedef struct {
    /* Return false on end of payload. */
    bool (*read_word)(void *user, uint16_t *word);
    void *user;
} dp_payload_reader_t;

typedef enum {
    DP_PAYLOAD_STATE_INJECTING = 0,
    DP_PAYLOAD_STATE_KEY_UP,
    DP_PAYLOAD_STATE_MOD_KEY_DOWN,
    DP_PAYLOAD_STATE_MOD_KEY_UP,
    DP_PAYLOAD_STATE_MOD_UP,
    DP_PAYLOAD_STATE_WAIT,
    DP_PAYLOAD_STATE_DONE
} dp_payload_state_t;

typedef struct {
    dp_payload_state_t state;
    dp_payload_reader_t reader;
    uint16_t wait_ticks;
    uint8_t key;
    uint8_t mod;
} dp_payload_t;

void dp_payload_init(dp_payload_t *ctx, const dp_payload_reader_t *reader);

/* Advance one 2 ms tick and return the event (if any). */
dp_payload_event_t dp_payload_step(dp_payload_t *ctx);

bool dp_payload_done(const dp_payload_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_PAYLOAD_H */
