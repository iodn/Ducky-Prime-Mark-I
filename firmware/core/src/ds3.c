#include "duckyprime/ds3.h"

#include <stddef.h>
#include <string.h>

#include "duckyprime/compile_assert.h"
#include "duckyprime/ds3_opcodes.h"
#include "duckyprime/ds3_tokens.h"

/* Public limits must fit the fields that index them. */
DP_COMPILE_ASSERT(ds3_max_vars_fit_u16, DP_DS3_MAX_VARS <= 65535u);
DP_COMPILE_ASSERT(ds3_call_depth_fit_u8, DP_DS3_MAX_CALL_DEPTH <= 255u);
#if defined(__AVR32__) || defined(__avr32__)
/* RAM layout: the single static VM measured 2,512 B on AVR32 with the D42
 * lock-LED fields and the D73 source descriptor (resident pointer or
 * streamed callback). The compile-time layout assert is updated here. */
DP_COMPILE_ASSERT(ds3_vm_size_bytes, sizeof(dp_ds3_t) == 2512u);
#endif

/*
 * DuckyScript 3.0 inject.bin is a byte stream. Most opcodes and operands are
 * two bytes, but KEYCODE/INJECT and KEY_DOWN/KEY_UP/MOD_DOWN/MOD_UP carry a
 * single-byte operand, so the instruction boundary after them is odd. The
 * decoder therefore advances byte offsets, not 16-bit word indices.
 */

static uint16_t ds3_bswap16(uint16_t value)
{
    return (uint16_t)((value >> 8) | (value << 8));
}

static bool ds3_avail(const dp_ds3_t *vm, uint16_t offset, uint16_t count)
{
    return vm != NULL &&
           (uint32_t)offset + (uint32_t)count <= vm->source.length;
}

/* Copy payload bytes at a logical offset. An out-of-range request is a
 * malformed-payload condition the caller guards with ds3_avail(); it returns
 * false without latching io_error, preserving the previous behavior. A source
 * callback failure latches io_error so the run loop stops instead of acting
 * on fabricated zero bytes. */
static bool ds3_read(dp_ds3_t *vm, uint16_t offset, uint8_t *dst,
                     uint16_t count)
{
    if (!ds3_avail(vm, offset, count)) {
        return false;
    }
    if (vm->source.data != NULL) {
        memcpy(dst, &vm->source.data[offset], (size_t)count);
        return true;
    }
    if (vm->source.read == NULL ||
        !vm->source.read(vm->source.ctx, offset, dst, count)) {
        vm->io_error = true;
        return false;
    }
    return true;
}

static uint8_t ds3_u8(dp_ds3_t *vm, uint16_t offset)
{
    uint8_t value = 0u;

    (void)ds3_read(vm, offset, &value, 1u);
    return value;
}

static uint16_t ds3_u16(dp_ds3_t *vm, uint16_t offset)
{
    uint8_t bytes[2];

    if (!ds3_read(vm, offset, bytes, 2u)) {
        return 0u;
    }
    return (uint16_t)(((uint16_t)bytes[0] << 8) | (uint16_t)bytes[1]);
}

static uint32_t ds3_rand_u32(dp_ds3_t *vm)
{
    uint32_t x = vm->rand_state != 0u ? vm->rand_state : 0xA5A5F00Du;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    vm->rand_state = x;
    return x;
}

static uint16_t ds3_rand_range(dp_ds3_t *vm, uint16_t low, uint16_t high)
{
    uint32_t span;

    if (high < low) {
        uint16_t tmp = low;
        low = high;
        high = tmp;
    }
    span = (uint32_t)high - (uint32_t)low + 1u;
    return (uint16_t)((uint32_t)low + (ds3_rand_u32(vm) % span));
}

static uint8_t ds3_digit_key(uint8_t digit)
{
    if (digit == 0u) {
        return 0x27u;
    }
    return (uint8_t)(0x1Eu + digit - 1u);
}

/* The compiler's language pack stores each key as the two bytes [key, mod]
 * read little-endian, i.e. (modifier << 8) | keycode. This is the numeric
 * value a random *_KEYCODE variable must expose and INJECT_VAR must accept. */
static uint16_t ds3_pack_key(uint8_t keycode, uint8_t modifier)
{
    return (uint16_t)(((uint16_t)modifier << 8) | (uint16_t)keycode);
}

static uint16_t ds3_random_key(dp_ds3_t *vm, uint16_t kind)
{
    uint16_t letter;
    uint16_t value;

    switch (kind) {
    case DP_DS3_VAR_RANDOM_LOWER_LETTER_KEYCODE:
        value = ds3_pack_key((uint8_t)(0x04u + ds3_rand_range(vm, 0u, 25u)), 0u);
        break;
    case DP_DS3_VAR_RANDOM_UPPER_LETTER_KEYCODE:
        value = ds3_pack_key((uint8_t)(0x04u + ds3_rand_range(vm, 0u, 25u)), 0x02u);
        break;
    case DP_DS3_VAR_RANDOM_LETTER_KEYCODE:
        letter = (uint16_t)(0x04u + ds3_rand_range(vm, 0u, 25u));
        value = ds3_pack_key((uint8_t)letter,
                             ds3_rand_range(vm, 0u, 1u) != 0u ? 0x02u : 0u);
        break;
    case DP_DS3_VAR_RANDOM_NUMBER_KEYCODE:
        value = ds3_pack_key(ds3_digit_key((uint8_t)ds3_rand_range(vm, 0u, 9u)), 0u);
        break;
    case DP_DS3_VAR_RANDOM_SPECIAL_KEYCODE:
        value = ds3_pack_key((uint8_t)(0x1Eu + ds3_rand_range(vm, 0u, 9u)), 0x02u);
        break;
    case DP_DS3_VAR_RANDOM_CHAR_KEYCODE:
        switch (ds3_rand_range(vm, 0u, 3u)) {
        case 0u:
            value = ds3_pack_key((uint8_t)(0x04u + ds3_rand_range(vm, 0u, 25u)), 0u);
            break;
        case 1u:
            value = ds3_pack_key((uint8_t)(0x04u + ds3_rand_range(vm, 0u, 25u)), 0x02u);
            break;
        case 2u:
            value = ds3_pack_key(ds3_digit_key((uint8_t)ds3_rand_range(vm, 0u, 9u)), 0u);
            break;
        default:
            value = ds3_pack_key((uint8_t)(0x1Eu + ds3_rand_range(vm, 0u, 9u)), 0x02u);
            break;
        }
        break;
    default:
        value = 0u;
        break;
    }
    vm->last_random_value = value;
    return value;
}

static char ds3_random_ascii(dp_ds3_t *vm, uint16_t kind)
{
    static const char specials[] = "!@#$%^&*()";
    char c;

    switch (kind) {
    case DP_DS3_VAR_RANDOM_ASCII_LOWER_LETTER:
        c = (char)('a' + ds3_rand_range(vm, 0u, 25u));
        break;
    case DP_DS3_VAR_RANDOM_ASCII_UPPER_LETTER:
        c = (char)('A' + ds3_rand_range(vm, 0u, 25u));
        break;
    case DP_DS3_VAR_RANDOM_ASCII_LETTER:
        c = ds3_rand_range(vm, 0u, 1u) != 0u
                ? (char)('a' + ds3_rand_range(vm, 0u, 25u))
                : (char)('A' + ds3_rand_range(vm, 0u, 25u));
        break;
    case DP_DS3_VAR_RANDOM_ASCII_NUMBER:
        c = (char)('0' + ds3_rand_range(vm, 0u, 9u));
        break;
    case DP_DS3_VAR_RANDOM_ASCII_SPECIAL:
        c = specials[ds3_rand_range(vm, 0u,
                                    (uint16_t)(sizeof(specials) - 2u))];
        break;
    case DP_DS3_VAR_RANDOM_ASCII_CHAR:
        switch (ds3_rand_range(vm, 0u, 3u)) {
        case 0u: c = (char)('a' + ds3_rand_range(vm, 0u, 25u)); break;
        case 1u: c = (char)('A' + ds3_rand_range(vm, 0u, 25u)); break;
        case 2u: c = (char)('0' + ds3_rand_range(vm, 0u, 9u)); break;
        default: c = specials[ds3_rand_range(vm, 0u,
                              (uint16_t)(sizeof(specials) - 2u))]; break;
        }
        break;
    default:
        c = '?';
        break;
    }
    vm->last_random_value = (uint16_t)(uint8_t)c;
    return c;
}

static bool ds3_is_ascii_random(uint16_t kind)
{
    return kind == DP_DS3_VAR_RANDOM_ASCII_LOWER_LETTER ||
           kind == DP_DS3_VAR_RANDOM_ASCII_UPPER_LETTER ||
           kind == DP_DS3_VAR_RANDOM_ASCII_LETTER ||
           kind == DP_DS3_VAR_RANDOM_ASCII_NUMBER ||
           kind == DP_DS3_VAR_RANDOM_ASCII_SPECIAL ||
           kind == DP_DS3_VAR_RANDOM_ASCII_CHAR;
}

