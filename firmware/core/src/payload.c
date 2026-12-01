#include "duckyprime/payload.h"

#include <stddef.h>
#include <string.h>

#include "duckyprime/ds3_opcodes.h"
#include "duckyprime/ds3_tokens.h"

#define DP_PAYLOAD_END_MARKER 0xFEFEu

/* -------------------------------------------------------------------------
 * Stream classification
 *
 * The 2012 encoder emits [key, modifier] and [0x00, ticks] byte pairs.
 * DuckyScript 3.0 used the same keystroke words and keeps 0x00NN delay
 * chunks, but adds a much larger instruction set. A payload that uses any
 * DS3-only instruction is unambiguously DS3; one that cannot be walked as a
 * valid DS3 stream but is a valid legacy stream is legacy. A payload made
 * only of keystrokes and delays is valid in both and is reported ambiguous.
 *
 * The walkers read through payload_source_t so a file larger than the
 * resident buffer can be classified without loading it. Classification never
 * executes anything; a source read failure aborts the walk and is reported as
 * a failure rather than being treated as malformed content.
 * ------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *data;            /* resident bytes, NULL when streamed */
    dp_payload_read_fn read;        /* required when data == NULL */
    void *ctx;
    uint16_t length;
    bool io_error;
} payload_source_t;

static bool payload_fetch(payload_source_t *src, uint16_t offset,
                          uint8_t *dst, uint16_t count)
{
    if ((uint32_t)offset + (uint32_t)count > src->length) {
        return false;
    }
    if (src->data != NULL) {
        memcpy(dst, &src->data[offset], (size_t)count);
        return true;
    }
    if (src->read == NULL ||
        !src->read(src->ctx, offset, dst, count)) {
        src->io_error = true;
        return false;
    }
    return true;
}

static uint16_t payload_u16(payload_source_t *src, uint16_t offset)
{
    uint8_t bytes[2];

    if (!payload_fetch(src, offset, bytes, 2u)) {
        return 0u;
    }
    return (uint16_t)(((uint16_t)bytes[0] << 8) | (uint16_t)bytes[1]);
}

static bool payload_raw_key(uint16_t word)
{
    uint8_t keycode = (uint8_t)(word >> 8);
    uint8_t modifier = (uint8_t)(word & 0xFFu);

    return keycode >= 0x04u && keycode <= 0x65u && modifier <= 0x0Fu;
}

static bool payload_is_attack_mode(uint16_t word)
{
    return word == DP_DS3_I_ATTACK_OFF || word == DP_DS3_I_ATTACK_HID ||
           word == DP_DS3_I_ATTACK_STORAGE || word == DP_DS3_I_ATTACK_COMBO;
}

static bool payload_is_attack_string(uint16_t word)
{
    return word == DP_DS3_I_ATTACK_MAN || word == DP_DS3_I_ATTACK_PROD ||
           word == DP_DS3_I_ATTACK_SERIAL;
}

/* Walk one ATTACKMODE instruction. Returns the offset just past it, or 0 when
 * the parameter list is truncated or has no terminating mode word. */
static uint16_t payload_walk_attackmode(payload_source_t *src, uint16_t pc)
{
    uint32_t i = (uint32_t)pc + 2u;

    while (!src->io_error && i + 2u <= src->length) {
        uint16_t word = payload_u16(src, (uint16_t)i);

        if (src->io_error) {
            return 0u;
        }
        if (payload_is_attack_mode(word)) {
            return (uint16_t)(i + 2u);
        }
        if (word == DP_DS3_I_ATTACK_VID || word == DP_DS3_I_ATTACK_PID) {
            if (i + 4u > src->length) {
                return 0u;
            }
            i += 4u;
            continue;
        }
        if (payload_is_attack_string(word)) {
            uint16_t marker = word;

            i += 2u;
            while (!src->io_error && i + 2u <= src->length &&
                   payload_u16(src, (uint16_t)i) != marker) {
                i += 2u;
            }
            if (src->io_error || i + 2u > src->length) {
                return 0u;
            }
            i += 2u;
            continue;
        }
        i += 2u;
    }
    return 0u;
}

/* Skip a BUTTON_DEF body up to the matching END_BUTTON. The body is a normal
 * DS3 instruction stream, so the terminator can be at any byte offset after
 * an odd-length KEYCODE. Scan byte-by-byte for the block identifier, like
 * the VM's ds3_skip_button(). Returns 0 when unterminated. */
