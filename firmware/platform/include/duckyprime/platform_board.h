#ifndef DUCKYPRIME_PLATFORM_BOARD_H
#define DUCKYPRIME_PLATFORM_BOARD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void platform_init(void);
void platform_board_init(void);
void platform_led_on(uint8_t index);
void platform_led_off(uint8_t index);

/* Milestone-1 test signal: blink LED1 `code` times (250 ms on/off). */
void platform_led_blink_code(uint8_t code);

/* Rubber Ducky v1 button on PA13 (active low). */
bool platform_button_pressed(void);

/* Busy delay in main context. The USB interrupt keeps running. */
void platform_delay_ms(uint16_t ms);

/* Monotonic millisecond counter accumulated from the CPU cycle counter.
 * It must be called at least once per COUNT wrap (~6 minutes at 12 MHz) so
 * the accumulator remains exact; the button wait polls it every 10 ms.
 * Use unsigned subtraction for intervals. */
uint32_t platform_now_ms(void);

/* Raw free-running CPU cycle counter. Mix into boot-time entropy; its value
 * depends on bootloader/SD timing and is not monotonic across resets. */
uint32_t platform_cycle_count(void);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_PLATFORM_BOARD_H */