static bool ds3_is_key_random(uint16_t kind)
{
    return kind == DP_DS3_VAR_RANDOM_LOWER_LETTER_KEYCODE ||
           kind == DP_DS3_VAR_RANDOM_UPPER_LETTER_KEYCODE ||
           kind == DP_DS3_VAR_RANDOM_LETTER_KEYCODE ||
           kind == DP_DS3_VAR_RANDOM_NUMBER_KEYCODE ||
           kind == DP_DS3_VAR_RANDOM_SPECIAL_KEYCODE ||
           kind == DP_DS3_VAR_RANDOM_CHAR_KEYCODE;
}

static void ds3_sync_locks(dp_ds3_t *vm)
{
    uint8_t leds;

    if (vm->ops.lock_state == NULL) {
        return;
    }
    leds = vm->ops.lock_state();
    vm->caps_lock_on = (leds & DP_DS3_LOCK_CAPS_MASK) != 0u ? 1u : 0u;
    vm->num_lock_on = (leds & DP_DS3_LOCK_NUM_MASK) != 0u ? 1u : 0u;
    vm->scroll_lock_on = (leds & DP_DS3_LOCK_SCROLL_MASK) != 0u ? 1u : 0u;
}

static uint8_t ds3_lock_bits(const dp_ds3_t *vm)
{
    return (uint8_t)((vm->caps_lock_on != 0u ? DP_DS3_LOCK_CAPS_MASK : 0u) |
                     (vm->num_lock_on != 0u ? DP_DS3_LOCK_NUM_MASK : 0u) |
                     (vm->scroll_lock_on != 0u
                          ? DP_DS3_LOCK_SCROLL_MASK
                          : 0u));
}

static void ds3_reflection_flush(dp_ds3_t *vm)
{
    if (vm->reflection_count != 0u && vm->ops.loot_byte != NULL) {
        /* MSB-first: a partial byte is left-aligned and zero-padded. */
        vm->ops.loot_byte((uint8_t)(vm->reflection_bits <<
                                    (8u - vm->reflection_count)));
    }
    vm->reflection_bits = 0u;
    vm->reflection_count = 0u;
}

static void ds3_reflection_bit(dp_ds3_t *vm, uint8_t bit)
{
    vm->reflection_bits =
        (uint8_t)((vm->reflection_bits << 1) | (bit & 1u));
    vm->reflection_count++;
    if (vm->reflection_count == 8u) {
        if (vm->ops.loot_byte != NULL) {
            vm->ops.loot_byte(vm->reflection_bits);
        }
        vm->reflection_bits = 0u;
        vm->reflection_count = 0u;
    }
}

static void ds3_reflection_enable(dp_ds3_t *vm)
{
    ds3_sync_locks(vm);
    vm->reflection_locks = ds3_lock_bits(vm);
    vm->reflection_bits = 0u;
    vm->reflection_count = 0u;
}

void dp_ds3_host_lock_report(dp_ds3_t *vm, uint8_t leds)
{
    uint8_t changed;

    if (vm == NULL || vm->exfil_mode_enabled == 0u) {
        return;
    }
    changed = (uint8_t)(leds ^ vm->reflection_locks);
    vm->reflection_locks = leds;
    if ((changed & DP_DS3_LOCK_CAPS_MASK) != 0u) {
        ds3_reflection_bit(vm, 0u);       /* CapsLock = 0 */
    }
    if ((changed & DP_DS3_LOCK_NUM_MASK) != 0u) {
        ds3_reflection_bit(vm, 1u);       /* NumLock = 1 */
    }
    if ((changed & DP_DS3_LOCK_SCROLL_MASK) != 0u) {
        ds3_reflection_flush(vm);         /* ScrollLock = end of stream */
    }
}

void dp_ds3_rebaseline_reflection(dp_ds3_t *vm)
{
    if (vm == NULL || vm->exfil_mode_enabled == 0u) {
        return;
    }
    ds3_sync_locks(vm);
    vm->reflection_locks = ds3_lock_bits(vm);
}

void dp_ds3_flush_reflection(dp_ds3_t *vm)
{
    if (vm != NULL && vm->exfil_mode_enabled != 0u) {
        ds3_reflection_flush(vm);
    }
}

bool dp_ds3_update_pool(const dp_ds3_t *vm, uint8_t *payload, uint16_t length)
{
    uint16_t i;
    uint16_t var_index;
    uint16_t end;

    if (vm == NULL || payload == NULL || length < 4u ||
        vm->source.data == NULL) {
        return false;
    }
    if ((((uint16_t)payload[0] << 8) | payload[1]) != DP_DS3_I_DELIMITER) {
        return false;
    }
    /* Find the closing delimiter first so a malformed pool is left untouched
     * instead of being half-rewritten. */
    i = 2u;
    while ((uint32_t)i + 2u <= (uint32_t)length &&
           (((uint16_t)payload[i] << 8) | payload[i + 1u]) !=
               DP_DS3_I_DELIMITER) {
        i = (uint16_t)(i + 2u);
    }
    if ((uint32_t)i + 2u > (uint32_t)length) {
        return false;
    }
    end = i;

    i = 2u;
    var_index = 1u;
    while (i < end) {
        if (var_index < DP_DS3_MAX_VARS) {
            uint16_t value = ds3_bswap16(vm->vars[var_index]);

            payload[i] = (uint8_t)(value >> 8);
            payload[i + 1u] = (uint8_t)(value & 0xFFu);
        }
        var_index++;
        i = (uint16_t)(i + 2u);
    }
    return true;
}

static uint16_t ds3_read_var(dp_ds3_t *vm, uint16_t address)
{
    /* Refresh the live lock bits only when a lock variable is read. Other
     * reads and constants do not depend on the host LED state, and SAVE /
     * reflection retain their explicit syncs. */
    if (address >= 1u && address < DP_DS3_MAX_VARS) {
        return vm->vars[address];
    }

    switch (address) {
    case DP_DS3_CONST_FALSE: return 0u;
    case DP_DS3_CONST_TRUE: return 1u;
    case DP_DS3_CONST_WINDOWS: return 1u;
    case DP_DS3_CONST_MACOS: return 2u;
    case DP_DS3_CONST_LINUX: return 3u;
    case DP_DS3_CONST_ANDROID: return 4u;
    case DP_DS3_CONST_IOS: return 5u;
    case DP_DS3_CONST_CHROMEOS: return 6u;

    case DP_DS3_VAR_BUTTON_ENABLED: return vm->button_enabled;
    case DP_DS3_VAR_BUTTON_USER_DEFINED: return vm->button_user_defined;
    case DP_DS3_VAR_BUTTON_PUSH_RECEIVED: return vm->button_push_received;
    case DP_DS3_VAR_BUTTON_TIMEOUT: return vm->button_timeout;
    case DP_DS3_VAR_LED_SHOW_STORAGE_ACTIVITY: return vm->led_show_storage_activity;
    case DP_DS3_VAR_LED_SHOW_CAPS: return vm->led_show_caps;
    case DP_DS3_VAR_LED_SHOW_NUM: return vm->led_show_num;
    case DP_DS3_VAR_LED_SHOW_SCROLL: return vm->led_show_scroll;
    case DP_DS3_VAR_SYSTEM_LEDS_ENABLED: return vm->system_leds_enabled;
    case DP_DS3_VAR_STORAGE_LEDS_ENABLED: return vm->storage_leds_enabled;
    case DP_DS3_VAR_INJECTING_LEDS_ENABLED: return vm->injecting_leds_enabled;
    case DP_DS3_VAR_EXFIL_LEDS_ENABLED: return vm->exfil_leds_enabled;
    case DP_DS3_VAR_CAPSLOCK_ON:
        ds3_sync_locks(vm);
        return vm->caps_lock_on;
    case DP_DS3_VAR_NUMLOCK_ON:
        ds3_sync_locks(vm);
        return vm->num_lock_on;
    case DP_DS3_VAR_SCROLLLOCK_ON:
        ds3_sync_locks(vm);
        return vm->scroll_lock_on;
    case DP_DS3_VAR_SAVED_CAPSLOCK_ON: return vm->saved_caps_lock_on;
    case DP_DS3_VAR_SAVED_NUMLOCK_ON: return vm->saved_num_lock_on;
    case DP_DS3_VAR_SAVED_SCROLLLOCK_ON: return vm->saved_scroll_lock_on;
    case DP_DS3_VAR_RECEIVED_HOST_LOCK_LED_REPLY:
        if (vm->ops.led_reply != NULL && vm->ops.led_reply() != 0u) {
            vm->received_led_reply = 1u;
        }
        return vm->received_led_reply;
    case DP_DS3_VAR_EXFIL_MODE_ENABLED: return vm->exfil_mode_enabled;
    case DP_DS3_VAR_STORAGE_ACTIVITY_TIMEOUT: return vm->storage_activity_timeout;
    case DP_DS3_VAR_PAYLOAD_PARSE_SPEED: return vm->payload_parse_speed;
    case DP_DS3_VAR_CURRENT_VID: return vm->current_vid;
    case DP_DS3_VAR_CURRENT_PID: return vm->current_pid;
    case DP_DS3_VAR_OS: return vm->os;
    case DP_DS3_VAR_CURRENT_ATTACKMODE: return vm->current_attackmode;
    case DP_DS3_VAR_JITTER_ENABLED: return vm->jitter_enabled;
    case DP_DS3_VAR_JITTER_MAX: return vm->jitter_max;
    case DP_DS3_VAR_HOST_CONFIGURATION_REQUEST_COUNT:
        if (vm->ops.config_requests != NULL) {
            vm->host_config_requests = vm->ops.config_requests();
        }
        return vm->host_config_requests;
    case DP_DS3_VAR_STORAGE_ACTIVE:
        if (vm->ops.storage_active != NULL) {
            return vm->ops.storage_active();
        }
        return vm->storage_active;
    case DP_DS3_VAR_RANDOM_INT:
        return ds3_rand_range(vm, vm->random_min, vm->random_max);
    case DP_DS3_VAR_RANDOM_MIN: return vm->random_min;
    case DP_DS3_VAR_RANDOM_MAX: return vm->random_max;
    case DP_DS3_VAR_RANDOM_SEED: return vm->random_seed;
    case DP_DS3_VAR_RANDOM_UINT16: return (uint16_t)ds3_rand_u32(vm);
    case DP_DS3_VAR_RANDOM_ASCII_LOWER_LETTER:
    case DP_DS3_VAR_RANDOM_ASCII_UPPER_LETTER:
    case DP_DS3_VAR_RANDOM_ASCII_LETTER:
    case DP_DS3_VAR_RANDOM_ASCII_NUMBER:
    case DP_DS3_VAR_RANDOM_ASCII_SPECIAL:
    case DP_DS3_VAR_RANDOM_ASCII_CHAR:
        return (uint16_t)(uint8_t)ds3_random_ascii(vm, address);
    case DP_DS3_VAR_RANDOM_LOWER_LETTER_KEYCODE:
    case DP_DS3_VAR_RANDOM_UPPER_LETTER_KEYCODE:
    case DP_DS3_VAR_RANDOM_LETTER_KEYCODE:
    case DP_DS3_VAR_RANDOM_NUMBER_KEYCODE:
    case DP_DS3_VAR_RANDOM_SPECIAL_KEYCODE:
    case DP_DS3_VAR_RANDOM_CHAR_KEYCODE:
        return ds3_random_key(vm, address);
    default:
        return 0u;
    }
}

static void ds3_write_var(dp_ds3_t *vm, uint16_t address, uint16_t value)
{
    if (address >= 1u && address < DP_DS3_MAX_VARS) {
        vm->vars[address] = value;
        return;
    }

    switch (address) {
    case DP_DS3_VAR_BUTTON_ENABLED: vm->button_enabled = value; break;
    case DP_DS3_VAR_BUTTON_USER_DEFINED: vm->button_user_defined = value; break;
    case DP_DS3_VAR_BUTTON_PUSH_RECEIVED: vm->button_push_received = value; break;
    case DP_DS3_VAR_BUTTON_TIMEOUT: vm->button_timeout = value; break;
    case DP_DS3_VAR_LED_SHOW_STORAGE_ACTIVITY: vm->led_show_storage_activity = value; break;
    case DP_DS3_VAR_LED_SHOW_CAPS: vm->led_show_caps = value; break;
    case DP_DS3_VAR_LED_SHOW_NUM: vm->led_show_num = value; break;
    case DP_DS3_VAR_LED_SHOW_SCROLL: vm->led_show_scroll = value; break;
    case DP_DS3_VAR_SYSTEM_LEDS_ENABLED:
        vm->system_leds_enabled = value;
        if (vm->ops.system_leds != NULL) {
            vm->ops.system_leds(value != 0u ? 1u : 0u);
        }
        break;
    case DP_DS3_VAR_STORAGE_LEDS_ENABLED: vm->storage_leds_enabled = value; break;
    case DP_DS3_VAR_INJECTING_LEDS_ENABLED: vm->injecting_leds_enabled = value; break;
    case DP_DS3_VAR_EXFIL_LEDS_ENABLED: vm->exfil_leds_enabled = value; break;
    case DP_DS3_VAR_CAPSLOCK_ON: vm->caps_lock_on = value; break;
    case DP_DS3_VAR_NUMLOCK_ON: vm->num_lock_on = value; break;
    case DP_DS3_VAR_SCROLLLOCK_ON: vm->scroll_lock_on = value; break;
    case DP_DS3_VAR_SAVED_CAPSLOCK_ON: vm->saved_caps_lock_on = value; break;
    case DP_DS3_VAR_SAVED_NUMLOCK_ON: vm->saved_num_lock_on = value; break;
    case DP_DS3_VAR_SAVED_SCROLLLOCK_ON: vm->saved_scroll_lock_on = value; break;
    case DP_DS3_VAR_EXFIL_MODE_ENABLED:
        if (value != 0u && vm->exfil_mode_enabled == 0u) {
            /* Discard the pre-arm queue before taking the live baseline, so a
             * report that arrives in between becomes part of the baseline
             * instead of being dropped from the queue but absent from it. */
            if (vm->ops.exfil_mode != NULL) {
                vm->ops.exfil_mode(1u);
            }
            ds3_reflection_enable(vm);
        } else if (value == 0u && vm->exfil_mode_enabled != 0u) {
            ds3_reflection_flush(vm);
            if (vm->ops.exfil_mode != NULL) {
                vm->ops.exfil_mode(0u);
            }
        }
        vm->exfil_mode_enabled = value;
        break;
    case DP_DS3_VAR_STORAGE_ACTIVITY_TIMEOUT: vm->storage_activity_timeout = value; break;
    case DP_DS3_VAR_PAYLOAD_PARSE_SPEED: vm->payload_parse_speed = value; break;
    case DP_DS3_VAR_CURRENT_VID: vm->current_vid = value; break;
    case DP_DS3_VAR_CURRENT_PID: vm->current_pid = value; break;
    case DP_DS3_VAR_OS: vm->os = value; break;
    case DP_DS3_VAR_HOST_CONFIGURATION_REQUEST_COUNT:
        vm->host_config_requests = value;
        if (value == 0u && vm->ops.reset_config_requests != NULL) {
            vm->ops.reset_config_requests();
        }
        break;
    case DP_DS3_VAR_CURRENT_ATTACKMODE: vm->current_attackmode = value; break;
    case DP_DS3_VAR_JITTER_ENABLED: vm->jitter_enabled = value; break;
    case DP_DS3_VAR_JITTER_MAX: vm->jitter_max = value; break;
    case DP_DS3_VAR_STORAGE_ACTIVE: vm->storage_active = value; break;
    case DP_DS3_VAR_RANDOM_MIN: vm->random_min = value; break;
    case DP_DS3_VAR_RANDOM_MAX: vm->random_max = value; break;
    case DP_DS3_VAR_RANDOM_SEED:
        vm->random_seed = value;
        vm->rand_state = value != 0u ? value : 0xA5A5F00Du;
        break;
    default:
        break;
    }
}

static uint16_t ds3_eval_op(uint16_t op, uint16_t a, uint16_t b)
{
    switch (op) {
    case DP_DS3_OPERATOR_ADD: return (uint16_t)(a + b);
    case DP_DS3_OPERATOR_SUB: return (uint16_t)(a - b);
    case DP_DS3_OPERATOR_MUL:
        return (uint16_t)((uint32_t)a * (uint32_t)b);
    case DP_DS3_OPERATOR_DIV: return b != 0u ? (uint16_t)(a / b) : 0u;
    case DP_DS3_OPERATOR_EQ: return (uint16_t)(a == b);
    case DP_DS3_OPERATOR_NE: return (uint16_t)(a != b);
    case DP_DS3_OPERATOR_LT: return (uint16_t)(a < b);
    case DP_DS3_OPERATOR_GT: return (uint16_t)(a > b);
    case DP_DS3_OPERATOR_LE: return (uint16_t)(a <= b);
    case DP_DS3_OPERATOR_GE: return (uint16_t)(a >= b);
    case DP_DS3_OPERATOR_LOGICAL_AND: return (uint16_t)(a && b);
    case DP_DS3_OPERATOR_LOGICAL_OR: return (uint16_t)(a || b);
    case DP_DS3_OPERATOR_BITAND: return (uint16_t)(a & b);
    case DP_DS3_OPERATOR_BITOR: return (uint16_t)(a | b);
    case DP_DS3_OPERATOR_SHR: return (uint16_t)(a >> (b & 0x0Fu));
    case DP_DS3_OPERATOR_SHL: return (uint16_t)(a << (b & 0x0Fu));
    case DP_DS3_OPERATOR_MOD: return b != 0u ? (uint16_t)(a % b) : 0u;
    case DP_DS3_OPERATOR_POW: {
        /* Square-and-multiply. Products are computed modulo 2^32 and then
         * truncated to 16 bits, which is exactly a^b mod 2^16; the old loop
         * could run b (up to 65,535) times and relied on signed overflow. */
        uint16_t result = 1u;

        while (b != 0u) {
            if ((b & 1u) != 0u) {
                result = (uint16_t)((uint32_t)result * (uint32_t)a);
            }
            a = (uint16_t)((uint32_t)a * (uint32_t)a);
            b = (uint16_t)(b >> 1);
        }
        return result;
    }
    default: return 0u;
    }
}