static uint16_t payload_walk_button(payload_source_t *src, uint16_t pc,
                                    uint16_t block)
{
    uint32_t i = (uint32_t)pc + 4u;

    while (!src->io_error && i + 4u <= src->length) {
        uint16_t word = payload_u16(src, (uint16_t)i);

        if (src->io_error) {
            return 0u;
        }
        if (word == DP_DS3_I_END_BUTTON &&
            payload_u16(src, (uint16_t)(i + 2u)) == block) {
            return (uint16_t)(i + 4u);
        }
        i++;
    }
    return 0u;
}

/* Walk a stream as a DS3 stream. Returns true only when the stream parses
 * exactly to its end. saw_control is set when at least one DS3-only
 * instruction was seen. */
static bool payload_walk_ds3(payload_source_t *src, bool *saw_control)
{
    uint32_t pc = 0u;

    *saw_control = false;
    if (src->length < 2u) {
        return false;
    }

    /* Optional leading constant pool: E8E8 <values> E8E8. */
    if (payload_u16(src, 0u) == DP_DS3_I_DELIMITER) {
        pc = 2u;
        for (;;) {
            if (src->io_error || pc + 2u > src->length) {
                return false;
            }
            if (payload_u16(src, (uint16_t)pc) == DP_DS3_I_DELIMITER) {
                pc += 2u;
                break;
            }
            pc += 2u;
        }
    }
    if (src->io_error) {
        return false;
    }

    while (pc < src->length && !src->io_error) {
        uint16_t op;
        uint16_t next;

        if (pc + 2u > src->length) {
            return false;
        }
        op = payload_u16(src, (uint16_t)pc);
        if (src->io_error) {
            return false;
        }

        if (op == 0x0000u || (op >> 8) == 0u) {
            pc += 2u;
            continue;
        }
        if (payload_raw_key(op)) {
            pc += 2u;
            continue;
        }

        if (op == DP_DS3_I_ASSIGN) {
            if (pc + 8u > src->length) {
                return false;
            }
            next = payload_u16(src, (uint16_t)(pc + 6u)) == 0u ? 8u : 10u;
            if (src->io_error || pc + next > src->length) {
                return false;
            }
            pc += next;
        } else if (op == DP_DS3_I_IF) {
            pc += 6u;
        } else if (op == DP_DS3_I_END_IF) {
            pc += 4u;
        } else if (op == DP_DS3_I_GOTO || op == DP_DS3_I_CALL) {
            pc += 4u;
        } else if (op == DP_DS3_I_RETURN) {
            pc += 2u;
        } else if (op == DP_DS3_I_DELIMITER) {
            pc += 2u;
        } else if (op == DP_DS3_I_INJECT_MOD) {
            pc += 2u;
        } else if (op == DP_DS3_I_INJECT_VAR || op == DP_DS3_I_EXFIL ||
                   op == DP_DS3_I_DELAY_VAR) {
            pc += 4u;
        } else if (op == DP_DS3_I_KEYCODE) {
            pc += 3u;
        } else if (op == DP_DS3_I_DELAY_LONG) {
            pc += 6u;
        } else if (op == DP_DS3_I_KEY_DOWN || op == DP_DS3_I_KEY_UP ||
                   op == DP_DS3_I_MOD_DOWN || op == DP_DS3_I_MOD_UP) {
            pc += 3u;
        } else if (op == DP_DS3_I_MOD_KEY_DOWN || op == DP_DS3_I_MOD_KEY_UP) {
            pc += 4u;
        } else if (op == DP_DS3_OP_KEY_HOLD || op == DP_DS3_OP_KEY_RELEASE) {
            /* HOLD/RELEASE carry a key operand; the bare builtin does not.
             * Mirror the VM: only a word inside the compiler's operand
             * domain is consumed as the operand. */
            if (pc + 4u <= src->length &&
                dp_ds3_word_is_key_operand(
                    payload_u16(src, (uint16_t)(pc + 2u)))) {
                pc += 4u;
            } else {
                if (src->io_error) {
                    return false;
                }
                pc += 2u;
            }
        } else if (op == DP_DS3_I_BUTTON_DEF) {
            uint16_t after;

            if (pc + 4u > src->length) {
                return false;
            }
            after = payload_walk_button(src, (uint16_t)pc,
                                        payload_u16(src,
                                                    (uint16_t)(pc + 2u)));
            if (after == 0u) {
                return false;
            }
            pc = after;
        } else if (op == DP_DS3_I_END_BUTTON) {
            pc += 4u;
        } else if (payload_is_attack_mode(op)) {
            next = payload_walk_attackmode(src, (uint16_t)pc);
            if (next == 0u) {
                return false;
            }
            pc = next;
        } else {
            /* Every other compiler instruction is two bytes with no
             * operand (LEDs, waits, button enable, lock save/restore,
             * STOP/RESTART, RESET, system LEDs, ATTACKMODE save/restore). */
            if (op == DP_DS3_OP_RESET || op == DP_DS3_OP_DISABLE_BUTTON ||
                op == DP_DS3_OP_ENABLE_BUTTON ||
                op == DP_DS3_OP_RESTART_PAYLOAD ||
                op == DP_DS3_OP_STOP_PAYLOAD || op == DP_DS3_OP_LED_OFF ||
                op == DP_DS3_OP_LED_G || op == DP_DS3_OP_LED_R ||
                op == DP_DS3_OP_ENABLE_SYSTEM_LEDS ||
                op == DP_DS3_OP_DISABLE_SYSTEM_LEDS ||
                op == DP_DS3_OP_SAVE_HOST_KEYBOARD_LOCK_STATE ||
                op == DP_DS3_OP_RESTORE_HOST_KEYBOARD_LOCK_STATE ||
                op == DP_DS3_OP_WAIT_FOR_BUTTON_PRESS ||
                op == DP_DS3_OP_SAVE_ATTACKMODE ||
                op == DP_DS3_OP_RESTORE_ATTACKMODE ||
                op == DP_DS3_OP_WAIT_FOR_CAPS_ON ||
                op == DP_DS3_OP_WAIT_FOR_CAPS_OFF ||
                op == DP_DS3_OP_WAIT_FOR_CAPS_CHANGE ||
                op == DP_DS3_OP_WAIT_FOR_NUM_ON ||
                op == DP_DS3_OP_WAIT_FOR_NUM_OFF ||
                op == DP_DS3_OP_WAIT_FOR_NUM_CHANGE ||
                op == DP_DS3_OP_WAIT_FOR_SCROLL_ON ||
                op == DP_DS3_OP_WAIT_FOR_SCROLL_OFF ||
                op == DP_DS3_OP_WAIT_FOR_SCROLL_CHANGE ||
                op == DP_DS3_OP_WAIT_FOR_STORAGE_ACTIVITY ||
                op == DP_DS3_OP_WAIT_FOR_STORAGE_INACTIVITY ||
                op == DP_DS3_OP_HIDE_PAYLOAD ||
                op == DP_DS3_OP_RESTORE_PAYLOAD) {
                pc += 2u;
            } else {
                return false;
            }
        }

        if (pc > src->length) {
            return false;
        }
        if (op != DP_DS3_I_DELIMITER) {
            *saw_control = true;
        }
    }
    return !src->io_error && pc == src->length;
}

