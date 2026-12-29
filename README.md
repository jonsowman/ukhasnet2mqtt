# ukhasnet2mqtt

MQTT bridge for reviving legacy UKHASnet WiFi gateway dongles. The `ukhas.net` backend is no
longer maintained or available, so this project gives existing dongle hardware a new lease of
life: it receives 869.5 MHz UKHASnet radio packets from the onboard RFM69HW and publishes them
to an **MQTT broker** over Wi-Fi.

The dongle is an STM32F072 board with an ESP8266 Wi-Fi module, an RFM69HW 869.5 MHz radio, an
optional HTU21D sensor, and a native USB CDC port. This project provides an MQTT-oriented
firmware stack and USB configuration shell for that hardware, moving uploads away from the
retired `ukhas.net` HTTP service to a self-hosted or public MQTT broker.

## Architecture

```text
+-----------+   SPI1    +-------------+   USART1 framed proto   +-----------+   Wi-Fi/MQTT   +--------+
| RFM69HW   |<--------->| STM32F072   |<----------------------->| ESP8266   |<------------->| Broker |
+-----------+           +-------------+                         +-----------+               +--------+
                                |
                                | USB CDC (VID:PID 0483:5740)
                                v
                        USB serial shell / config
```

- **STM32F072:** application controller, USB CDC shell, persistent configuration, framing,
  link state machine, and a receive-only RFM69HW SPI driver/configuration. Future work:
  RFM69 packet receive pipeline into the MQTT upload path.
- **ESP8266:** network coprocessor for Wi-Fi, MQTT connection/reconnect, QoS 1 publish, and
  JSON payload construction. It uses plain MQTT (no TLS), suitable for a local broker.
- **USB shell:** `cfg` commands configure Wi-Fi and MQTT settings; `esp` commands inspect/reset
  the link and trigger test publishes; `rfm` commands diagnose the radio.

Hardware details, complete pinout, flash maps, and reverse-engineering notes are in
[`docs/hardware.md`](docs/hardware.md).

## STM32 ↔ ESP8266 protocol

The two MCUs communicate over **USART1 at 115200 baud, 8N1**, with no hardware flow control.
Frames are binary, COBS-encoded, and protected by CRC-16/CCITT:

```text
0x00 | COBS( type:u8 | seq:u8 | flags:u8 | payload[0..192] | crc16:le ) | 0x00
```

Core behavior:

- `READY` events from the ESP stop once the STM32 sends a valid frame.
- The STM32 pushes `WIFI_SET` and `MQTT_SET` with ACK/retry, then sends periodic `PING`/`PONG`
  health checks.
- `UPLOAD` sends data/RSSI/age from the STM32; the ESP publishes MQTT and returns
  `UPLOAD_RESULT` after the broker PUBACK (or on error/timeout).
- Events report Wi-Fi state/IP and MQTT connection state.
- All multi-byte integers are little-endian; all strings are length-prefixed.

Full message definitions, payload layouts, state codes, and protocol rules are in
[`docs/esp-link-protocol.md`](docs/esp-link-protocol.md). The shared C codec is in
`common/include/link_protocol.h` and `common/src/link_protocol.c`.

## MQTT packet representation

The v1 MQTT representation is specified in
[`docs/mqtt-schema.md`](docs/mqtt-schema.md) with a JSON Schema in
[`docs/ukhasnet-packet.v1.schema.json`](docs/ukhasnet-packet.v1.schema.json).

