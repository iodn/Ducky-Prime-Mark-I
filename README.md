# DuckyPrime Firmware MK I 

![Pixel-art duck and USB drive beside the DuckyPrime Firmware MK I title](duckyprime-banner.png)

DuckyScript 3.0 for the original 2012 USB Rubber Ducky.

DuckyPrime replaces the sequential macro player on the original device with a C runtime for compiled DuckyScript 3.0. It brings variables, expressions, conditionals, loops, and functions to the original board and retains support for legacy compiled DuckyScript 1.0.

### From the 2012 DuckyScript 1.0 to 2022 DuckyScript 3.0

The original Hak5 firmware played a sequence of key events and delays. The 2022 USB Rubber Ducky introduced DuckyScript 3.0, a structured language that can evaluate expressions and choose what to do at runtime. DuckyPrime reimplements that execution model on the 2012 board without changing its hardware. [DuckyScript overview from Hak5](https&#58;//documentation.hak5.org/hak5-usb-rubber-ducky#whats-new-in-duckyscript-3.0)

DuckyPrime targets the original board. Compatibility is based on compiled samples and hardware checks. Firmware behavior, compiler edge cases, and cross-platform USB timing have different levels of verification.

### 2012 and 2022 USB Rubber Ducky hardware

The original 2012 USB Rubber Ducky MK I uses the AT32UC3B1256 and the new 2022 USB Rubber Ducky MK II uses the AT32UC3B1512.

| Chip specification | 2012 USB Rubber Ducky (MKI) | 2022 USB Rubber Ducky (MKII) |
| --- | --- | --- |
| Microcontroller | AT32UC3B1256 | AT32UC3B1512 |
| CPU architecture | 32-bit AVR32 UC | 32-bit AVR32 UC |
| Maximum rated core clock | 60 MHz | 60 MHz |
| On-chip flash | 256 KiB | 512 KiB |
| On-chip SRAM | 32 KiB | 96 KiB |
| USB device interface | Full-speed USB 2.0 | Full-speed USB 2.0 |
| Package options | 48-pin TQFP or QFN | 48-pin TQFP or QFN |

The AT32UC3B1512 provides twice the flash and three times the SRAM while sharing the CPU architecture and USB device interface. DuckyPrime fits the runtime into the original board and runs it at 48 MHz by default. [Atmel UC3B datasheet, sections 3 and 7](https&#58;//ww1.microchip.com/downloads/en/DeviceDoc/doc32059.pdf)

### How it was rebuilt

#### Reconstructing the compiled format

The project compared compiler tables from Payload Studio with small compiled samples that isolated individual language constructs. That exposed a key difference from the first decoding model. DuckyScript 3.0 output is a byte stream with mixed-width fields, so an instruction can start at an odd byte offset. A word-aligned reader could decode the first few instructions correctly and lose alignment at a single-byte field.

The portable core separates format detection from execution. The legacy reader walks the original format sequentially. The DuckyScript 3.0 VM uses bounded reads and a byte-addressed source shared by the resident and streamed paths. Hardware effects pass through platform callbacks. [Payload detection](firmware/core/src/payload.c), [DuckyScript 3.0 VM](firmware/core/src/ds3.c)

#### DuckyScript 1.0 compatibility

DuckyPrime keeps a separate reader for compiled DuckyScript 1.0. The loader checks for an explicitly marked legacy file first. For generic compiled input, the classifier tries DuckyScript 3.0 first and checks the legacy format if needed. It defaults to DuckyScript 3.0 when the format is ambiguous. The legacy reader consumes two-byte records with the original delay units. It can read from RAM or stream from the SD card when the file is too large for the buffer. [Firmware loader](firmware/app/app.c), [Legacy decoder](firmware/core/src/payload.c)

#### Raising the CPU clock to 48 MHz

The original clock setup was reconstructed from Atmel startup code, UC3B register definitions, and disassembly of archived builds. A 12 MHz crystal fed the original 6 MHz CPU configuration. USB already required its own 48 MHz clock. Raising the CPU frequency introduced a problem in the shared-PLL configuration. The ASF USB startup path could reconfigure the PLL while the CPU was running from it.

The default `48p1` profile uses PLL0 for the CPU and peripheral buses and PLL1 for USB, both at 48 MHz. CPU-cycle timing uses the selected clock while preserving the existing delay scale. USB event timing uses USB Start-of-Frame events. [Clock configuration](firmware/platform/avr32-asf/config/conf_clock.h), [Board timing](firmware/platform/avr32-asf/platform_board.c)

#### Recovering USB enumeration

During bring-up, host connection logs were compared with application startup and archived ELF disassembly. That distinguished a missing physical connect event from a device that connected but never reached USB configuration. The platform now waits for interface configuration and uses bounded recovery attempts when the host does not configure the device. [USB platform code](firmware/platform/avr32-asf/platform_usb.c)

#### Fitting the runtime into 32 KiB

The firmware uses fixed-size state and no heap by default. Compiled input up to 16 KiB stays in RAM. For larger inputs, the runtime reuses that buffer for streaming state with a 1 KiB read window and supports up to 65,535 bytes, the limit of its 16-bit address space for input. The streamed reader stops on an I/O fault or a file size change. It runs only while the firmware owns the SD card.

The linker keeps the 8 KiB factory bootloader region outside the application image, reserves 7 KiB of SRAM for the stack, and checks that static data cannot overlap it. The SD layer also validates sector ranges, and FAT handling checks on-disk geometry before using it to compute addresses. [Application and streaming](firmware/app/app.c), [Storage platform](firmware/platform/avr32-asf/platform_storage.c), [Application linker script](firmware/platform/avr32-asf/linker/link_uc3b1256_app.lds)

### Build from source

Use GNU Make and an AVR32 UC3 GNU toolchain with `avr32-gcc`, `avr32-objcopy`, and `avr32-size`. The 8-bit AVR compiler `avr-gcc` targets a different instruction set.

Run this command from the repository root.

```sh
make -C firmware
```

If the toolchain is outside `PATH`, pass the directory containing the executables.

```sh
make -C firmware TC_BIN="/path/to/avr32/bin"
```

| Output in `firmware/build/` | Use |
| --- | --- |
| `duckyprime.hex` | Intel HEX application image |
| `duckyprime.elf` | Linked executable with debug symbols |
| `duckyprime.map` | Flash and SRAM placement by section and symbol |

Run the size target to inspect section sizes after making changes.

```sh
make -C firmware size
```

Use the same `TC_BIN` for the size target if you supplied it during the build. The Makefile defaults to the separate-PLL `48p1` profile and tracks build flags so profile changes trigger a rebuild. [Firmware Makefile](firmware/Makefile)

### Flash from a browser

1. Download the latest firmware from [GitHub Releases](https://github.com/iodn/Ducky-Prime-Mark-I/releases).
2. Flash your Ducky in Chrome or Edge with the [DuckyPrime Web Flasher](https://iodn.github.io/Ducky-Prime-Mark-I/web-flasher/).

## Source layout

| Directory | Responsibility |
| --- | --- |
| [`firmware/app/`](firmware/app/) | Startup, VM integration, and storage ownership |
| [`firmware/core/`](firmware/core/) | Portable C runtime, bytecode readers, and device-independent logic |
| [`firmware/config/`](firmware/config/) | Firmware settings and timebase calibration |
| [`firmware/platform/`](firmware/platform/) | Platform interfaces, AVR32 drivers, and linker layout |


The original DuckyPrime code is covered by GPLv3. Bundled Atmel code retains the terms in its source headers. [LICENSE](LICENSE)

### More from KaijinLab

If you enjoy using DuckyPrime firmware then you might also like [TapDucky](https://github.com/iodn/tap-ducky). It's an open source Android app that turns any rooted Android device into the USB Rubber Ducky (also compatible with DuckyScript 3.0).

[![TapDucky banner](https://raw.githubusercontent.com/iodn/tap-ducky/master/fastlane/metadata/android/en-US/images/featureGraphic.png)](https://github.com/iodn/tap-ducky)