static void ds3_delay(dp_ds3_t *vm, uint32_t ms)
{
    if (vm->ops.delay_ms != NULL) {
        vm->ops.delay_ms(ms);
    }
}

/* $_PAYLOAD_PARSE_SPEED is compiler-reserved but undocumented. DuckyPrime
 * defines the only safe opt-in behavior available without a unit: when the
 * payload sets a non-zero value, wait min(value, cap) milliseconds before
 * each instruction it asks the VM to parse. Payload DELAY instructions still
 * add their own exact delay. Zero performs no callback at all, so default
 * payloads are byte-for-byte and timing-for-timing unchanged. */
static void ds3_parse_throttle(dp_ds3_t *vm)
{
    uint32_t ms;

    if (vm->payload_parse_speed == 0u) {
        return;
    }
    ms = vm->payload_parse_speed;
    if (ms > DP_DS3_PARSE_SPEED_CAP_MS) {
        ms = DP_DS3_PARSE_SPEED_CAP_MS;
    }
    ds3_delay(vm, ms);
}

static void ds3_release_all(dp_ds3_t *vm)
{
    if (vm->ops.release_all != NULL) {
        vm->ops.release_all();
    }
}

static void ds3_emit_key(dp_ds3_t *vm, uint8_t modifier, uint8_t keycode)
{
    if (vm->ops.key == NULL || (modifier == 0u && keycode == 0u)) {
        return;
    }
    vm->ops.key(modifier, keycode);
    if (vm->jitter_enabled != 0u && vm->jitter_max != 0u &&
        vm->ops.delay_ms != NULL) {
        vm->ops.delay_ms((uint32_t)ds3_rand_range(vm, 0u, vm->jitter_max));
    }
}

static void ds3_type_char(dp_ds3_t *vm, char c)
{
    uint8_t key = 0u;
    uint8_t mod = 0u;

    if (c >= 'a' && c <= 'z') {
        key = (uint8_t)(0x04u + (uint8_t)(c - 'a'));
    } else if (c >= 'A' && c <= 'Z') {
        key = (uint8_t)(0x04u + (uint8_t)(c - 'A'));
        mod = 0x02u;
    } else if (c >= '1' && c <= '9') {
        key = (uint8_t)(0x1Eu + (uint8_t)(c - '1'));
    } else if (c == '0') {
        key = 0x27u;
    } else {
        switch (c) {
        case ' ': key = 0x2Cu; break;
        case '\n': case '\r': key = 0x28u; break;
        case '\t': key = 0x2Bu; break;
        case '-': key = 0x2Du; break;
        case '=': key = 0x2Eu; break;
        case '[': key = 0x2Fu; break;
        case ']': key = 0x30u; break;
        case '\\': key = 0x31u; break;
        case ';': key = 0x33u; break;
        case '\'': key = 0x34u; break;
        case '`': key = 0x35u; break;
        case ',': key = 0x36u; break;
        case '.': key = 0x37u; break;
        case '/': key = 0x38u; break;
        case '!': key = 0x1Eu; mod = 0x02u; break;
        case '@': key = 0x1Fu; mod = 0x02u; break;
        case '#': key = 0x20u; mod = 0x02u; break;
        case '$': key = 0x21u; mod = 0x02u; break;
        case '%': key = 0x22u; mod = 0x02u; break;
        case '^': key = 0x23u; mod = 0x02u; break;
        case '&': key = 0x24u; mod = 0x02u; break;
        case '*': key = 0x25u; mod = 0x02u; break;
        case '(': key = 0x26u; mod = 0x02u; break;
        case ')': key = 0x27u; mod = 0x02u; break;
        case '_': key = 0x2Du; mod = 0x02u; break;
        case '+': key = 0x2Eu; mod = 0x02u; break;
        case '{': key = 0x2Fu; mod = 0x02u; break;
        case '}': key = 0x30u; mod = 0x02u; break;
        case '|': key = 0x31u; mod = 0x02u; break;
        case ':': key = 0x33u; mod = 0x02u; break;
        case '"': key = 0x34u; mod = 0x02u; break;
        case '~': key = 0x35u; mod = 0x02u; break;
        case '<': key = 0x36u; mod = 0x02u; break;
        case '>': key = 0x37u; mod = 0x02u; break;
        case '?': key = 0x38u; mod = 0x02u; break;
        default: return;
        }
    }
    ds3_emit_key(vm, mod, key);
}

/* INJECT_VAR takes a scancode. Internal *_ASCII random variables are the one
 * exception: they generate a printable character and type it. */
static void ds3_inject_var(dp_ds3_t *vm, uint16_t address)
{
    uint16_t value;

    if (ds3_is_ascii_random(address)) {
        ds3_type_char(vm, ds3_random_ascii(vm, address));
        return;
    }
    if (ds3_is_key_random(address)) {
        value = ds3_random_key(vm, address);
    } else {
        value = ds3_read_var(vm, address);
    }
    ds3_emit_key(vm, (uint8_t)(value >> 8), (uint8_t)(value & 0xFFu));
}

static uint16_t ds3_skip_if(dp_ds3_t *vm, uint16_t pc, uint16_t block)
{
    uint16_t i;

    for (i = (uint16_t)(pc + 6u);
         (uint32_t)i + 4u <= vm->source.length && !vm->io_error; i++) {
        if (ds3_u16(vm, i) == DP_DS3_I_END_IF &&
            ds3_u16(vm, (uint16_t)(i + 2u)) == block) {
            return (uint16_t)(i + 4u);
        }
    }
    return vm->source.length;
}

static uint16_t ds3_skip_button(dp_ds3_t *vm, uint16_t pc, uint16_t block)
{
    uint16_t i;

    for (i = (uint16_t)(pc + 4u);
         (uint32_t)i + 4u <= vm->source.length && !vm->io_error; i++) {
        if (ds3_u16(vm, i) == DP_DS3_I_END_BUTTON &&
            ds3_u16(vm, (uint16_t)(i + 2u)) == block) {
            return (uint16_t)(i + 4u);
        }
    }
    return vm->source.length;
}

/* ATTACKMODE MAN_/PROD_/SERIAL_ operands are variable indices, one per
 * character, terminated by the same marker word. Capture up to max bytes;
 * the marker is consumed even when the string is longer. */
static void ds3_read_identity(dp_ds3_t *vm, uint16_t *i, uint16_t marker,
                              char *buf, uint8_t max, uint8_t *out_len)
{
    uint8_t count = 0u;

    *i = (uint16_t)(*i + 2u);
    while (!vm->io_error && ds3_avail(vm, *i, 2u)) {
        uint16_t index = ds3_u16(vm, *i);
        uint16_t value;

        if (vm->io_error) {
            /* Do not read again or store a zero-derived character after the
             * source has failed; the caller discards the whole ATTACKMODE. */
            break;
        }
        if (index == marker) {
            break;
        }
        value = ds3_read_var(vm, index);
        if (count < max) {
            buf[count] = (char)(uint8_t)(value & 0xFFu);
            count++;
        }
        *i = (uint16_t)(*i + 2u);
    }
    buf[count] = '\0';
    if (out_len != NULL) {
        *out_len = count;
    }
    if (!vm->io_error && ds3_avail(vm, *i, 2u)) {
        *i = (uint16_t)(*i + 2u);
    }
}

static void ds3_default_string(char *dst, uint8_t capacity, uint8_t *len,
                               const char *src)
{
    uint8_t i = 0u;

    while (src[i] != '\0' && i < capacity) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
    *len = i;
}

static uint16_t ds3_attackmode(dp_ds3_t *vm, uint16_t pc, uint16_t mode)
{
    uint16_t i = (uint16_t)(pc + 2u);
    uint16_t vid = vm->current_vid;
    uint16_t pid = vm->current_pid;
    uint8_t operands = 0u;

    while (!vm->io_error && ds3_avail(vm, i, 2u)) {
        uint16_t word = ds3_u16(vm, i);

        if (word == DP_DS3_I_ATTACK_OFF || word == DP_DS3_I_ATTACK_HID ||
            word == DP_DS3_I_ATTACK_STORAGE || word == DP_DS3_I_ATTACK_COMBO) {
            i = (uint16_t)(i + 2u);
            break;
        }
        if (word == DP_DS3_I_ATTACK_VID && ds3_avail(vm, i, 4u)) {
            vid = ds3_read_var(vm, ds3_u16(vm, (uint16_t)(i + 2u)));
            operands = (uint8_t)(operands | DP_DS3_ATTACKMODE_VID);
            i = (uint16_t)(i + 4u);
            continue;
        }
        if (word == DP_DS3_I_ATTACK_PID && ds3_avail(vm, i, 4u)) {
            pid = ds3_read_var(vm, ds3_u16(vm, (uint16_t)(i + 2u)));
            operands = (uint8_t)(operands | DP_DS3_ATTACKMODE_PID);
            i = (uint16_t)(i + 4u);
            continue;
        }
        if (word == DP_DS3_I_ATTACK_MAN) {
            ds3_read_identity(vm, &i, word, vm->manufacturer,
                              DP_DS3_MANUFACTURER_MAX, &vm->manufacturer_len);
            operands = (uint8_t)(operands | DP_DS3_ATTACKMODE_MAN);
            continue;
        }
        if (word == DP_DS3_I_ATTACK_PROD) {
            ds3_read_identity(vm, &i, word, vm->product,
                              DP_DS3_PRODUCT_MAX, &vm->product_len);
            operands = (uint8_t)(operands | DP_DS3_ATTACKMODE_PROD);
            continue;
        }
        if (word == DP_DS3_I_ATTACK_SERIAL) {
            ds3_read_identity(vm, &i, word, vm->serial,
                              DP_DS3_SERIAL_MAX, &vm->serial_len);
            operands = (uint8_t)(operands | DP_DS3_ATTACKMODE_SERIAL);
            continue;
        }
        i = (uint16_t)(i + 2u);
    }

    /* A source failure mid-parameter-list must not apply a half-parsed
     * identity or tell the platform to change modes. */
    if (vm->io_error) {
        return vm->source.length;
    }

    /* A bare or partial ATTACKMODE falls back to the per-mode default
     * identity, matching the Payload Studio snippets (03EB:2401 HID,
     * 03EB:2403 STORAGE, 03EB:2422 HID+STORAGE). SAVE/RESTORE_ATTACKMODE is
     * the documented way to carry an identity across a mode change. */
    if ((operands & DP_DS3_ATTACKMODE_VID) == 0u) {
        vid = DP_DS3_MODE_DEFAULT_VID;
    }
    if ((operands & DP_DS3_ATTACKMODE_PID) == 0u) {
        pid = dp_ds3_mode_default_pid(mode);
    }
    if ((operands & DP_DS3_ATTACKMODE_MAN) == 0u) {
        ds3_default_string(vm->manufacturer, DP_DS3_MANUFACTURER_MAX,
                           &vm->manufacturer_len,
                           DP_DS3_MODE_DEFAULT_MANUFACTURER);
    }
    if ((operands & DP_DS3_ATTACKMODE_PROD) == 0u) {
        ds3_default_string(vm->product, DP_DS3_PRODUCT_MAX,
                           &vm->product_len, DP_DS3_MODE_DEFAULT_PRODUCT);
    }
    if ((operands & DP_DS3_ATTACKMODE_SERIAL) == 0u) {
        ds3_default_string(vm->serial, DP_DS3_SERIAL_MAX, &vm->serial_len,
                           DP_DS3_MODE_DEFAULT_SERIAL);
    }

    vm->current_attackmode = mode;
    vm->current_vid = vid;
    vm->current_pid = pid;
    vm->attackmode_operands = operands;
    if (vm->ops.attackmode != NULL) {
        vm->ops.attackmode(mode);
    }
    return i;
}

bool dp_ds3_init_source(dp_ds3_t *vm, const dp_ds3_source_t *source,
                        const dp_ds3_ops_t *ops, uint16_t os_value)
{
    uint16_t i;
    uint16_t var_index;

    if (vm == NULL || source == NULL || ops == NULL || source->length < 2u ||
        (source->data == NULL && source->read == NULL)) {
        return false;
    }

    memset(vm, 0, sizeof(*vm));
    vm->source = *source;
    vm->ops = *ops;
    vm->os = os_value;
    vm->rand_state = 0xA5A5F00Du ^ (uint32_t)source->length ^
                     ((uint32_t)os_value << 16);
    if (vm->rand_state == 0u) {
        vm->rand_state = 0xA5A5F00Du;
    }
    vm->random_seed = (uint16_t)((vm->rand_state >> 16) ^ vm->rand_state);
    vm->pc = 0u;

    vm->button_enabled = 1u;
    vm->button_timeout = 1000u;
    vm->system_leds_enabled = 1u;
    vm->storage_leds_enabled = 1u;
    vm->injecting_leds_enabled = 1u;
    vm->exfil_leds_enabled = 1u;
    vm->storage_activity_timeout = 1000u;
    vm->jitter_max = 20u;
    vm->random_min = 0u;
    vm->random_max = 9u;
    /* Stored endian-swapped, matching $_CURRENT_VID/PID documentation and
     * the compiler's literal VID_/PID_ pool representation. */
    vm->current_vid = DP_DS3_MODE_DEFAULT_VID;
    vm->current_pid = DP_DS3_MODE_DEFAULT_PID_HID;
    vm->current_attackmode = DP_ATTACKMODE_HID;

    /* Optional initial constant pool: E8E8 <values> E8E8. Values are stored
     * byte-swapped relative to the stream word. The first word read also
     * validates a streamed source before any instruction can run. */
    if (ds3_u16(vm, 0u) == DP_DS3_I_DELIMITER) {
        i = 2u;
        var_index = 1u;
        while (!vm->io_error && (uint32_t)i + 2u <= vm->source.length &&
               ds3_u16(vm, i) != DP_DS3_I_DELIMITER) {
            if (var_index < DP_DS3_MAX_VARS) {
                vm->vars[var_index] = ds3_bswap16(ds3_u16(vm, i));
                var_index++;
            }
            i = (uint16_t)(i + 2u);
        }
        if (vm->io_error) {
            return false;
        }
        if ((uint32_t)i + 2u <= vm->source.length) {
            i = (uint16_t)(i + 2u);
        }
        vm->pc = i;
    }
    if (vm->io_error) {
        return false;
    }

    vm->code_start = vm->pc;
    vm->valid = true;
    return true;
}

bool dp_ds3_init(dp_ds3_t *vm, const uint8_t *payload, uint16_t length,
                 const dp_ds3_ops_t *ops, uint16_t os_value)
{
    dp_ds3_source_t source;

    if (payload == NULL) {
        return false;
    }
    source.data = payload;
    source.read = NULL;
    source.ctx = NULL;
    source.length = length;
    return dp_ds3_init_source(vm, &source, ops, os_value);
}

bool dp_ds3_peek_first_attackmode_source(dp_ds3_t *scratch,
                                         const dp_ds3_source_t *source,
                                         uint32_t seed,
                                         dp_ds3_first_attackmode_t *out)
{
    dp_ds3_ops_t ops;
    dp_ds3_t *vm = scratch;
    uint16_t op;
    uint16_t mode;

    if (vm == NULL || source == NULL || out == NULL || source->length < 2u) {
        return false;
    }
    memset(&ops, 0, sizeof(ops));
    if (!dp_ds3_init_source(vm, source, &ops, 0u)) {
        return false;
    }
    /* Match the runtime VM's identity draws when it is initialized with the
     * same boot seed. */
    dp_ds3_set_seed(vm, seed);
    if ((uint32_t)vm->code_start + 2u > vm->source.length) {
        return false;
    }
    op = ds3_u16(vm, vm->code_start);
    if (vm->io_error) {
        return false;
    }
    switch (op) {
    case DP_DS3_I_ATTACK_OFF: mode = DP_ATTACKMODE_OFF; break;
    case DP_DS3_I_ATTACK_HID: mode = DP_ATTACKMODE_HID; break;
    case DP_DS3_I_ATTACK_STORAGE: mode = DP_ATTACKMODE_STORAGE; break;
    case DP_DS3_I_ATTACK_COMBO: mode = DP_ATTACKMODE_COMBO; break;
    default: return false;
    }

    /* Reuse the runtime parser so VID/PID and string operands are decoded
     * exactly as the VM will decode them. */
    (void)ds3_attackmode(vm, vm->code_start, mode);
    if (vm->io_error) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->mode = mode;
    out->vid = vm->current_vid;
    out->pid = vm->current_pid;
    memcpy(out->manufacturer, vm->manufacturer, sizeof(out->manufacturer));
    memcpy(out->product, vm->product, sizeof(out->product));
    memcpy(out->serial, vm->serial, sizeof(out->serial));
    out->manufacturer_len = vm->manufacturer_len;
    out->product_len = vm->product_len;
    out->serial_len = vm->serial_len;
    /* Defaults are always filled in; only explicit operands count as an
     * identity that the pre-USB path must apply itself. */
    out->has_identity = vm->attackmode_operands != 0u;
    return true;
}