- **Client ID:** `ukhas-<12 hex ESP station MAC>`
- **Topic:** `ukhasnet/v1/rx/<gateway>/<origin>`
- **Invalid packets:** `ukhasnet/v1/rx/<gateway>/_invalid`
- **Gateway identity:** configured `origin` setting (the dongle's publishing identity)
- **Packet origin:** first node in the radio packet path (`packet.path[0]`)
- **Payload:** JSON envelope containing the raw packet plus parsed TTL, sequence, path,
  origin, fields, optional comment, reception timestamp, RSSI, and age
- **QoS:** 1
- **Retain:** false
- **TLS:** not supported (plain MQTT)

Configuration is stored on the STM32 in the last 2 KiB flash page
(`0x0801F800`–`0x0801FFFF`) and pushed to the ESP after `READY` and whenever it changes.

## Repository layout

```text
common/
  include/link_protocol.h     shared framing/message definitions
  src/link_protocol.c         shared COBS/CRC/frame codec
docs/
  hardware.md                 hardware, pinout, flash maps, legacy firmware notes
  esp-link-protocol.md        detailed STM32 ↔ ESP8266 protocol specification
  mqtt-schema.md              v1 MQTT topic and JSON payload design
  ukhasnet-packet.v1.schema.json  JSON Schema for the v1 packet payload
firmware/
  esp8266/                    ESP8266 NON-OS SDK application (Wi-Fi/MQTT/link)
  stm32/                      STM32F072 ChibiOS application (USB shell/link/config)
third_party/
  ESP8266_NONOS_SDK/          submodule pinned to v2.2.1
  ChibiOS/                    submodule pinned to 3.0.5 (commit 7596c99)
tools/
  install_toolchain.sh        installs xtensa-lx106-elf toolchain
  esp_flash.py                flash ESP through STM32 UART passthrough
  stm32_flash.py              flash STM32 through Black Magic Probe (raw RSP)
  stm32_link_test.py          real STM32 ↔ ESP link smoke test
  esp_link_test.py            raw link test through STM32 passthrough
  esp_link.py / gen_appbin.py helper codec/image tools
```

## Getting started

### Prerequisites

- Linux host with USB access to the STM32 CDC port and Black Magic Probe (for STM32 flashing)
- Python 3
- `git`
- `arm-none-eabi-gcc` for the STM32 firmware (the Makefile looks in `PATH`, or pass
  `ARM_TOOLCHAIN=/path/to/bin`)
- Black Magic Probe (SWD) for flashing/resetting the STM32
- Network access for the one-time Xtensa toolchain download and Python packages

### Install submodules and tools

```bash
git clone --recursive <repo-url>
cd ukhasnet2mqtt
git submodule update --init --recursive

./tools/install_toolchain.sh

python3 -m venv .venv
. .venv/bin/activate
pip install -r tools/requirements.txt
```

`tools/install_toolchain.sh` installs `xtensa-lx106-elf-gcc` into `.toolchain/` (ignored by
git). The ESP SDK is pinned to `ESP8266_NONOS_SDK` v2.2.1 because v3.0.x rejects the 512 KiB
non-FOTA flash map.

## Build and flash

### 1. ESP8266 firmware

```bash
cd firmware/esp8266
make
```

Outputs:

- `build/eagle.flash.bin` — written at flash `0x00000`
- `build/eagle.irom0text.bin` — written at flash `0x10000`

The 512 KiB non-FOTA layout also uses `esp_init_data_default_v08.bin` at `0x7C000` and
`blank.bin` at `0x7E000`; the flasher supplies these from the SDK.

Flash through the STM32 USB shell (`esp pt boot` passthrough) from the repository root:

```bash
python tools/esp_flash.py flash-id     # verify ESP link and flash ID
python tools/esp_flash.py flash        # write the ESP image
```

`tools/esp_flash.py` finds the STM32 USB CDC port (`0483:5740`), enters `esp pt boot`, connects
to the ESP ROM loader, writes the image, and resets the STM32 through the Black Magic Probe.
Use `--no-reset` if no probe is attached and reset the STM32 by power cycling.

### 2. STM32 firmware

```bash
cd firmware/stm32
make
```

The Makefile uses `arm-none-eabi-gcc` from `PATH`; override with
`make ARM_TOOLCHAIN=/path/to/arm-none-eabi/bin` if needed. The build produces
`build/ukhasnet-stm32.elf`, `.bin`, and `.hex`.

Flash with the Black Magic Probe:

```bash
python tools/stm32_flash.py
# or:
cd firmware/stm32 && make flash
```

`tools/stm32_flash.py` uses the probe's raw GDB remote protocol (`vFlashErase`/`vFlashWrite`/
`vFlashDone`) because the bundled GDB 13.2 crashes on batch `attach`, then resets the target via
AIRCR so it restarts with the new firmware.

### 3. Verify the link

```bash
python tools/stm32_link_test.py
```

Expected result:

```text
esp ready=1 proto=1 fw=0.1.0 ... config_acks=2 config_errors=0 ...
STM32 LINK TEST PASSED
```

The raw link can also be tested through the temporary passthrough command:

```bash
python tools/esp_link_test.py
```

## USB shell usage

