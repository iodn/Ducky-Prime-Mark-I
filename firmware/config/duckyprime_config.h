#ifndef DUCKYPRIME_CONFIG_H
#define DUCKYPRIME_CONFIG_H

/*
 * Board/build configuration. Core detection thresholds live in
 * duckyprime/os_detect.h and can be overridden with -D at build time.
 */

/* CPU core clock and delay calibration.
 *
 * DP_CPU_HZ is the actual core clock: 48 MHz in the default 48p1 build
 * (PLL0 CPU + separate 48 MHz PLL1 for USB). TIMEBASE= builds the original
 * 6 MHz OSC0/2 base, 12mhz selects OSC0/1 (12 MHz), and 48mhz is the retired
 * PLL0-CPU/PLL0-USB experiment.
 *
 * The frozen firmware calibrated platform_delay_ms()/platform_now_ms() at
 * 12,000 COUNT cycles per parameter-millisecond while the 6 MHz core counts
 * only 6,000 cycles per real millisecond. Every delay, LED phase and attach
 * window is therefore 2x its nominal wall time. DP_FROZEN_DELAY_SCALE keeps
 * that behavior explicitly, decoupled from the true CPU clock, until the
 * clock and HID timing are measured on hardware. A future nominal-timing
 * build can set the scale to 1.
 *
 * All timebase builds keep the same 2x scale (24,000 cycles/ms at 12 MHz,
 * 96,000 at 48 MHz), so wall-clock timing is preserved. In 48p1 the USB
 * clock is PLL1/1, so sysclk_enable_usb never reprograms the PLL0 that
 * clocks the CPU.
 *
 * Only the board delay helper uses these values; detection timing is
 * SOF-based. See docs/refactor/implementation.md.
 */
#if (defined(DP_TIMEBASE_48MHZ) && defined(DP_TIMEBASE_12MHZ)) || \
    (defined(DP_TIMEBASE_48MHZ) && defined(DP_TIMEBASE_48P1)) || \
    (defined(DP_TIMEBASE_12MHZ) && defined(DP_TIMEBASE_48P1))
#error "select only one timebase"
#endif
#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
#define DP_CPU_HZ 48000000u
#elif defined(DP_TIMEBASE_12MHZ)
#define DP_CPU_HZ 12000000u
#else
#define DP_CPU_HZ 6000000u
#endif

#define DP_FROZEN_DELAY_SCALE 2u

#ifndef DP_DELAY_CYCLES_PER_MS
#define DP_DELAY_CYCLES_PER_MS \
    (DP_FROZEN_DELAY_SCALE * (DP_CPU_HZ / 1000u))
#endif

#if DP_DELAY_CYCLES_PER_MS == 0u
#error "DP_DELAY_CYCLES_PER_MS must be nonzero"
#endif

#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
#if DP_CPU_HZ != 48000000u || DP_DELAY_CYCLES_PER_MS != 96000u
#error "48 MHz timebase requires 48 MHz and the frozen 2x delay scale"
#endif
#elif defined(DP_TIMEBASE_12MHZ)
#if DP_CPU_HZ != 12000000u || DP_DELAY_CYCLES_PER_MS != 24000u
#error "TIMEBASE=12mhz requires 12 MHz and the frozen 2x delay scale"
#endif
#else
#if DP_CPU_HZ != 6000000u || DP_DELAY_CYCLES_PER_MS != 12000u
#error "default timebase requires the true 6 MHz core and 2x delay scale"
#endif
#endif

#endif /* DUCKYPRIME_CONFIG_H */