bool dp_ds3_peek_first_attackmode(dp_ds3_t *scratch, const uint8_t *payload,
                                  uint16_t length, uint32_t seed,
                                  dp_ds3_first_attackmode_t *out)
{
    dp_ds3_source_t source;

    if (payload == NULL) {
        return false;
    }
    source.data = payload;
    source.read = NULL;
    source.ctx = NULL;
    source.length = length;
    return dp_ds3_peek_first_attackmode_source(scratch, &source, seed, out);
}

bool dp_ds3_peek_attackmode(dp_ds3_t *scratch, const uint8_t *payload,
                            uint16_t length, uint32_t seed, uint16_t *mode)
{
    dp_ds3_first_attackmode_t parsed;

    if (mode == NULL ||
        !dp_ds3_peek_first_attackmode(scratch, payload, length, seed,
                                      &parsed)) {
        return false;
    }
    *mode = parsed.mode;
    return true;
}

bool dp_ds3_peek_attackmode_source(dp_ds3_t *scratch,
                                   const dp_ds3_source_t *source,
                                   uint32_t seed, uint16_t *mode)
{
    dp_ds3_first_attackmode_t parsed;

    if (mode == NULL ||
        !dp_ds3_peek_first_attackmode_source(scratch, source, seed, &parsed)) {
        return false;
    }
    *mode = parsed.mode;
    return true;
}

void dp_ds3_stop(dp_ds3_t *vm)
{
    if (vm != NULL) {
        vm->stopped = true;
    }
}

void dp_ds3_set_seed(dp_ds3_t *vm, uint32_t seed)
{
    if (vm == NULL) {
        return;
    }
    vm->rand_state = seed != 0u ? seed : 0xA5A5F00Du;
    vm->random_seed =
        (uint16_t)((vm->rand_state >> 16) ^ vm->rand_state);
}

/* A physical press while the payload runs. A user BUTTON_DEF is called like
 * a subroutine (the interrupted pc is restored at its END_BUTTON); without
 * one the MK2 default is arming mode, which stops injection. Presses while a
 * handler is already running are ignored, and WAIT_FOR_BUTTON_PRESS consumes
 * its own presses in the platform callback (poll is not called while it
 * blocks). */
static void ds3_button_press(dp_ds3_t *vm)
{
    if (vm->button_running || !vm->button_enabled) {
        return;
    }
    if (vm->button_user_defined) {
        vm->button_return_pc = vm->pc;
        vm->button_return_end = vm->button_handler_end;
        /* A handler is a subroutine but never consumes the main payload's
         * CALL frames; RETURN at this depth exits the handler instead. */
        vm->button_call_base = vm->call_depth;
        vm->pc = vm->button_handler_pc;
        vm->button_running = true;
        return;
    }
    if (vm->ops.button_default != NULL) {
        vm->ops.button_default();
    }
    vm->stopped = true;
}

/* Leave a BUTTON_DEF body and resume the interrupted payload, discarding any
 * frames the handler left on the shared call stack. */
static void ds3_end_button_handler(dp_ds3_t *vm)
{
    uint16_t resume = vm->button_return_pc;

    vm->call_depth = vm->button_call_base;
    vm->button_running = false;
    vm->pc = resume;
}