Connect to the STM32 USB CDC port (e.g. `/dev/ttyACM2`, 115200 8N1). The shell uses
ChibiOS's command line; only the application-specific commands are listed below
(ChibiOS built-ins such as `help`, `mem`, and `threads` are omitted).

### Serial command list

```text
cfg broker <host> <port>     MQTT broker IP/hostname and port (e.g. 1883)
cfg wifi <ssid> <password>   Wi-Fi station credentials
cfg auth <user|-> <pass|->   MQTT username/password; `-` means empty/anonymous
cfg origin <name>            gateway identity / MQTT topic gateway segment
cfg show                     print current persisted settings
cfg clear                    reset settings to defaults and save

esp status                   link, Wi-Fi/MQTT state, counters, firmware version
esp ping                     request an immediate LINK PING
esp reset                    reset the ESP through the control GPIOs
esp pub <data>               queue a test MQTT upload
esp pt boot                  raw UART passthrough in ESP bootloader mode
esp pt norm                  raw UART passthrough in ESP normal mode

rfm status                   config/presence, version, mode, IRQ flags, RSSI, counters
rfm version                  read RegVersion (expected 0x24)
rfm init                     reset and reapply the RX configuration
rfm reset                    pulse the hardware reset only
rfm reg <addr> [value]       read/write a register, decimal or 0x hex (e.g. rfm reg 0x10)
```

Configuration example:

```text
cfg broker 192.168.1.50 1883
cfg wifi MyNetwork MyPassword
cfg auth mqttuser mqttpass
cfg origin MYGATEWAY
cfg show
```

`esp status` includes `uploads_sent`, `uploads_ok`, `uploads_failed`, `upload_timeouts`,
`uploads_queued`, `uploads_dropped`, and `last_upload_status` (`0` means the MQTT broker PUBACK
was received). `rfm status` also reports `rx_packets`, `rx_crc_errors`, `rx_length_errors`,
`last_len`, and `last_rssi`.

The green Wi-Fi LED on `PC15` is lit while Wi-Fi is associated and has an IP address
(`wifi=3` in `esp status`), and off otherwise.

### RFM69 setup

The RFM69HW is configured at boot as a **receive-only** UKHASnet radio:

- 869.5 MHz FSK, 2000 bps, 12 kHz deviation
- 128 kHz RX bandwidth, sync bytes `0x2D 0xAA`
- Variable-length packets, CRC enabled, address filtering off
- Continuous RX mode; PA outputs disabled and no TX mode is implemented

SPI1 (`PB3` SCK, `PB4` MISO, `PB5` MOSI), `PB9` NSS and `PA15` reset are used. The
STM32 polls the radio for received packets, reads the FIFO and RSSI, flashes the 868 LED,
queues uploads, and forwards raw packets to the ESP for UKHASnet parsing and MQTT publishing.

## Current status and limitations

- ESP8266 Wi-Fi/MQTT firmware builds and runs; MQTT client uses MQTT 3.1.1 with QoS 1 and
  completion on PUBACK, ready for an MQTT backend that replaces the retired `ukhas.net` API.
- The v1 MQTT packet representation and JSON Schema are implemented in firmware: the ESP
  parses UKHASnet packets, timestamps them via SNTP, publishes valid and invalid packets to
  `ukhasnet/v1/rx/...`, and the STM32 RFM69 receive thread forwards received packets.
- Received_at timestamps require the ESP to reach `pool.ntp.org` (SNTP); early packets before
  time sync are reported as not ready.
- STM32 firmware builds, flashes, resets the ESP, exchanges config and link frames, persists
  settings to flash, and exposes the USB shell.
- Link/config/persistence paths are verified on hardware. End-to-end MQTT delivery requires a
  real Wi-Fi AP and broker; enter credentials with `cfg` and use `esp pub` to test.
- TLS is intentionally unsupported.
- The RFM69HW SPI driver, receive-only UKHASnet configuration, RX polling, and shell
  diagnostics are implemented; SPI identity/config is verified on hardware (RegVersion
  `0x24`, RX opmode, config readback). Over-the-air reception still needs a matching 869.5 MHz
  transmitter for validation.
- Legacy firmware notes for the hardware are documented in
  [`docs/hardware.md`](docs/hardware.md).
- ChibiOS is pinned to 3.0.5 for compatibility with the dongle board configuration.
