#include "duckyprime/platform_board.h"

#include <avr32/io.h>

#include "duckyprime/platform_usb.h"
#include "board.h"
#include "compiler.h"
#include "duckyprime_config.h"
#include "flashc.h"
#include "gpio.h"
#include "intc.h"
#include "led.h"
#include "sleepmgr.h"
#include "sysclk.h"

/* DP_CPU_HZ is the actual core clock. Platform delays use the separate
 * DP_DELAY_CYCLES_PER_MS scale (2x nominal) so wall-clock timing is frozen
 * while the clock value stays truthful. The OS detector does not use either
 * value: it is SOF-based. */
#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
#if DP_CPU_HZ != 48000000u
#error "48 MHz timebase requires DP_CPU_HZ == 48 MHz"
#endif
#if DP_DELAY_CYCLES_PER_MS != 96000u
#error "48 MHz timebase requires the frozen-delay scale (96,000 cycles/ms)"
#endif
#if CONFIG_SYSCLK_SOURCE != SYSCLK_SRC_PLL0
#error "48 MHz timebase requires PLL0 as the system clock"
#endif
#if CONFIG_SYSCLK_CPU_DIV != 0 || CONFIG_SYSCLK_PBA_DIV != 0 || \
    CONFIG_SYSCLK_PBB_DIV != 0
#error "48 MHz timebase requires /1 CPU and PBx dividers"
#endif
/* DP_TIMEBASE_48P1 has all shifts 0, so sysclk_init skips
 * sysclk_set_prescalers(). platform_init explicitly writes CKSEL=0 with
 * FWS=1 before PLL0 is selected; the static build check verifies that store. */
#if (((BOARD_OSC0_HZ / 1000u) * CONFIG_PLL0_MUL / CONFIG_PLL0_DIV) >> \
     CONFIG_SYSCLK_CPU_DIV) != (DP_CPU_HZ / 1000u)
#error "DP_CPU_HZ does not match the configured core clock"
#endif
#else
#if CONFIG_SYSCLK_SOURCE != SYSCLK_SRC_OSC0
#error "default timebase requires OSC0 as the system clock"
#endif
#if ((BOARD_OSC0_HZ / 1000u) >> CONFIG_SYSCLK_CPU_DIV) != (DP_CPU_HZ / 1000u)
#error "DP_CPU_HZ does not match the configured core clock"
#endif
#endif /* 48 MHz timebase */

/* USB clocking is 48 MHz in every build. 48p1 moves USB to PLL1 so
 * sysclk_enable_usb never reprograms the PLL0 that clocks the CPU. */
#if CONFIG_USBCLK_DIV != 1
#error "USB clock divider must remain 1"
#endif
#if defined(DP_TIMEBASE_48P1)
#if CONFIG_USBCLK_SOURCE != USBCLK_SRC_PLL1
#error "DP_TIMEBASE_48P1 requires USB on PLL1"
#endif
#if CONFIG_PLL1_SOURCE != PLL_SRC_OSC0 || CONFIG_PLL1_MUL != 8 || \
    CONFIG_PLL1_DIV != 2
#error "DP_TIMEBASE_48P1 requires PLL1 = OSC0 * 8 / 2"
#endif
#if (((BOARD_OSC0_HZ / 1000u) * CONFIG_PLL1_MUL / CONFIG_PLL1_DIV) / \
     CONFIG_USBCLK_DIV) != 48000u
#error "PLL1/USB clock must be 48 MHz"
#endif
#else
#if CONFIG_USBCLK_SOURCE != USBCLK_SRC_PLL0
#error "USB clock source must remain PLL0 in this timebase"
#endif
#if (((BOARD_OSC0_HZ / 1000u) * CONFIG_PLL0_MUL / CONFIG_PLL0_DIV) / \
     CONFIG_USBCLK_DIV) != 48000u
#error "PLL0/USB clock must remain 48 MHz"
#endif
#endif

/* Status-blink timing (frozen behavior; platform_delay_ms applies the legacy
 * delay calibration). */
#define DP_LED_BLINK_PHASE_MS 250u
#define DP_LED_BLINK_TAIL_MS 500u

void platform_init(void)
{
    irq_initialize_vectors();
    cpu_irq_enable();

    sleepmgr_init();
#if defined(DP_TIMEBASE_48P1)
    /* DIV=0 makes sysclk_init skip sysclk_set_prescalers(). Force OSC0,
     * set FWS=1, then explicitly write CKSEL=0 (/1) before PLL0 is
     * selected. OSC0 <= 12 MHz is safe at the previous wait state, and the
     * forced OSC0 also keeps the CPU off PLL0 during sysclk_init's PLL0
     * write. */
    osc_enable(0);
    osc_wait_ready(0);
    sysclk_set_source(SYSCLK_SRC_OSC0);
    flashc_set_bus_freq(48000000u);
    sysclk_set_prescalers(0, 0, 0);
#endif
    sysclk_init();
    board_init();

    platform_board_init();
}

void platform_board_init(void)
{
    LED_Off(LED0);
    LED_Off(LED1);
}

void platform_led_on(uint8_t index)
{
    if (index == 0u) {
        LED_On(LED0);
    } else {
        LED_On(LED1);
    }
}

void platform_led_off(uint8_t index)
{
    if (index == 0u) {
        LED_Off(LED0);
    } else {
        LED_Off(LED1);
    }
}

void platform_led_blink_code(uint8_t code)
{
    uint8_t i;

    if (code == 0u) {
        return;
    }
    for (i = 0; i < code; i++) {
        platform_led_on(1);
        platform_delay_ms(DP_LED_BLINK_PHASE_MS);
        platform_led_off(1);
        platform_delay_ms(DP_LED_BLINK_PHASE_MS);
    }
    platform_delay_ms(DP_LED_BLINK_TAIL_MS);
}

bool platform_button_pressed(void)
{
    /* EVK1101 board_init configures PA13 as an input; the switch is active
     * low and pulled up on the board. */
    return gpio_get_pin_value(AVR32_PIN_PA13) == 0;
}

/* Monotonic millisecond accumulator. The slow path is a separate function so
 * the sub-millisecond fast path does not pay the register save/restore its
 * divider needs. Only platform_delay_ms() and main-context code call this;
 * it is not ISR-reentrant (see platform_usb_on_storage_activity). */
static uint32_t s_now_last_count;
static uint32_t s_now_millis;
static bool s_now_initialized;

__attribute__((noinline))
static uint32_t platform_now_advance(uint32_t delta)
{
    uint32_t whole = delta / DP_DELAY_CYCLES_PER_MS;

    s_now_last_count += whole * DP_DELAY_CYCLES_PER_MS;
    s_now_millis += whole;
    return s_now_millis;
}

uint32_t platform_now_ms(void)
{
    uint32_t count = __builtin_mfsr(AVR32_COUNT);
    uint32_t delta;

    if (!s_now_initialized) {
        s_now_last_count = count;
        s_now_initialized = true;
        return s_now_millis;
    }
    delta = count - s_now_last_count;
    /* Fast path: below one millisecond the integer division is zero, so
     * last_count and millis are unchanged. The main loop and every VM
     * instruction call this function many times per millisecond through the
     * LED engine; skipping the divide and the accumulator stores keeps that
     * poll cheap. Identical result: whole is 0 exactly when delta <
     * DP_DELAY_CYCLES_PER_MS, and the skipped updates were last_count += 0
     * and millis += 0. */
    if (delta < (uint32_t)DP_DELAY_CYCLES_PER_MS) {
        return s_now_millis;
    }
    return platform_now_advance(delta);
}

uint32_t platform_cycle_count(void)
{
    return __builtin_mfsr(AVR32_COUNT);
}

void platform_delay_ms(uint16_t ms)
{
    uint16_t i;
    uint32_t cycles = DP_DELAY_CYCLES_PER_MS;

    if (ms == 0u) {
        platform_usb_task();
        return;
    }
    for (i = 0u; i < ms; i++) {
        uint32_t start = __builtin_mfsr(AVR32_COUNT);

        while ((uint32_t)(__builtin_mfsr(AVR32_COUNT) - start) < cycles) {
            /* USB interrupts continue to run. */
        }
        /* Let a pending mass-storage transfer make progress while the VM
         * sleeps; otherwise a host READ could time out during a long delay. */
        platform_usb_task();
    }
    /* Keep the monotonic millisecond accumulator fresh across long delays. */
    (void)platform_now_ms();
}
