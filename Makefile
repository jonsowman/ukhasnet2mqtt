# Top-level build helper for ukhasnet2mqtt.

PYTHON ?= python3

.PHONY: all esp stm32 clean flash-esp flash-stm32 flash-dfu link-test help

all: esp stm32

esp:
	$(MAKE) -C firmware/esp8266

stm32:
	$(MAKE) -C firmware/stm32

clean:
	$(MAKE) -C firmware/esp8266 clean
	$(MAKE) -C firmware/stm32 clean

flash-esp: esp
	$(PYTHON) tools/esp_flash.py flash

flash-stm32: stm32
	$(MAKE) -C firmware/stm32 flash

flash-dfu: stm32
	$(MAKE) -C firmware/stm32 flash-dfu

link-test:
	$(PYTHON) tools/stm32_link_test.py

help:
	@echo "Targets:"
	@echo "  all          build ESP8266 and STM32 firmware"
	@echo "  esp          build ESP8266 firmware"
	@echo "  stm32        build STM32 firmware + .dfu image"
	@echo "  clean        clean both firmware builds"
	@echo "  flash-esp    flash ESP through STM32 passthrough"
	@echo "  flash-stm32  flash STM32 through Black Magic Probe"
	@echo "  flash-dfu    flash STM32 through USB DFU"
	@echo "  link-test    run STM32 <-> ESP link smoke test"