bool dp_ds3_run(dp_ds3_t *vm)
{
    if (vm == NULL || !vm->valid) {
        return false;
    }

    while ((uint32_t)vm->pc + 2u <= vm->source.length && !vm->stopped &&
           !vm->io_error) {
        uint16_t pc;
        uint16_t op;

        /* Returning from a BUTTON_DEF body. A jump inside the handler that
         * lands past its END_BUTTON also returns instead of running into the
         * rest of the payload. */
        /* A handler that CALLs a function located after its END_BUTTON is
         * executing a callee (depth above the handler base), so only the
         * handler's own depth treats a pc past the end as a return. */
        if (vm->button_running && vm->call_depth == vm->button_call_base &&
            vm->pc >= vm->button_return_end) {
            ds3_end_button_handler(vm);
        }

        if (vm->ops.poll != NULL &&
            (vm->ops.poll() & DP_DS3_POLL_BUTTON_PRESS) != 0u) {
            ds3_button_press(vm);
            /* The default button action (arming mode) stops injection
             * immediately; do not execute the next instruction. */
            if (vm->stopped) {
                break;
            }
        }

        ds3_parse_throttle(vm);

        if ((uint32_t)vm->pc + 2u > vm->source.length) {
            break;
        }
        pc = vm->pc;
        op = ds3_u16(vm, pc);
        if (vm->io_error) {
            break;
        }

        /* INJECT_MOD is a prefix. It applies to the next modifier-only word.
         * Delay chunks (and padding) between the prefix and that word are
         * executed without consuming the prefix; any other instruction
         * cancels it. */
        if (vm->inject_mod_pending != 0u) {
            if ((op >> 8) == 0u) {
                uint8_t value = (uint8_t)(op & 0xFFu);
                if (value == 0u) {
                    vm->pc = (uint16_t)(pc + 2u);
                    continue;
                }
                if (value <= 0x0Fu) {
                    vm->inject_mod_pending = 0u;
                    ds3_emit_key(vm, value, 0u);
                    vm->pc = (uint16_t)(pc + 2u);
                    continue;
                }
                ds3_delay(vm, (uint32_t)value);
                vm->pc = (uint16_t)(pc + 2u);
                continue;
            }
            vm->inject_mod_pending = 0u;
        }

        /* 0x0000 is padding (the compiler emits it after RESTORE lock
         * state); a zero delay is not emitted. */
        if (op == 0x0000u) {
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        /* Delay chunk: 0x00NN milliseconds. */
        if ((op >> 8) == 0u) {
            ds3_delay(vm, (uint32_t)(op & 0xFFu));
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        /* Raw HID key word: keycode in the high byte, modifier bits in the
         * low byte. This is the most frequent instruction in a keystroke
         * payload; no compiler instruction word satisfies this predicate, so
         * test it before the builtin chain. */
        {
            uint8_t keycode = (uint8_t)(op >> 8);
            uint8_t modifier = (uint8_t)(op & 0xFFu);

            if (keycode >= 0x04u && keycode <= 0x65u && modifier <= 0x0Fu) {
                ds3_emit_key(vm, modifier, keycode);
                vm->pc = (uint16_t)(pc + 2u);
                continue;
            }
        }

        if (op == DP_DS3_I_ASSIGN) {
            uint16_t dest;
            uint16_t s1;
            uint16_t s2;

            if (!ds3_avail(vm, pc, 8u)) {
                vm->pc = vm->source.length;
                break;
            }
            dest = ds3_u16(vm, (uint16_t)(pc + 2u));
            s1 = ds3_u16(vm, (uint16_t)(pc + 4u));
            s2 = ds3_u16(vm, (uint16_t)(pc + 6u));
            if (vm->io_error) {
                break;
            }
            if (s2 == 0u) {
                ds3_write_var(vm, dest, ds3_read_var(vm, s1));
                vm->pc = (uint16_t)(pc + 8u);
            } else {
                uint16_t eval;
                if (!ds3_avail(vm, pc, 10u)) {
                    vm->pc = vm->source.length;
                    break;
                }
                eval = ds3_u16(vm, (uint16_t)(pc + 8u));
                if (vm->io_error) {
                    break;
                }
                ds3_write_var(vm, dest,
                              ds3_eval_op(eval, ds3_read_var(vm, s1),
                                          ds3_read_var(vm, s2)));
                vm->pc = (uint16_t)(pc + 10u);
            }
            continue;
        }

        if (op == DP_DS3_I_IF) {
            uint16_t cond;
            uint16_t block;

            if (!ds3_avail(vm, pc, 6u)) {
                vm->pc = vm->source.length;
                break;
            }
            cond = ds3_u16(vm, (uint16_t)(pc + 2u));
            block = ds3_u16(vm, (uint16_t)(pc + 4u));
            if (vm->io_error) {
                break;
            }
            if (ds3_read_var(vm, cond) == 0u) {
                vm->pc = ds3_skip_if(vm, pc, block);
            } else {
                vm->pc = (uint16_t)(pc + 6u);
            }
            continue;
        }

        if (op == DP_DS3_I_END_IF) {
            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            vm->pc = (uint16_t)(pc + 4u);
            continue;
        }

        if (op == DP_DS3_I_GOTO || op == DP_DS3_I_CALL) {
            uint16_t raw;
            uint16_t target;
            uint32_t offset;

            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            raw = ds3_u16(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            if ((pc & 1u) != 0u) {
                /* Payload Studio's address post-pass only recognises
                 * F8F8/F7F7 words on its 2-byte group grid. A jump that starts
                 * at an odd byte offset (after KEYCODE or a low-level
                 * one-byte command) keeps its raw big-endian operand and never
                 * receives the constant-pool shift. Compensate for that
                 * compiler bug; also accept a correctly byte-swapped target in
                 * case a future compiler fixes the post-pass. */
                uint32_t shifted_value =
                    (uint32_t)raw + (uint32_t)(vm->code_start / 2u);
                uint16_t swapped = ds3_bswap16(raw);
                uint32_t shifted_offset =
                    shifted_value <= 0xFFFFu ? shifted_value * 2u : 0xFFFFFFFFu;
                uint32_t swapped_offset = (uint32_t)swapped * 2u;

                if (shifted_value <= 0xFFFFu &&
                    shifted_offset <= vm->source.length &&
                    (vm->code_start == 0u ||
                     shifted_offset >= vm->code_start)) {
                    target = (uint16_t)shifted_value;
                } else if (swapped_offset <= vm->source.length &&
                           (vm->code_start == 0u ||
                            swapped_offset >= vm->code_start)) {
                    target = swapped;
                } else {
                    vm->pc = vm->source.length;
                    break;
                }
            } else {
                target = ds3_bswap16(raw);
            }
            offset = (uint32_t)target * 2u;
            /* A target exactly at the payload end is a valid terminal jump
             * (the compiler emits this for an ELSE/IF chain ending at EOF). */
            if (offset > vm->source.length ||
                (vm->code_start != 0u && offset < vm->code_start)) {
                vm->pc = vm->source.length;
                break;
            }
            if (op == DP_DS3_I_CALL) {
                if (vm->call_depth < DP_DS3_MAX_CALL_DEPTH) {
                    vm->call_stack[vm->call_depth] = (uint16_t)(pc + 4u);
                    vm->call_depth++;
                } else {
                    vm->pc = vm->source.length;
                    break;
                }
            }
            vm->pc = (uint16_t)offset;
            continue;
        }

        if (op == DP_DS3_I_RETURN) {
            if (vm->button_running &&
                vm->call_depth <= vm->button_call_base) {
                /* RETURN at the handler's own depth ends the handler; it
                 * must not pop a frame belonging to the main payload. */
                ds3_end_button_handler(vm);
            } else if (vm->call_depth > 0u) {
                vm->call_depth--;
                vm->pc = vm->call_stack[vm->call_depth];
            } else {
                vm->pc = (uint16_t)(pc + 2u);
            }
            continue;
        }

        if (op == DP_DS3_I_DELIMITER) {
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_RESTART_PAYLOAD) {
            ds3_release_all(vm);
            /* RESTART abandons any active BUTTON_DEF context as well as the
             * main call frames. */
            vm->button_running = false;
            vm->call_depth = 0u;
            vm->pc = vm->code_start;
            continue;
        }
        if (op == DP_DS3_OP_STOP_PAYLOAD) {
            vm->stopped = true;
            vm->pc = vm->source.length;
            continue;
        }
        if (op == DP_DS3_OP_RESET) {
            ds3_release_all(vm);
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_KEY_HOLD || op == DP_DS3_OP_KEY_RELEASE) {
            uint16_t key = 0u;
            bool with_key = false;

            /* HOLD/RELEASE lower to this opcode plus a [key, modifier] word.
             * A bare builtin line emits the opcode alone, so consume the
             * next word only when it is inside the compiler's operand
             * domain; otherwise the next instruction would be swallowed. */
            if (ds3_avail(vm, pc, 4u)) {
                uint16_t candidate = ds3_u16(vm, (uint16_t)(pc + 2u));

                if (dp_ds3_word_is_key_operand(candidate)) {
                    key = candidate;
                    with_key = true;
                }
            }
            if (vm->io_error) {
                break;
            }
            if (with_key) {
                if (op == DP_DS3_OP_KEY_HOLD) {
                    if (vm->ops.key_hold != NULL) {
                        vm->ops.key_hold((uint8_t)(key & 0xFFu),
                                         (uint8_t)(key >> 8));
                    }
                } else if (vm->ops.key_release != NULL) {
                    vm->ops.key_release((uint8_t)(key & 0xFFu),
                                        (uint8_t)(key >> 8));
                }
            }
            vm->pc = (uint16_t)(pc + (with_key ? 4u : 2u));
            continue;
        }

        if (op == DP_DS3_I_KEY_DOWN || op == DP_DS3_I_KEY_UP ||
            op == DP_DS3_I_MOD_DOWN || op == DP_DS3_I_MOD_UP) {
            uint8_t value;
            if (!ds3_avail(vm, pc, 3u)) {
                vm->pc = vm->source.length;
                break;
            }
            value = ds3_u8(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            if (op == DP_DS3_I_KEY_DOWN && vm->ops.key_down != NULL) {
                vm->ops.key_down(value);
            } else if (op == DP_DS3_I_KEY_UP && vm->ops.key_up != NULL) {
                vm->ops.key_up(value);
            } else if (op == DP_DS3_I_MOD_DOWN && vm->ops.modifier_down != NULL) {
                vm->ops.modifier_down(value);
            } else if (op == DP_DS3_I_MOD_UP && vm->ops.modifier_up != NULL) {
                vm->ops.modifier_up(value);
            }
            vm->pc = (uint16_t)(pc + 3u);
            continue;
        }

        if (op == DP_DS3_I_MOD_KEY_DOWN || op == DP_DS3_I_MOD_KEY_UP) {
            uint8_t modifier;
            uint8_t keycode;
            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            modifier = ds3_u8(vm, (uint16_t)(pc + 2u));
            keycode = ds3_u8(vm, (uint16_t)(pc + 3u));
            if (vm->io_error) {
                break;
            }
            if (op == DP_DS3_I_MOD_KEY_DOWN) {
                if (vm->ops.modifier_down != NULL) {
                    vm->ops.modifier_down(modifier);
                }
                if (vm->ops.key_down != NULL) {
                    vm->ops.key_down(keycode);
                }
            } else {
                if (vm->ops.key_up != NULL) {
                    vm->ops.key_up(keycode);
                }
                if (vm->ops.modifier_up != NULL) {
                    vm->ops.modifier_up(modifier);
                }
            }
            vm->pc = (uint16_t)(pc + 4u);
            continue;
        }

        if (op == DP_DS3_OP_DISABLE_BUTTON) {
            vm->button_enabled = 0u;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }
        if (op == DP_DS3_OP_ENABLE_BUTTON) {
            vm->button_enabled = 1u;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }
        if (op == DP_DS3_OP_ENABLE_SYSTEM_LEDS) {
            vm->system_leds_enabled = 1u;
            if (vm->ops.system_leds != NULL) {
                vm->ops.system_leds(1u);
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }
        if (op == DP_DS3_OP_DISABLE_SYSTEM_LEDS) {
            vm->system_leds_enabled = 0u;
            if (vm->ops.system_leds != NULL) {
                vm->ops.system_leds(0u);
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }
        if (op == DP_DS3_OP_LED_OFF || op == DP_DS3_OP_LED_G ||
            op == DP_DS3_OP_LED_R) {
            if (vm->ops.led != NULL) {
                vm->ops.led(op == DP_DS3_OP_LED_OFF ? DP_DS3_LED_OFF :
                            op == DP_DS3_OP_LED_G ? DP_DS3_LED_GREEN :
                            DP_DS3_LED_RED);
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_SAVE_HOST_KEYBOARD_LOCK_STATE) {
            ds3_sync_locks(vm);
            vm->saved_caps_lock_on = vm->caps_lock_on;
            vm->saved_num_lock_on = vm->num_lock_on;
            vm->saved_scroll_lock_on = vm->scroll_lock_on;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }
        if (op == DP_DS3_OP_RESTORE_HOST_KEYBOARD_LOCK_STATE) {
            if (vm->ops.restore_locks != NULL) {
                vm->ops.restore_locks(vm->saved_caps_lock_on,
                                      vm->saved_num_lock_on,
                                      vm->saved_scroll_lock_on);
            }
            vm->caps_lock_on = vm->saved_caps_lock_on;
            vm->num_lock_on = vm->saved_num_lock_on;
            vm->scroll_lock_on = vm->saved_scroll_lock_on;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_WAIT_FOR_BUTTON_PRESS) {
            if (vm->ops.wait_button != NULL) {
                vm->ops.wait_button();
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_SAVE_ATTACKMODE) {
            vm->saved_attackmode = vm->current_attackmode;
            vm->saved_vid = vm->current_vid;
            vm->saved_pid = vm->current_pid;
            memcpy(vm->saved_manufacturer, vm->manufacturer,
                   sizeof(vm->manufacturer));
            memcpy(vm->saved_product, vm->product, sizeof(vm->product));
            memcpy(vm->saved_serial, vm->serial, sizeof(vm->serial));
            vm->saved_manufacturer_len = vm->manufacturer_len;
            vm->saved_product_len = vm->product_len;
            vm->saved_serial_len = vm->serial_len;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }
        if (op == DP_DS3_OP_RESTORE_ATTACKMODE) {
            vm->current_attackmode = vm->saved_attackmode;
            vm->current_vid = vm->saved_vid;
            vm->current_pid = vm->saved_pid;
            memcpy(vm->manufacturer, vm->saved_manufacturer,
                   sizeof(vm->manufacturer));
            memcpy(vm->product, vm->saved_product, sizeof(vm->product));
            memcpy(vm->serial, vm->saved_serial, sizeof(vm->serial));
            vm->manufacturer_len = vm->saved_manufacturer_len;
            vm->product_len = vm->saved_product_len;
            vm->serial_len = vm->saved_serial_len;
            /* A restored identity must be re-applied even when the mode is
             * unchanged; tell the platform callback not to treat this as a
             * duplicate bare ATTACKMODE. */
            vm->attackmode_restore = 1u;
            if (vm->ops.attackmode != NULL) {
                vm->ops.attackmode(vm->current_attackmode);
            }
            vm->attackmode_restore = 0u;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_WAIT_FOR_CAPS_ON ||
            op == DP_DS3_OP_WAIT_FOR_CAPS_OFF ||
            op == DP_DS3_OP_WAIT_FOR_CAPS_CHANGE ||
            op == DP_DS3_OP_WAIT_FOR_NUM_ON ||
            op == DP_DS3_OP_WAIT_FOR_NUM_OFF ||
            op == DP_DS3_OP_WAIT_FOR_NUM_CHANGE ||
            op == DP_DS3_OP_WAIT_FOR_SCROLL_ON ||
            op == DP_DS3_OP_WAIT_FOR_SCROLL_OFF ||
            op == DP_DS3_OP_WAIT_FOR_SCROLL_CHANGE) {
            uint8_t lock;
            uint8_t mode;
            if (op == DP_DS3_OP_WAIT_FOR_CAPS_ON ||
                op == DP_DS3_OP_WAIT_FOR_CAPS_OFF ||
                op == DP_DS3_OP_WAIT_FOR_CAPS_CHANGE) {
                lock = DP_DS3_LOCK_INDEX_CAPS;
            } else if (op == DP_DS3_OP_WAIT_FOR_NUM_ON ||
                       op == DP_DS3_OP_WAIT_FOR_NUM_OFF ||
                       op == DP_DS3_OP_WAIT_FOR_NUM_CHANGE) {
                lock = DP_DS3_LOCK_INDEX_NUM;
            } else {
                lock = DP_DS3_LOCK_INDEX_SCROLL;
            }
            if (op == DP_DS3_OP_WAIT_FOR_CAPS_ON ||
                op == DP_DS3_OP_WAIT_FOR_NUM_ON ||
                op == DP_DS3_OP_WAIT_FOR_SCROLL_ON) {
                mode = DP_DS3_LOCK_WAIT_ON;
            } else if (op == DP_DS3_OP_WAIT_FOR_CAPS_OFF ||
                       op == DP_DS3_OP_WAIT_FOR_NUM_OFF ||
                       op == DP_DS3_OP_WAIT_FOR_SCROLL_OFF) {
                mode = DP_DS3_LOCK_WAIT_OFF;
            } else {
                mode = DP_DS3_LOCK_WAIT_CHANGE;
            }
            if (vm->ops.wait_lock != NULL) {
                vm->ops.wait_lock(lock, mode);
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_WAIT_FOR_STORAGE_ACTIVITY ||
            op == DP_DS3_OP_WAIT_FOR_STORAGE_INACTIVITY) {
            if (vm->ops.wait_storage != NULL) {
                vm->ops.wait_storage(
                    op == DP_DS3_OP_WAIT_FOR_STORAGE_ACTIVITY ? 1u : 0u);
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_OP_HIDE_PAYLOAD || op == DP_DS3_OP_RESTORE_PAYLOAD) {
            if (vm->ops.storage_hide != NULL) {
                vm->ops.storage_hide(op == DP_DS3_OP_HIDE_PAYLOAD ? 1u : 0u);
            }
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_I_BUTTON_DEF) {
            uint16_t block;
            uint16_t after;

            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            block = ds3_u16(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            after = ds3_skip_button(vm, pc, block);
            if (vm->io_error) {
                break;
            }
            /* Remember the body for the next press and continue after it.
             * A definition encountered inside a running handler replaces
             * the handler for the next press, as on the MK2. */
            vm->button_user_defined = 1u;
            vm->button_handler_pc = (uint16_t)(pc + 4u);
            vm->button_handler_end = after;
            vm->pc = after;
            continue;
        }
        if (op == DP_DS3_I_END_BUTTON) {
            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            vm->pc = (uint16_t)(pc + 4u);
            /* End the active handler even if it left unbalanced CALL frames;
             * ds3_end_button_handler() restores the caller's depth. */
            if (vm->button_running &&
                vm->pc == vm->button_return_end) {
                ds3_end_button_handler(vm);
            }
            continue;
        }

        if (op == DP_DS3_I_INJECT_MOD) {
            vm->inject_mod_pending = 1u;
            vm->pc = (uint16_t)(pc + 2u);
            continue;
        }

        if (op == DP_DS3_I_INJECT_VAR) {
            uint16_t address;
            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            address = ds3_u16(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            ds3_inject_var(vm, address);
            vm->pc = (uint16_t)(pc + 4u);
            continue;
        }

        if (op == DP_DS3_I_EXFIL) {
            uint16_t address;
            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            address = ds3_u16(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            if (vm->ops.exfil != NULL) {
                vm->ops.exfil(ds3_read_var(vm, address));
            }
            vm->pc = (uint16_t)(pc + 4u);
            continue;
        }

        if (op == DP_DS3_I_KEYCODE) {
            uint8_t value;
            if (!ds3_avail(vm, pc, 3u)) {
                vm->pc = vm->source.length;
                break;
            }
            value = ds3_u8(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            ds3_emit_key(vm, 0u, value);
            vm->pc = (uint16_t)(pc + 3u);
            continue;
        }

        if (op == DP_DS3_I_DELAY_LONG) {
            uint32_t upper;
            uint32_t lower;
            if (!ds3_avail(vm, pc, 6u)) {
                vm->pc = vm->source.length;
                break;
            }
            upper = ds3_bswap16(ds3_u16(vm, (uint16_t)(pc + 2u)));
            lower = ds3_bswap16(ds3_u16(vm, (uint16_t)(pc + 4u)));
            if (vm->io_error) {
                break;
            }
            ds3_delay(vm, upper * 65535u + lower);
            vm->pc = (uint16_t)(pc + 6u);
            continue;
        }

        if (op == DP_DS3_I_DELAY_VAR) {
            uint16_t address;
            if (!ds3_avail(vm, pc, 4u)) {
                vm->pc = vm->source.length;
                break;
            }
            address = ds3_u16(vm, (uint16_t)(pc + 2u));
            if (vm->io_error) {
                break;
            }
            ds3_delay(vm, ds3_read_var(vm, address));
            vm->pc = (uint16_t)(pc + 4u);
            continue;
        }

        if (op == DP_DS3_I_ATTACK_OFF || op == DP_DS3_I_ATTACK_HID ||
            op == DP_DS3_I_ATTACK_STORAGE || op == DP_DS3_I_ATTACK_COMBO) {
            uint16_t mode = DP_ATTACKMODE_HID;
            if (op == DP_DS3_I_ATTACK_OFF) {
                mode = DP_ATTACKMODE_OFF;
            } else if (op == DP_DS3_I_ATTACK_STORAGE) {
                mode = DP_ATTACKMODE_STORAGE;
            } else if (op == DP_DS3_I_ATTACK_COMBO) {
                mode = DP_ATTACKMODE_COMBO;
            }
            vm->pc = ds3_attackmode(vm, pc, mode);
            continue;
        }

        /* Not a builtin and not a raw key word (handled above): skip the
         * unknown word. */
        vm->pc = (uint16_t)(pc + 2u);
    }

    /* The payload is finished (end, STOP_PAYLOAD, or a faulted jump). Never
     * leave a held key or modifier asserted on the host. */
    ds3_release_all(vm);
    return !vm->stopped && !vm->io_error;
}
