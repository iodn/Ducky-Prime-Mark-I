# =============================================================================
# The 2013 AVR32 toolchain uses an old static glibc whose locale loader
# rejects modern locale data. Force the C locale for all build recipes.
export LC_ALL := C
export LANG := C

# =============================================================================
# DuckyPrime firmware — AT32UC3B1256 (2012 USB Rubber Ducky v1)
#
# The compiler part profile is the original 2012 ASF profile, uc3b0256
# (EVK1101 board code). The Ducky v1 silicon is AT32UC3B1256 and the DFU
# target below is at32uc3b1256, matching the original flash procedure.
#
# Targets:
#   make            build build/duckyprime.elf / .hex / .map
#   make size       show section sizes
#   make flash      erase + flash + start with dfu-programmer (explicit action)
#   make clean
#
# Toolchain:
#   avr32-gcc on PATH, or pass TC_BIN=<dir containing avr32-gcc>.
#   The Windows AVR32 toolchain bundled with rubberless-ducky can be used from
#   a Windows shell; from WSL/MSYS point TC_BIN at its bin directory.
# =============================================================================

TC_BIN ?=

# Windows/MSYS/Git Bash toolchains use .exe suffixes. On Linux this is empty.
EXE ?=
ifeq ($(OS),Windows_NT)
EXE = .exe
endif

ifeq ($(strip $(TC_BIN)),)
CC      = avr32-gcc$(EXE)
OBJCOPY = avr32-objcopy$(EXE)
SIZE    = avr32-size$(EXE)
else
CC      = "$(TC_BIN)/avr32-gcc$(EXE)"
OBJCOPY = "$(TC_BIN)/avr32-objcopy$(EXE)"
SIZE    = "$(TC_BIN)/avr32-size$(EXE)"
endif

AS      = $(CC)
LD      = $(CC)
DFU     ?= dfu-programmer$(EXE)
DFU_TARGET = at32uc3b1256

MCU     = uc3b0256
BUILD   = build
ASF     = platform/avr32-asf/asf

# ---- Sources ----------------------------------------------------------------
# Only ASF translation units with at least one allocated section are listed.
# pm.c, pm_conf_clocks.c, power_clocks_lib.c, usart.c and print_funcs.c are
# compiled to zero allocated bytes by --gc-sections and were removed.
ASF_C_SRCS = \
    $(ASF)/avr32/boards/evk1101/init.c \
    $(ASF)/avr32/boards/evk1101/led.c \
    $(ASF)/avr32/components/memory/sd_mmc/sd_mmc_spi/sd_mmc_spi.c \
    $(ASF)/avr32/components/memory/sd_mmc/sd_mmc_spi/sd_mmc_spi_mem.c \
    $(ASF)/avr32/drivers/flashc/flashc.c \
    $(ASF)/avr32/drivers/gpio/gpio.c \
    $(ASF)/avr32/drivers/intc/intc.c \
    $(ASF)/avr32/drivers/spi/spi.c \
    $(ASF)/avr32/drivers/usbb/usbb_device.c \
    $(ASF)/avr32/services/fs/fat/fat.c \
    $(ASF)/avr32/services/fs/fat/fat_unusual.c \
    $(ASF)/avr32/services/fs/fat/file.c \
    $(ASF)/avr32/services/fs/fat/navigation.c \
    $(ASF)/common/services/clock/uc3b0_b1/sysclk.c \
    $(ASF)/common/services/sleepmgr/uc3/sleepmgr.c \
    $(ASF)/common/services/storage/ctrl_access/ctrl_access.c \
    $(ASF)/common/services/usb/class/hid/device/kbd/udi_hid_kbd.c \
    $(ASF)/common/services/usb/class/hid/device/udi_hid.c \
    $(ASF)/common/services/usb/class/msc/device/udi_msc.c \
    $(ASF)/common/services/usb/udc/udc.c

ASF_ASM_SRCS = \
    $(ASF)/avr32/drivers/intc/exception.S \
    $(ASF)/avr32/utils/startup/startup_uc3.S

PLATFORM_C_SRCS = \
    platform/avr32-asf/platform_usb.c \
    platform/avr32-asf/platform_usb_desc.c \
    platform/avr32-asf/platform_board.c \
    platform/avr32-asf/platform_storage.c

CORE_C_SRCS = \
    core/src/os.c \
    core/src/os_detect.c \
    core/src/ds3.c \
    core/src/payload.c \
    core/src/report.c \
    core/src/version.c \
    core/src/storage_atomic.c \
    core/src/storage_policy.c

APP_C_SRCS = \
    app/main.c \
    app/app.c

C_SRCS   = $(ASF_C_SRCS) $(PLATFORM_C_SRCS) $(CORE_C_SRCS) $(APP_C_SRCS)
ASM_SRCS = $(ASF_ASM_SRCS)

OBJS = $(patsubst %.c,$(BUILD)/%.o,$(C_SRCS)) \
       $(patsubst %.S,$(BUILD)/%.o,$(ASM_SRCS))
DEPS = $(OBJS:.o=.d)

# ---- Include paths (mirrors the 2012 ASF project plus DuckyPrime) ------------
INCLUDES = \
    -Iplatform/avr32-asf \
    -Iplatform/avr32-asf/config \
    -I$(ASF)/avr32/boards \
    -I$(ASF)/avr32/boards/evk1101 \
    -I$(ASF)/avr32/drivers/flashc \
    -I$(ASF)/avr32/drivers/gpio \
    -I$(ASF)/avr32/drivers/intc \
    -I$(ASF)/avr32/drivers/pm \
    -I$(ASF)/avr32/drivers/spi \
    -I$(ASF)/avr32/drivers/usart \
    -I$(ASF)/avr32/drivers/usbb \
    -I$(ASF)/avr32/services/fs/fat \
    -I$(ASF)/avr32/components/memory/sd_mmc/sd_mmc_spi \
    -I$(ASF)/avr32/utils \
    -I$(ASF)/avr32/utils/debug \
    -I$(ASF)/avr32/utils/preprocessor \
    -I$(ASF)/common/boards \
    -I$(ASF)/common/services/clock \
    -I$(ASF)/common/services/sleepmgr \
    -I$(ASF)/common/services/storage/ctrl_access \
    -I$(ASF)/common/services/usb \
    -I$(ASF)/common/services/usb/udc \
    -I$(ASF)/common/services/usb/class/hid \
    -I$(ASF)/common/services/usb/class/hid/device \
    -I$(ASF)/common/services/usb/class/hid/device/kbd \
    -I$(ASF)/common/services/usb/class/msc \
    -I$(ASF)/common/services/usb/class/msc/device \
    -I$(ASF)/common/utils \
    -Icore/include \
    -Iplatform/include \
    -Iapp \
    -Iconfig

# Optional build flags, e.g. EXTRA_CFLAGS=-DDP_DIAG_USB_ONLY for the
# bring-up diagnostic in app/main.c.
EXTRA_CFLAGS ?=

# Timebase. The default is 48p1: CPU/PBA/PBB at 48 MHz from PLL0 with USB on
# a separate 48 MHz PLL1, so the USB stack never reprograms the PLL the CPU
# runs from. TIMEBASE= (empty) builds the frozen 6 MHz OSC0/2 base for
# rollback; 12mhz and the old PLL0-USB 48mhz variant remain available for
# experiments. All keep a truthful DP_CPU_HZ and the frozen 2x delay scale.
# See docs/refactor/implementation.md.
TIMEBASE ?= 48p1
ifneq ($(TIMEBASE),)
ifneq ($(TIMEBASE),12mhz)
ifneq ($(TIMEBASE),48mhz)
ifneq ($(TIMEBASE),48p1)
$(error TIMEBASE must be empty, 12mhz, 48mhz or 48p1)
endif
endif
endif
endif
ifeq ($(TIMEBASE),12mhz)
EXTRA_CFLAGS += -DDP_TIMEBASE_12MHZ
endif
ifeq ($(TIMEBASE),48mhz)
EXTRA_CFLAGS += -DDP_TIMEBASE_48MHZ
endif
ifeq ($(TIMEBASE),48p1)
EXTRA_CFLAGS += -DDP_TIMEBASE_48P1
endif

# Emit tentative definitions in their own sections so the AVR32 linker can
# discard unused vendor globals along with the code that references them.
CFLAGS = -mpart=$(MCU) -Os -g \
         -std=gnu99 \
         -Wall -Wextra \
         -Wstrict-prototypes -Wmissing-prototypes \
         -Werror-implicit-function-declaration -Wpointer-arith \
         -ffunction-sections -fdata-sections -fno-common \
         -mrelax -MMD -MP \
         -DBOARD=EVK1101 \
         $(EXTRA_CFLAGS) \
         $(INCLUDES)

ASFLAGS = -mpart=$(MCU) -x assembler-with-cpp -mrelax $(INCLUDES)

LDFLAGS = -mpart=$(MCU) \
          -Tplatform/avr32-asf/linker/link_uc3b1256_app.lds \
          -Wl,--gc-sections -Wl,--relax \
          -Wl,-Map=$(BUILD)/duckyprime.map \
          -nostartfiles -lc -lgcc

TARGET_ELF = $(BUILD)/duckyprime.elf
TARGET_HEX = $(BUILD)/duckyprime.hex

# Build settings are not tracked by make. Without this stamp, a diagnostic
# build (EXTRA_CFLAGS=-DDP_DIAG_*) followed by a plain make would reuse stale
# objects and silently ship the diagnostic main(). Track the compiler and the
# C/asm/link flags too, so a TC_BIN or linker change cannot reuse stale
# objects. Update the stamp only when the text changes, so a no-op build
# stays no-op.
CFLAGS_STAMP = $(BUILD)/.cflags
CFLAGS_STAMP_TEXT = $(CC)|$(CFLAGS)|$(ASFLAGS)|$(LDFLAGS)

.PHONY: all check-toolchain size flash erase start reset clean FORCE

all: check-toolchain $(TARGET_HEX)
	@echo "DuckyPrime firmware: $(TARGET_HEX)"
	@$(SIZE) $(TARGET_ELF)

check-toolchain:
	@command -v $(CC) >/dev/null 2>&1 || \
	  { echo "error: $(CC) not found."; \
	    echo "Install an AVR32 GNU toolchain or pass TC_BIN=<dir>."; \
	    exit 2; }

$(CFLAGS_STAMP): FORCE
	@mkdir -p $(BUILD)
	@printf '%s\n' '$(CFLAGS_STAMP_TEXT)' | cmp -s - $@ || { \
		printf '%s\n' '$(CFLAGS_STAMP_TEXT)' > $@; \
		echo "[CFG] build settings changed; rebuilding"; }

FORCE:

$(OBJS): $(CFLAGS_STAMP)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	@echo "[CC]  $<"
	@$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	@echo "[AS]  $<"
	@$(CC) $(ASFLAGS) -c $< -o $@

$(TARGET_ELF): $(OBJS) platform/avr32-asf/linker/link_uc3b1256_app.lds
	@echo "[LD]  $@"
	@$(LD) $(LDFLAGS) $(OBJS) -o $@

$(TARGET_HEX): $(TARGET_ELF)
	@echo "[HEX] $@"
	@$(OBJCOPY) -O ihex $< $@

-include $(DEPS)

size: $(TARGET_ELF)
	$(SIZE) -A $(TARGET_ELF)

erase:
	$(DFU) $(DFU_TARGET) erase

flash: $(TARGET_HEX)
	@echo "This erases the application flash. The 8 KB DFU bootloader is in"
	@echo "the bootloader-protected region and is not part of this image."
	$(DFU) $(DFU_TARGET) erase
	$(DFU) $(DFU_TARGET) flash --suppress-bootloader-mem $(TARGET_HEX)
	@echo "Sending START-APPLICATION (clears ISP_FORCE; detach may return nonzero)."
	@if ! $(DFU) $(DFU_TARGET) start; then \
		echo "warning: start exited nonzero (device may have detached);"; \
	fi
	@if command -v lsusb >/dev/null 2>&1; then \
		ok=0; i=0; \
		while [ $$i -lt 5 ]; do \
			if ! lsusb | grep -q "03eb:2ff6"; then ok=1; break; fi; \
			sleep 1; i=$$((i+1)); \
		done; \
		if [ $$ok -eq 0 ]; then \
			echo "error: device is still in DFU after start;"; \
			echo "       run 'make start' or tools/test_device.py --flash."; \
			exit 1; \
		fi; \
		echo "START-APPLICATION accepted; DFU personality is gone."; \
	else \
		echo "START-APPLICATION sent; lsusb unavailable, verify manually."; \
	fi
	@echo "If no USB appears, replug normally; ISP_FORCE is now clear."

# START-APPLICATION only. `make flash` uses this plus the 03eb:2ff6 check.
start:
	$(DFU) $(DFU_TARGET) start

# Watchdog reset only. This does NOT send START-APPLICATION and does not
# clear ISP_FORCE; use `make flash`, which ends with `start`.
reset:
	$(DFU) $(DFU_TARGET) reset

clean:
	rm -rf $(BUILD)