/* 2012 grammar: even-length little-endian words, key 0x00 means a delay and
 * every other key is a HID usage. Encoder output has no 0xFEFE marker, but
 * tolerate one only as the final word. */
static bool payload_walk_legacy(payload_source_t *src)
{
    uint16_t i;

    if (src->length == 0u || (src->length & 1u) != 0u) {
        return false;
    }
    for (i = 0u; i < src->length && !src->io_error;
         i = (uint16_t)(i + 2u)) {
        uint16_t word = payload_u16(src, i);
        uint8_t key;

        if (src->io_error) {
            return false;
        }
        key = (uint8_t)(word >> 8);

        if (word == DP_PAYLOAD_END_MARKER) {
            return (uint16_t)(i + 2u) == src->length;
        }
        if (key == 0x00u) {
            continue;
        }
        if (key < 0x04u || key > 0xE7u) {
            return false;
        }
    }
    return !src->io_error;
}

static bool payload_classify(payload_source_t *src, dp_payload_kind_t *kind)
{
    bool saw_control = false;

    if (src->length < 2u) {
        *kind = DP_PAYLOAD_KIND_DS3;
        return true;
    }
    if (payload_walk_ds3(src, &saw_control)) {
        *kind = saw_control ? DP_PAYLOAD_KIND_DS3 : DP_PAYLOAD_KIND_AMBIGUOUS;
        return true;
    }
    if (src->io_error) {
        return false;
    }
    if (payload_walk_legacy(src)) {
        *kind = DP_PAYLOAD_KIND_LEGACY;
        return true;
    }
    if (src->io_error) {
        return false;
    }
    /* Neither grammar fits: keep the modern decoder, which bounds-checks
     * every operand, rather than replaying arbitrary bytes as keystrokes. */
    *kind = DP_PAYLOAD_KIND_DS3;
    return true;
}

dp_payload_kind_t dp_payload_detect(const uint8_t *data, uint16_t length)
{
    payload_source_t src;
    dp_payload_kind_t kind = DP_PAYLOAD_KIND_DS3;

    if (data == NULL || length < 2u) {
        return DP_PAYLOAD_KIND_DS3;
    }
    src.data = data;
    src.read = NULL;
    src.ctx = NULL;
    src.length = length;
    src.io_error = false;
    (void)payload_classify(&src, &kind);
    return kind;
}

