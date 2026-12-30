# Hardware and Pinout

Reverse-engineered hardware notes for legacy UKHASnet WiFi gateway dongles, documented from
the existing STM32 firmware dump and bench verification. These notes support reviving the
hardware with the ukhasnet2mqtt MQTT bridge firmware.

## Hardware summary

- **MCU:** STM32F072xB (Cortex-M0), 128 KiB flash at `0x08000000`
- **Wi-Fi:** ESP8266 module (ESP-03/ESP-07 style, 512 KiB SPI flash confirmed)
- **Radio:** HopeRF RFM69HW (UKHASnet 869.5 MHz)
- **Sensor:** HTU21D temperature/humidity over I²C2 (address `0x40`; used for gateway telemetry)
- **Host interface:** STM32 native USB full-speed device (CDC-ACM virtual COM port + ROM USB DFU bootloader)
- **Debug:** SWD on PA13/PA14

The original documented STM32 image was version `e238e48` (128 KiB dump, SHA-256
`35c23656f9717f409dabe448cf4e105de23c33c5a8404c6fc7cfe021e34cc171`). The GPIO pin table was
recovered from the embedded PAL configuration at `0x0800eb10` and confirmed on hardware.

## ESP8266 interface

The ESP8266 is connected to **USART1**, plus four GPIO control/boot-strap lines.

| STM32 pin | Mode | ESP8266 signal | Notes |
|---|---|---|---|
| **PB6** | AF0 / USART1_TX | ESP RX | STM32 transmits to ESP |
| **PB7** | AF0 / USART1_RX | ESP TX | STM32 receives from ESP |
| **PF0** | GPIO output, init high | CH_PD / EN | active-high chip enable; low powers ESP down |
| **PF1** | GPIO output, init low | RST | active-low reset; low = reset, high = run |
| **PA0** | GPIO output, init low | GPIO0 | boot strap: high = normal flash boot, low = UART bootloader |
| **PA1** | GPIO output, init low | GPIO15 | boot strap; held low |
| **PC15** | GPIO output | LED_WIFI | green Wi-Fi status LED (on when Wi-Fi has an IP address) |

- **USART1 settings:** 115200 baud, 8 data bits, no parity, 1 stop bit (no hardware flow control).
- **Reset sequence in legacy firmware:** drive `PF0` and `PF1` low, drive `PA0` high for normal
  boot (or low for bootloader), wait briefly, then drive `PF0` high followed by `PF1` high.
- **Bootloader passthrough:** the STM32 shell command `esp pt boot` asserts reset, holds `PA0`
  low, then bridges its USB VCP directly to USART1 for `esptool`.

### ESP8266 firmware / flash (measured 2026-12-28)

- Original stock firmware reported via `AT+GMR`:
  **AT version 0.50.0.0 (Sep 18 2015 20:55:38)** — ESP8266 NONOS AT firmware (SDK 1.4.0 era).
- Flash identified through the STM32 `esp pt boot` passthrough with the ESP8266 ROM loader:
  - Chip: **ESP8266EX**, 26 MHz crystal
  - JEDEC flash ID: `0x1340c8`
  - Manufacturer: `0xC8` (GigaDevice)
  - Device: `0x4013` (GD25Q40C class)
  - **Flash size: 512 KiB (4 Mbit)**

> Note: for ukhasnet2mqtt the stock AT firmware is replaced by the project's custom Non-OS SDK
> firmware. Official ESP-AT 2.2.x ESP8266 binaries target larger-flash modules and are not
> suitable for this 512 KiB part without checking size/build.

## RFM69HW interface (SPI1, not UART)

The RFM69 is wired to **SPI1** and uses a dedicated reset line. There is no DIO/interrupt line
used by the legacy firmware; it polls the RFM69 registers over SPI.

| STM32 pin | Mode | RFM69 signal | Notes |
|---|---|---|---|
| **PB3** | AF0 / SPI1_SCK | SCK | SPI clock |
| **PB4** | AF0 / SPI1_MISO | MISO | SPI MISO |
| **PB5** | AF0 / SPI1_MOSI | MOSI | SPI MOSI |
| **PB9** | GPIO output, init high | NSS / CS | active-low chip select, idle high |
| **PA15** | GPIO output, init low | RESET | active-high reset pulse, idle low |

- `PA15` is **RFM_RST**, not a JTAG reset; SWD uses only `PA13/PA14`.
- RFM69 reset in legacy firmware: drive `PA15` high for ~1 ms, then low, then wait ~100 ms
  before register configuration.

