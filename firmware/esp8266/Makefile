ROOT        := $(abspath ../..)
SDK_DIR     ?= $(ROOT)/third_party/ESP8266_NONOS_SDK
TOOLCHAIN   ?= $(ROOT)/.toolchain/xtensa-lx106-elf/bin
CROSS       ?= xtensa-lx106-elf-
CC          := $(TOOLCHAIN)/$(CROSS)gcc
OBJCOPY     := $(TOOLCHAIN)/$(CROSS)objcopy
NM          := $(TOOLCHAIN)/$(CROSS)nm
SIZE        := $(TOOLCHAIN)/$(CROSS)size
PYTHON      ?= python3

BUILD_DIR   := build
OBJ_DIR     := $(BUILD_DIR)/obj
TARGET      := $(BUILD_DIR)/eagle.app.v6.out

MQTT_EXAMPLE_DIR := $(SDK_DIR)/examples/esp_mqtt_proj
SRCS        := $(wildcard src/*.c) $(wildcard src/mqtt/*.c)
SDK_MQTT_SRCS := \
	$(MQTT_EXAMPLE_DIR)/mqtt/mqtt_msg.c \
	$(MQTT_EXAMPLE_DIR)/mqtt/proto.c \
	$(MQTT_EXAMPLE_DIR)/mqtt/queue.c \
	$(MQTT_EXAMPLE_DIR)/mqtt/ringbuf.c \
	$(MQTT_EXAMPLE_DIR)/mqtt/utils.c
COMMON_SRCS := $(wildcard $(ROOT)/common/src/*.c)
OBJS        := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SRCS))
SDK_MQTT_OBJS := $(patsubst $(MQTT_EXAMPLE_DIR)/mqtt/%.c,$(OBJ_DIR)/sdk_mqtt_%.o,$(SDK_MQTT_SRCS))
COMMON_OBJS := $(patsubst $(ROOT)/common/src/%.c,$(OBJ_DIR)/common_%.o,$(COMMON_SRCS))
DEPS        := $(OBJS:.o=.d) $(SDK_MQTT_OBJS:.o=.d) $(COMMON_OBJS:.o=.d)

INCLUDES    := \
	-Iinclude \
	-I$(ROOT)/common/include \
	-I$(MQTT_EXAMPLE_DIR)/include/mqtt \
	-I$(MQTT_EXAMPLE_DIR)/include \
	-I$(SDK_DIR)/include \
	-I$(SDK_DIR)/include/espressif \
	-I$(SDK_DIR)/include/lwip \
	-I$(SDK_DIR)/include/lwip/ipv4 \
	-I$(SDK_DIR)/include/lwip/ipv6 \
	-I$(SDK_DIR)/include/nopoll \
	-I$(SDK_DIR)/include/ssl \
	-I$(SDK_DIR)/include/json \
	-I$(SDK_DIR)/include/openssl \
	-I$(SDK_DIR)/driver_lib/include \
	-I$(SDK_DIR)/extra_include

DEFINES     := \
	-DESP8266 \
	-D__ets__ \
	-DICACHE_FLASH \
	-DSPI_FLASH_SIZE_MAP=0 \
	-DF_CPU=80000000L

CFLAGS      := \
	-std=gnu99 \
	-Os \
	-g \
	-mlongcalls \
	-mtext-section-literals \
	-falign-functions=4 \
	-ffunction-sections \
	-fdata-sections \
	-fno-builtin-printf \
	-fno-inline-functions \
	-nostdlib \
	-Wpointer-arith \
	-Wno-implicit-function-declaration \
	-Wno-unused-function \
	$(DEFINES) \
	$(INCLUDES)

LDFLAGS     := \
	-Os \
	-nostdlib \
	-Wl,-EL \
	-Wl,--no-check-sections \
	-Wl,-static \
	-Wl,--gc-sections \
	-u call_user_start \
	-T$(BUILD_DIR)/eagle.app.v6.ld \
	-L$(SDK_DIR)/lib \
	-L$(SDK_DIR)/ld \
	-Wl,-Map=$(BUILD_DIR)/eagle.app.v6.map

LIBS        := \
	-Wl,--start-group \
	-lc \
	-lgcc \
	-lphy \
	-lpp \
	-lnet80211 \
	-llwip \
	-lwpa \
	-lwpa2 \
	-lcrypto \
	-lmain \
	-ldriver \
	-Wl,--end-group

.PHONY: all clean

all: $(BUILD_DIR)/eagle.flash.bin $(BUILD_DIR)/eagle.irom0text.bin

$(BUILD_DIR):
	@mkdir -p $@

$(OBJ_DIR)/%.o: src/%.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJ_DIR)/sdk_mqtt_%.o: $(MQTT_EXAMPLE_DIR)/mqtt/%.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJ_DIR)/common_%.o: $(ROOT)/common/src/%.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# The SDK linker script contains a relative INCLUDE; rewrite it for our
# out-of-tree build directory.
$(BUILD_DIR)/eagle.app.v6.ld: $(SDK_DIR)/ld/eagle.app.v6.ld | $(BUILD_DIR)
	sed 's|INCLUDE "../ld/eagle.rom.addr.v6.ld"|INCLUDE "$(SDK_DIR)/ld/eagle.rom.addr.v6.ld"|' $< > $@

$(TARGET): $(OBJS) $(SDK_MQTT_OBJS) $(COMMON_OBJS) $(BUILD_DIR)/eagle.app.v6.ld
	$(CC) $(LDFLAGS) $(OBJS) $(SDK_MQTT_OBJS) $(COMMON_OBJS) $(LIBS) -o $@

$(BUILD_DIR)/eagle.flash.bin $(BUILD_DIR)/eagle.irom0text.bin &: $(TARGET)
	cd $(BUILD_DIR) && \
		$(OBJCOPY) --only-section .text -O binary eagle.app.v6.out eagle.app.v6.text.bin && \
		$(OBJCOPY) --only-section .data -O binary eagle.app.v6.out eagle.app.v6.data.bin && \
		$(OBJCOPY) --only-section .rodata -O binary eagle.app.v6.out eagle.app.v6.rodata.bin && \
		$(OBJCOPY) --only-section .irom0.text -O binary eagle.app.v6.out eagle.app.v6.irom0text.bin && \
		PATH="$(TOOLCHAIN):$$PATH" COMPILE=gcc $(PYTHON) $(ROOT)/tools/gen_appbin.py \
			eagle.app.v6.out 0 3 0 0 0 && \
		mv eagle.app.flash.bin eagle.flash.bin && \
		mv eagle.app.v6.irom0text.bin eagle.irom0text.bin
	@$(SIZE) $(TARGET)

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
