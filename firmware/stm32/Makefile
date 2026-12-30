##############################################################################
# UKHASnet STM32F072 firmware (ChibiOS 21.11, bare-metal application)
##############################################################################

ROOT := $(abspath ../..)
CHIBIOS := $(ROOT)/third_party/ChibiOS

# Use arm-none-eabi-gcc from PATH if available, otherwise the toolchain path
# used on the development machine. Override with `make ARM_TOOLCHAIN=...`.
ARM_TOOLCHAIN ?= $(shell dirname "$$(command -v arm-none-eabi-gcc 2>/dev/null)" 2>/dev/null)
ifeq ($(strip $(ARM_TOOLCHAIN)),)
ARM_TOOLCHAIN := /home/jon/code/arm-gnu-toolchain-13.2.Rel1-x86_64-arm-none-eabi/bin
endif

PROJECT = ukhasnet-stm32

ifeq ($(USE_OPT),)
  USE_OPT = -Os -ggdb -fomit-frame-pointer -falign-functions=16
endif
ifeq ($(USE_LINK_GC),)
  USE_LINK_GC = yes
endif
ifeq ($(USE_LTO),)
  USE_LTO = no
endif
ifeq ($(USE_SMART_BUILD),)
  USE_SMART_BUILD = yes
endif
ifeq ($(USE_VERBOSE_COMPILE),)
  USE_VERBOSE_COMPILE = no
endif
ifeq ($(USE_THUMB),)
  USE_THUMB = yes
endif
ifeq ($(USE_PROCESS_STACKSIZE),)
  USE_PROCESS_STACKSIZE = 0x300
endif
ifeq ($(USE_EXCEPTIONS_STACKSIZE),)
  USE_EXCEPTIONS_STACKSIZE = 0x400
endif

# ChibiOS components.
include $(CHIBIOS)/os/license/license.mk
include $(CHIBIOS)/os/common/startup/ARMCMx/compilers/GCC/mk/startup_stm32f0xx.mk
include $(CHIBIOS)/os/hal/hal.mk
include $(CHIBIOS)/os/hal/ports/STM32/STM32F0xx/platform.mk
include $(CHIBIOS)/os/hal/osal/rt-nil/osal.mk
include $(CHIBIOS)/os/rt/rt.mk
include $(CHIBIOS)/os/common/ports/ARMv6-M/compilers/GCC/mk/port.mk
include $(CHIBIOS)/os/hal/lib/streams/streams.mk
include $(CHIBIOS)/os/various/shell/shell.mk

LDSCRIPT = STM32F072xB.ld
BOARDSRC = board.c
BOARDINC = .

CSRC = $(ALLCSRC) \
       $(BOARDSRC) \
       main.c \
       link.c \
       config.c \
       htu21.c \
       sensor.c \
       rfm69.c \
       usb_cdc.c \
       $(ROOT)/common/src/link_protocol.c

CPPSRC = $(ALLCPPSRC)
ASMSRC = $(ALLASMSRC)
ASMXSRC = $(ALLXASMSRC)

INCDIR = $(ALLINC) $(BOARDINC) $(ROOT)/common/include

MCU = cortex-m0
TRGT = $(ARM_TOOLCHAIN)/arm-none-eabi-
CC = $(TRGT)gcc
LD = $(TRGT)gcc
CP = $(TRGT)objcopy
AS = $(TRGT)gcc -x assembler-with-cpp
AR = $(TRGT)ar
OD = $(TRGT)objdump
SZ = $(TRGT)size
HEX = $(CP) -O ihex
BIN = $(CP) -O binary

TOPT = -mthumb -DTHUMB
CWARN = -Wall -Wextra -Wundef -Wstrict-prototypes
CPPWARN = -Wall -Wextra -Wundef

UDEFS = -DFW_VERSION=\"0.1.0\" \
        -DSHELL_MAX_LINE_LENGTH=160 \
        -DSHELL_MAX_ARGUMENTS=8 \
        -DSHELL_CMD_MEM_ENABLED=FALSE \
        -DSHELL_CMD_TEST_ENABLED=FALSE
ULIBS = -lm -lc -lnosys

RULESPATH = $(CHIBIOS)/os/common/startup/ARMCMx/compilers/GCC/mk
include $(RULESPATH)/arm-none-eabi.mk
include $(RULESPATH)/rules.mk

DFU_DEVICE  ?= 0x0483:0xdf11
DFU_ADDR    ?= 0x08000000
DFUSE_PACK  ?= dfuse-pack
DFU_FILE    := build/$(PROJECT).dfu

# Always build the DfuSe firmware image alongside .elf/.bin/.hex.
all: $(DFU_FILE)

$(DFU_FILE): build/$(PROJECT).bin
	@echo Creating $@
	@$(DFUSE_PACK) -b $(DFU_ADDR):$< -D $(DFU_DEVICE) $@

.PHONY: flash flash-dfu
flash: build/$(PROJECT).bin
	python3 $(ROOT)/tools/stm32_flash.py build/$(PROJECT).bin

flash-dfu: $(DFU_FILE)
	dfu-util -d 0483:df11 -a 0 -D $(DFU_FILE)
	dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave
