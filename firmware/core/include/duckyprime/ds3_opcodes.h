/*
 * DuckyPrime — DS3 stream words that are not part of the generated
 * Payload Studio tables (ds3_tokens.h).
 *
 * These are the compiler-internal instruction words, reserved constants,
 * low-level key/modifier commands and ATTACKMODE parameter markers. They are
 * shared by the VM (core/src/ds3.c) and the payload-format classifier
 * (core/src/payload.c) so both agree on the stream grammar.
 */
#ifndef DUCKYPRIME_DS3_OPCODES_H
#define DUCKYPRIME_DS3_OPCODES_H

#include <stdbool.h>
#include <stdint.h>

/* Reserved constants (host table is big-endian in the stream). */
#define DP_DS3_CONST_FALSE 0x6742u
#define DP_DS3_CONST_TRUE 0x6842u
#define DP_DS3_CONST_WINDOWS 0x6942u
#define DP_DS3_CONST_MACOS 0x7042u
#define DP_DS3_CONST_LINUX 0x7142u
#define DP_DS3_CONST_ANDROID 0x7242u
#define DP_DS3_CONST_IOS 0x7342u
#define DP_DS3_CONST_CHROMEOS 0x7442u

/* Internal instruction words not present in BUILTINSMap. */
#define DP_DS3_I_ASSIGN 0xE801u
#define DP_DS3_I_IF 0xEFEFu
#define DP_DS3_I_END_IF 0x1FF4u
#define DP_DS3_I_GOTO 0xF8F8u
#define DP_DS3_I_CALL 0xF7F7u
#define DP_DS3_I_RETURN 0xFDFDu
#define DP_DS3_I_DELIMITER 0xE8E8u
#define DP_DS3_I_INJECT_VAR 0xE9E9u
#define DP_DS3_I_INJECT_MOD 0xE6E9u
#define DP_DS3_I_KEYCODE 0xE9E8u
#define DP_DS3_I_DELAY_LONG 0xE8E9u
#define DP_DS3_I_DELAY_VAR 0xE7E9u
#define DP_DS3_I_EXFIL 0xF6E9u
#define DP_DS3_I_BUTTON_DEF 0xEAEEu
#define DP_DS3_I_END_BUTTON 0xEBF4u

/* Low-level key/modifier commands. */
#define DP_DS3_I_KEY_DOWN 0x0AEAu
#define DP_DS3_I_KEY_UP 0x0BEAu
#define DP_DS3_I_MOD_DOWN 0x0CEAu
#define DP_DS3_I_MOD_KEY_DOWN 0x0DEAu
#define DP_DS3_I_MOD_KEY_UP 0x0EEAu
#define DP_DS3_I_MOD_UP 0x0FEAu

/* ATTACKMODE parameter markers. */
#define DP_DS3_I_ATTACK_OFF 0xF0F0u
#define DP_DS3_I_ATTACK_HID 0xF1F1u
#define DP_DS3_I_ATTACK_STORAGE 0xF2F2u
#define DP_DS3_I_ATTACK_COMBO 0xF3F3u
#define DP_DS3_I_ATTACK_VID 0xF5F5u
#define DP_DS3_I_ATTACK_PID 0xF6F6u
#define DP_DS3_I_ATTACK_MAN 0xF9F9u
#define DP_DS3_I_ATTACK_PROD 0xFAFAu
#define DP_DS3_I_ATTACK_SERIAL 0xFBFBu

/* True when `word` can be the two-byte operand that HOLD/RELEASE emits after
 * KEY_HOLD/KEY_RELEASE. The compiler stores a [keycode, modifier] pair:
 * keycode 0 for a standalone modifier, otherwise a keyboard-page HID usage
 * (0x04..0xE7); the modifier is a sum of the US map's left SHIFT/CTRL/ALT/GUI
 * bits (0x00..0x0F).
 *
 * No compiler opcode/operator word satisfies both tests. Every such word with
 * a low byte <= 0x0F has high byte 0xE8 (ASSIGN 0xE801 and the operators
 * 0xE802..0xE80E), outside the keycode range. The low-level command words are
 * 0x0AEA..0x0FEA; their low bytes 0xEA..0xEF already fail the modifier test
 * (their high bytes 0x0A..0x0F would otherwise look like letter keycodes).
 *
 * US language map scope: this predicate matches the official US map's
 * left-modifier domain. HID right-modifier bits 0x10/0x20/0x40/0x80 are not
 * emitted by the inspected US map. A future language pack using them would be
 * rejected here, so KEY_HOLD/KEY_RELEASE would take the bare path and decode
 * the intended operand as the next instruction. Supporting such a pack needs
 * a separate, evidence-backed grammar change.
 *
 * Two instruction spaces still overlap this predicate by construction: a raw
 * key word (0xkkm) and a 0x00NN delay/padding word (including NN <= 0x0F). A
 * bare KEY_HOLD followed by such a word is ambiguous with the operand form and
 * is decoded as the operand form, which is what every compiler-emitted
 * HOLD/RELEASE produces. */
static inline bool dp_ds3_word_is_key_operand(uint16_t word)
{
    uint8_t keycode = (uint8_t)(word >> 8);
    uint8_t modifier = (uint8_t)(word & 0xFFu);

    return modifier <= 0x0Fu &&
           (keycode == 0u || (keycode >= 0x04u && keycode <= 0xE7u));
}

#endif /* DUCKYPRIME_DS3_OPCODES_H */