bool dp_payload_detect_source(uint16_t length, dp_payload_read_fn read,
                              void *ctx, dp_payload_kind_t *kind)
{
    payload_source_t src;

    if (kind == NULL || read == NULL) {
        return false;
    }
    src.data = NULL;
    src.read = read;
    src.ctx = ctx;
    src.length = length;
    src.io_error = false;
    return payload_classify(&src, kind);
}

static dp_payload_event_t dp_event(dp_payload_event_type_t type, uint8_t value)
{
    dp_payload_event_t ev;

    ev.type = type;
    ev.value = value;
    return ev;
}

void dp_payload_init(dp_payload_t *ctx, const dp_payload_reader_t *reader)
{
    if (ctx == NULL) {
        return;
    }
    ctx->state = DP_PAYLOAD_STATE_INJECTING;
    ctx->wait_ticks = 0;
    ctx->key = 0;
    ctx->mod = 0;
    if (reader != NULL) {
        ctx->reader = *reader;
    } else {
        ctx->reader.read_word = NULL;
        ctx->reader.user = NULL;
    }
}

dp_payload_event_t dp_payload_step(dp_payload_t *ctx)
{
    uint16_t word;

    if (ctx == NULL) {
        return dp_event(DP_PAYLOAD_EVENT_DONE, 0);
    }

    switch (ctx->state) {
    case DP_PAYLOAD_STATE_INJECTING:
        if (ctx->reader.read_word == NULL ||
            !ctx->reader.read_word(ctx->reader.user, &word)) {
            ctx->state = DP_PAYLOAD_STATE_DONE;
            return dp_event(DP_PAYLOAD_EVENT_DONE, 0);
        }
        if (word == DP_PAYLOAD_END_MARKER) {
            ctx->state = DP_PAYLOAD_STATE_DONE;
            return dp_event(DP_PAYLOAD_EVENT_DONE, 0);
        }

        ctx->key = (uint8_t)(word & 0xFFu);
        ctx->mod = (uint8_t)(word >> 8);

        if (ctx->key == 0x00u) {
            ctx->wait_ticks = ctx->mod;
            if (ctx->wait_ticks == 0u) {
                return dp_event(DP_PAYLOAD_EVENT_NONE, 0);
            }
            ctx->state = DP_PAYLOAD_STATE_WAIT;
            return dp_event(DP_PAYLOAD_EVENT_NONE, 0);
        }

        if (ctx->mod == 0x00u) {
            ctx->state = DP_PAYLOAD_STATE_KEY_UP;
            return dp_event(DP_PAYLOAD_EVENT_KEY_DOWN, ctx->key);
        }

        ctx->state = DP_PAYLOAD_STATE_MOD_KEY_DOWN;
        return dp_event(DP_PAYLOAD_EVENT_MOD_DOWN, ctx->mod);

    case DP_PAYLOAD_STATE_KEY_UP:
        ctx->state = DP_PAYLOAD_STATE_INJECTING;
        return dp_event(DP_PAYLOAD_EVENT_KEY_UP, ctx->key);

    case DP_PAYLOAD_STATE_MOD_KEY_DOWN:
        ctx->state = DP_PAYLOAD_STATE_MOD_KEY_UP;
        return dp_event(DP_PAYLOAD_EVENT_KEY_DOWN, ctx->key);

    case DP_PAYLOAD_STATE_MOD_KEY_UP:
        ctx->state = DP_PAYLOAD_STATE_MOD_UP;
        return dp_event(DP_PAYLOAD_EVENT_KEY_UP, ctx->key);

    case DP_PAYLOAD_STATE_MOD_UP:
        ctx->state = DP_PAYLOAD_STATE_INJECTING;
        return dp_event(DP_PAYLOAD_EVENT_MOD_UP, ctx->mod);

    case DP_PAYLOAD_STATE_WAIT:
        if (ctx->wait_ticks > 0u) {
            ctx->wait_ticks--;
        }
        if (ctx->wait_ticks == 0u) {
            ctx->state = DP_PAYLOAD_STATE_INJECTING;
        }
        return dp_event(DP_PAYLOAD_EVENT_NONE, 0);

    case DP_PAYLOAD_STATE_DONE:
    default:
        return dp_event(DP_PAYLOAD_EVENT_DONE, 0);
    }
}

bool dp_payload_done(const dp_payload_t *ctx)
{
    return ctx == NULL || ctx->state == DP_PAYLOAD_STATE_DONE;
}