## USB, debug, LEDs, and optional sensor

| Pin(s) | Function | Notes |
|---|---|---|
| **PA11 / PA12** | USB_DM / USB_DP | STM32 native USB device (virtual COM port) |
| **PA13 / PA14** | SWDIO / SWCLK | SWD debug (AF0) |
| **PB10 / PB11** | I2C2 SCL / SDA (AF1) | Optional HTU21D sensor (address `0x40`) |
| **PC13** | LED_AUX | spare/aux LED |
| **PC14** | LED_868 | 868 MHz/RFM activity LED |
| **PC15** | LED_WIFI | Wi-Fi status LED |

PC14/PC15 are used as GPIO LED outputs; the LSE crystal is not fitted.

## Unused / reserved pins

- **PB13 / PB14 / PB15:** configured as SPI2 AF0 in the legacy firmware, but SPI2 is not used
  by the application.
- **PA2–PA10:** inputs with pull-ups, not assigned in application code.
- **PB0–PB2, PB8, PB12:** pulled-up inputs, not assigned.
- **PC0–PC12:** mostly pulled-up inputs, not assigned.
- **PF2–PF15:** pulled-up inputs, not assigned.
- **GPIOD / GPIOE:** initialized as pulled-up inputs; no application function.
- **PA0, PA1, PA15, PB9, PC13–PC15, PF0, PF1:** initialized as push-pull outputs.

## USB DFU / BOOT0

The board has a **BOOT** tactile switch (`S1`) connected to STM32 `BOOT0` (pin 44), pulled down
to GND through 10 kΩ (`R1`) and pulled up to +3.3 V when pressed. Holding BOOT while
power-cycling/resetting enters the STM32F072 ROM USB DFU bootloader on the native USB connector
(`0483:df11`). The board also has no dedicated reset button; reset is via SWD, NRST, or power.

The running firmware also supports a software path: the shell command `dfu` sets a magic value
in the non-zeroed `.ram0` RAM section, triggers a system reset, and `__early_init()` jumps to
the system memory bootloader. The magic is cleared before the jump. A DfuSe Leave request
(`dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave`) returns to the application without flashing;
a normal hardware reset/power cycle also returns to the application because BOOT0 is low.

## Flash maps

### STM32F072xB (128 KiB internal flash)

| Address range | Use |
|---|---|
| `0x08000000`–`0x0801EFFF` | Application firmware (124 KiB; linker limit) |
| `0x0801F000`–`0x0801F7FF` | Persistent configuration slot A (2 KiB page) |
| `0x0801F800`–`0x0801FFFF` | Persistent configuration slot B (2 KiB page; legacy slot location) |

Persisted configuration includes Wi-Fi SSID/password, MQTT broker host/port,
optional MQTT username/password, gateway/node ID (`origin`), NTP host, and sensor
enable/interval. Each save writes the inactive slot with a sequence number and CRC, so a
power loss during a save leaves the previous slot intact. Legacy single-slot configuration at
`0x0801F800` is migrated automatically to slot A on first boot. A normal DFU download of the
application binary does not touch either configuration page.

### ESP8266 SPI flash (512 KiB, non-FOTA)

| Address | Image |
|---|---|
| `0x00000` | `eagle.flash.bin` |
| `0x10000` | `eagle.irom0text.bin` |
| `0x7B000` | RF calibration sector (`user_rf_cal_sector_set()` → sector 123) |
| `0x7C000` | PHY/init data (`esp_init_data_default_v08.bin`) |
| `0x7D000`–`0x7FFFF` | SDK system parameter area (`blank.bin` at `0x7E000`) |

## Legacy firmware behavior (for reference)

- The legacy STM32 application used ChibiOS/RT and a USB CDC shell (`ChibiOS/RT Shell`).
- Application modules found in the legacy image:
  - `ESP` thread driving USART1 with legacy AT commands (`AT`, `AT+RST`, `AT+GMR`,
    `AT+CWMODE=1`, `AT+CWJAP`, `AT+CIFSR`, `AT+CIPSTATUS`, `AT+CIPSTART`, `AT+CIPSEND`).
  - `RFM` thread driving SPI1 and polling the RFM69.
  - Optional HTU21D sensor thread on I2C2.
- The ESP link has **TX/RX only** (no RTS/CTS wiring), so the protocol handles backpressure at
  the application level.
