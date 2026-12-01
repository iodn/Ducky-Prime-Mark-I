/**
 * \file
 *
 * \brief Chip-specific system clock manager configuration
 *
 * Copyright (C) 2011 Atmel Corporation. All rights reserved.
 *
 * \page License
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 * this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 * this list of conditions and the following disclaimer in the documentation
 * and/or other materials provided with the distribution.
 *
 * 3. The name of Atmel may not be used to endorse or promote products derived
 * from this software without specific prior written permission.
 *
 * 4. This software may only be redistributed and used in connection with an
 * Atmel AVR product.
 *
 * THIS SOFTWARE IS PROVIDED BY ATMEL "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT ARE
 * EXPRESSLY AND SPECIFICALLY DISCLAIMED. IN NO EVENT SHALL ATMEL BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */
#ifndef CONF_CLOCK_H_INCLUDED
#define CONF_CLOCK_H_INCLUDED

// ===== System Clock Source Options
// 48p1 is the default: CPU/PBx from PLL0 /1 (48 MHz) with USB on a separate
// 48 MHz PLL1, so the USB enable path never reprograms the PLL0 that clocks
// the CPU. TIMEBASE= selects the original 6 MHz OSC0/2 tree; 12mhz runs
// OSC0 /1 (12 MHz); 48mhz is the retired PLL0-CPU/PLL0-USB experiment. USB
// stays at 48 MHz in every configuration.
//#define CONFIG_SYSCLK_SOURCE        SYSCLK_SRC_RCSYS
#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
#define CONFIG_SYSCLK_SOURCE          SYSCLK_SRC_PLL0
#else
#define CONFIG_SYSCLK_SOURCE          SYSCLK_SRC_OSC0
#endif

// ===== PLL0 Options
#define CONFIG_PLL0_SOURCE            PLL_SRC_OSC0
//#define CONFIG_PLL0_SOURCE          PLL_SRC_OSC1
#define CONFIG_PLL0_MUL               8 /* Fpll = (Fclk * PLL_mul) / PLL_div */
#define CONFIG_PLL0_DIV               2 /* Fpll = (Fclk * PLL_mul) / PLL_div */

// ===== PLL1 Options
// Used only by TIMEBASE=48p1 for USB: 12 MHz * 8 / 2 = 48 MHz, independent
// of the PLL0 that clocks the CPU.
#if defined(DP_TIMEBASE_48P1)
#define CONFIG_PLL1_SOURCE            PLL_SRC_OSC0
#define CONFIG_PLL1_MUL               8
#define CONFIG_PLL1_DIV               2
#endif
//#define CONFIG_PLL1_SOURCE          PLL_SRC_OSC1

// ===== System Clock Bus Division Options
#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
#define CONFIG_SYSCLK_CPU_DIV		  0 /* 48 MHz PLL0 / 1 */
#define CONFIG_SYSCLK_PBA_DIV         0 /* 48 MHz PLL0 / 1 */
#define CONFIG_SYSCLK_PBB_DIV		  0 /* 48 MHz PLL0 / 1 */
#elif defined(DP_TIMEBASE_12MHZ)
#define CONFIG_SYSCLK_CPU_DIV		  0 /* 12 MHz OSC0 / 1 */
#define CONFIG_SYSCLK_PBA_DIV         0 /* 12 MHz OSC0 / 1 */
#define CONFIG_SYSCLK_PBB_DIV		  0 /* 12 MHz OSC0 / 1 */
#else
#define CONFIG_SYSCLK_CPU_DIV		  1 /* Fcpu = Fsys/(2 ^ CPU_div) */
#define CONFIG_SYSCLK_PBA_DIV         1 /* Fpba = Fsys/(2 ^ PBA_div) */
#define CONFIG_SYSCLK_PBB_DIV		  1 /* Fpbb = Fsys/(2 ^ PBB_div) */
#endif

// ===== Peripheral Clock Management Options
//#define CONFIG_SYSCLK_INIT_CPUMASK  ((1 << SYSCLK_SYSTIMER) | (1 << SYSCLK_OCD))
//#define CONFIG_SYSCLK_INIT_PBAMASK  (1 << SYSCLK_USART0)
//#define CONFIG_SYSCLK_INIT_PBBMASK  (1 << SYSCLK_HMATRIX)
//#define CONFIG_SYSCLK_INIT_HSBMASK  (1 << SYSCLK_MDMA_HSB)

// ===== USB Clock Source Options
// 48p1 moves USB to PLL1 so sysclk_enable_usb never rewrites the PLL0 that
// clocks the CPU. The old 48mhz and 12mhz/default builds keep USB on PLL0.
//#define CONFIG_USBCLK_SOURCE        USBCLK_SRC_OSC0
#if defined(DP_TIMEBASE_48P1)
#define CONFIG_USBCLK_SOURCE          USBCLK_SRC_PLL1
#else
#define CONFIG_USBCLK_SOURCE          USBCLK_SRC_PLL0
#endif
// ASF treats this as a direct divider: 1 = /1, 2 = /2, ...
#define CONFIG_USBCLK_DIV             1 /* Fusb = 48 MHz in every build */

#endif /* CONF_CLOCK_H_INCLUDED */
