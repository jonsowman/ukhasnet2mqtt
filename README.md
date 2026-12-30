# ukhasnet2mqtt

MQTT bridge for reviving legacy UKHASnet WiFi gateway dongles. The `ukhas.net` backend is no
longer maintained or available, so this project gives existing dongle hardware a new lease of
life: it receives 869.5 MHz UKHASnet radio packets from the onboard RFM69HW and publishes them
to an **MQTT broker** over Wi-Fi.

The dongle is an STM32F072 board with an ESP8266 Wi-Fi module, an RFM69HW 869.5 MHz radio, an
optional HTU21D sensor, and a native USB port (CDC serial shell and DFU bootloader). This project provides an MQTT-oriented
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
  link state machine, receive-only RFM69HW SPI driver/receive pipeline, and HTU21D
  temperature/humidity telemetry. The gateway also publishes periodic UKHASnet packets for
  its own onboard sensor readings.
- **ESP8266:** network coprocessor for Wi-Fi, MQTT connection/reconnect, QoS 1 publish, and
  JSON payload construction. It uses plain MQTT (no TLS), suitable for a local broker.
- **USB shell:** `cfg` commands configure Wi-Fi and MQTT settings; `esp` commands inspect/reset
  the link and trigger test publishes; `rfm` commands diagnose the radio; `htu` commands read
  and test the onboard sensor; `dfu` reboots into USB DFU.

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
- **Gateway status/LWT:** retained status on `ukhasnet/v1/status/<gateway>` with an offline
  last-will; online payload includes firmware version, time sync state and free heap.

Configuration is stored in two A/B slots on the STM32 (`0x0801F000`–`0x0801F7FF` and
`0x0801F800`–`0x0801FFFF`) and pushed to the ESP after `READY` and whenever it changes.
Legacy single-slot configuration at `0x0801F800` is migrated automatically on first boot.

## Repository layout

```text
Makefile                      top-level build/flash helper targets
common/
  include/link_protocol.h     shared framing/message definitions
  src/link_protocol.c         shared COBS/CRC/frame codec
  include/ukhasnet_packet.h   shared UKHASnet packet parser API
  src/ukhasnet_packet.c       shared UKHASnet packet grammar parser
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
  ChibiOS/                    submodule pinned to 21.11.5 (commit f4bbadf)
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
- Black Magic Probe (SWD) for optional probe-based STM32 flashing/resetting; USB DFU can be
  used instead
- Network access for the one-time Xtensa toolchain download and Python packages
- `dfu-util` (provides `dfu-util` and `dfuse-pack`) for the default STM32 `.dfu` image
  and USB DFU flashing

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

A top-level `Makefile` wraps both firmware targets:

```bash
make            # build ESP8266 and STM32 firmware
make esp        # ESP8266 only
make stm32      # STM32 only (includes .dfu)
make clean
make flash-esp
make flash-stm32
make flash-dfu
make link-test
make help
```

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
`make ARM_TOOLCHAIN=/path/to/arm-none-eabi/bin` if needed. The default build produces:

- `build/ukhasnet-stm32.elf`
- `build/ukhasnet-stm32.bin`
- `build/ukhasnet-stm32.hex`
- `build/ukhasnet-stm32.dfu` — DfuSe image for the STM32 ROM USB DFU bootloader
  (built with `dfuse-pack`, address `0x08000000`, device `0483:df11`)
- Application flash limit is 124 KiB (`0x08000000`–`0x0801EFFF`); the last two 2 KiB pages
  hold A/B configuration slots

Flash with the Black Magic Probe:

```bash
python tools/stm32_flash.py
# or:
cd firmware/stm32 && make flash
```

`tools/stm32_flash.py` uses the probe's raw GDB remote protocol (`vFlashErase`/`vFlashWrite`/
`vFlashDone`) because the bundled GDB 13.2 crashes on batch `attach`, then resets the target via
AIRCR so it restarts with the new firmware.

#### USB DFU flashing (no probe required)

The STM32F072 ROM USB DFU bootloader can also be used:

- With physical access: hold the board **BOOT** button (`BOOT0`) while power-cycling/resetting.
- From the running shell: run `dfu`. The firmware sets a reset-surviving flag and jumps to
  system memory, so the device re-enumerates as `0483:df11` (STM32 BOOTLOADER).

Then flash over USB using the default DfuSe artefact:

```bash
dfu-util -l
dfu-util -d 0483:df11 -a 0 -D firmware/stm32/build/ukhasnet-stm32.dfu
dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave
# or from firmware/stm32:
make flash-dfu
```

A raw `.bin` can still be flashed in a single command with
`-s 0x08000000:leave -D build/ukhasnet-stm32.bin`.
The configuration pages (`0x0801F000`–`0x0801FFFF`) are outside the application binary and
are preserved by a normal DFU download.

#### Exiting DFU without flashing

To return to the existing application without writing a new image:

```bash
dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave
```

This sends the DfuSe Leave request, which resets/jumps back to the application at
`0x08000000` without erasing anything. The application, saved configuration and flash
contents are unchanged.

A physical reset or power cycle also exits DFU mode and boots the application, because the
BOOT0 pin is pulled low and the software DFU magic flag was cleared before entering the
bootloader. (`dfu-util -e` / `DFU_DETACH` is not used by the STM32 ROM bootloader for this.)

### 3. Verify the link

```bash
python tools/stm32_link_test.py
```

Expected result:

```text
esp ready=1 proto=2 fw=0.1.0 ... time_sync=1 ... config_acks=3 config_errors=0 ...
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

All mutating `cfg` commands (including `cfg clear`) ask for an explicit `[y/N]` confirmation
before saving/changing settings. Only the affected section is sent to the ESP: changing NTP,
broker/auth/origin, or sensor settings does not restart Wi-Fi; changing Wi-Fi sends only the
Wi-Fi config.

```text
status                       combined summary of link, RFM, HTU, sensor, uptime and heap
reboot                       reboot the STM32 application
dfu                          reboot into STM32 ROM USB DFU bootloader

cfg broker <host> <port>     MQTT broker IP/hostname and port (e.g. 1883)
cfg wifi <ssid> <password>   Wi-Fi station credentials
cfg auth <user|-> <pass|->   MQTT username/password; `-` means empty/anonymous
cfg origin <name>            gateway/node ID (A-Z, 0-9, max 16); MQTT gateway + path origin
cfg ntp <host>               NTP server hostname (default pool.ntp.org)
cfg sensor <on|off> <secs>   enable/disable periodic HTU telemetry and set interval
cfg show                     print current persisted settings
cfg clear                    reset settings to defaults and save

esp status                   link, Wi-Fi/MQTT/time state, heap and counters
esp ping                     request an immediate LINK PING
esp reset                    reset the ESP through the control GPIOs
esp pub <data>               queue a test MQTT upload
esp pt boot                  raw UART passthrough in ESP bootloader mode
esp pt norm                  raw UART passthrough in ESP normal mode

rfm status                   config/presence, version, mode, IRQ flags, RSSI, counters
rfm version                  read RegVersion (expected 0x24)
rfm init                     reset and reapply the RX configuration
rfm reset                    pulse the hardware reset only
rfm raw <on|off|only>        print radio packets; `only` prints without uploading
rfm reg <addr> [value]       read/write a register, decimal or 0x hex (e.g. rfm reg 0x10)

htu status                   readings, diagnostic status/raw bytes, counters, interval
htu read                     read temperature and humidity immediately
htu send                     read HTU21D and queue a gateway-originated packet now
htu init                     reset/reinitialise the HTU21D and I2C2 bus
htu heater on|off            enable/disable HTU21D internal heater for diagnostics
```

The shell line length is 160 characters with up to 8 arguments, so long Wi-Fi/broker/NTP
credentials fit.

Configuration example:

```text
cfg broker 192.168.1.50 1883
cfg wifi MyNetwork MyPassword
cfg auth mqttuser mqttpass
cfg origin MYGATEWAY
cfg show
```

`esp status` includes `time_sync`, `epoch`, `free_heap`, `mqtt_reconnects`,
`mqtt_disconnects`, `uploads_sent`, `uploads_ok`, `uploads_failed`, `upload_timeouts`,
`uploads_queued`, `uploads_dropped`, `uploads_retried`, `esp_watchdog_resets`, and
`last_upload_status` (`0` means the MQTT broker PUBACK was received). `rfm status` also
reports `rx_packets`, `rx_crc_errors`, `rx_length_errors`, `rx_fifo_overruns`,
`rx_recoveries`, `last_len`, and `last_rssi`.

### Status LEDs and watchdogs

Main loop ticks every 100 ms; LED timings below are derived from those ticks.

| LED | Pin | Pattern | Meaning |
|---|---|---|---|
| Wi-Fi (green) | `PC15` | solid on | Wi-Fi associated and has an IP address (`wifi=3`) |
| Wi-Fi (green) | `PC15` | 300 ms on / 300 ms off | Wi-Fi connecting (`wifi=1`) |
| Wi-Fi (green) | `PC15` | off | idle/disconnected (`wifi=0` or `4`) |
| Aux | `PC13` | 300 ms on / 300 ms off | ESP not ready or MQTT disconnected |
| Aux | `PC13` | 1 s on / 1 s off | MQTT connected but SNTP time not synced |
| Aux | `PC13` | double-blink: 100 ms on, 100 ms off, 100 ms on, then 1.9 s off | MQTT/time OK, HTU21D diagnostic fault |
| Aux | `PC13` | solid on | all healthy |
| 868 MHz activity | `PC14` | on for 500 ms per received RF packet | RFM69 packet received |

Aux LED priority: `MQTT disconnected` → `time not synced` → `sensor fault` → `healthy`.

Watchdogs and recovery:

- **ESP watchdog:** 10 consecutive serial PING/upload timeouts reset the ESP automatically
  (`esp_watchdog_resets`).
- **STM32 IWDG:** about 4 s hardware watchdog fed by the main status/LED loop.
- **RFM69 health check:** every 5 s verifies version and RX mode and reinitialises the radio
  if needed (`rx_recoveries`).

### RFM69 setup

The RFM69HW is configured at boot as a **receive-only** UKHASnet radio:

- 869.5 MHz FSK, 2000 bps, 12 kHz deviation
- 128 kHz RX bandwidth, sync bytes `0x2D 0xAA`
- Variable-length packets, CRC enabled, address filtering off
- Continuous RX mode; PA outputs disabled and no TX mode is implemented

SPI1 (`PB3` SCK, `PB4` MISO, `PB5` MOSI), `PB9` NSS and `PA15` reset are used. The
STM32 polls the radio for received packets, reads the FIFO and RSSI, flashes the 868 LED,
queues uploads, and forwards raw packets to the ESP for UKHASnet parsing and MQTT publishing.

For radio debugging, enable raw console output:

```text
rfm raw on       # print and upload
rfm raw only     # print without uploading
rfm raw off
RFM RX len=24 rssi=-72 crc=1 ascii="0aT21.53H40.12[AB]" hex=30 61 54 ...
```

Raw mode prints every packet that reaches the RFM69 FIFO, with length, RSSI, CRC status,
printable ASCII rendering and hex bytes. `rfm raw on` continues normal MQTT uploads;
`rfm raw only` isolates the radio.

### HTU21D and gateway packets

The HTU21D temperature/humidity sensor is read over I2C2 (`PB10` SCL, `PB11` SDA, address
`0x40`). The periodic interval and enable state are configurable with `cfg sensor`; the
default is every 180 seconds. When enabled and the reading is valid, the STM32 queues a
gateway-originated UKHASnet packet for MQTT, for example:

```text
0aT21.53H40.12[MYGATEWAY]
```

- TTL `0`; sequence `a`, then `b`..`z` wrapping to `b`
- `T` and `H` fields in degrees Celsius and percent RH
- Path contains the configured gateway/node ID
- Published as a normal v1 packet with `rssi_dbm: 0` and topic
  `ukhasnet/v1/rx/<gateway>/<gateway>`

Use `htu send` to trigger an immediate packet for testing or `htu read` to check the sensor.
`htu status` includes the raw 14-bit measurement bytes, the sensor user register, and the
diagnostic fault state. The driver validates the HTU21D diagnostic status bits (temperature
`00`, humidity `10`; `11` = short-circuit, `00` on a zero/all-one word = open-circuit) and
refuses to queue a telemetry packet when a diagnostic fault is active.
`htu heater on|off` toggles the HTU21D heater for the datasheet heater diagnostic
(temperature should rise and RH should fall).

Note: on the current test board the HTU21D humidity channel reports diagnostic status `11`
(short-circuit; raw `0xFFFF`), so the sensor itself is faulty/needs replacement. The I2C
driver, CRC, temperature conversion and heater path are verified working, and no invalid T/H
packet is published while the fault is present.

## Troubleshooting

### No USB serial port appears

- Check `lsusb` for `0483:5740` (normal CDC application) or `0483:df11` (DFU bootloader).
- Check `/dev/serial/by-id/` and permissions (`dialout` group).
- If the STM32 is in DFU, exit with
  `dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave`, or power-cycle/reset the board.

### `esp ready=0` / ESP keeps resetting

- Inspect `esp status` and `status`: `ready_events`, `resets`, `config_errors`,
  `esp_watchdog_resets`, and `timeouts`.
- Run `esp ping` or `esp reset`; verify the ESP serial link (`PB6`/`PB7`).
- If the ESP needs reflashing, use `esp pt boot` and `python tools/esp_flash.py flash`.
- A protocol mismatch (old ESP firmware) causes config NACK/timeout resets; reflash both
  firmwares from the same build.

### Wi-Fi connects but MQTT stays `mqtt=0/1/3/4`

- Check `cfg show` for broker host/port, auth, and gateway ID.
- Check `esp status`: `time_sync=1` is required before packets publish.
- Verify the broker is reachable from the dongle's Wi-Fi network and allows plain MQTT
  (TLS is not supported).
- Check `mqtt_reconnects` / `mqtt_disconnects` and the retained status topic
  `ukhasnet/v1/status/<gateway>`.
- If the NTP host is unreachable, time sync stays 0 and uploads report
  `UPLOAD_NOT_READY`; set a reachable server with `cfg ntp <host>`.

### Packets are not heard over the radio

- Run `rfm raw on` and watch USB console. If nothing prints:
  - verify the transmitter is 869.5 MHz, 2000 bps, 12 kHz deviation, 0x2D 0xAA sync;
  - check antenna/RF hardware and `rfm status` (`present=1`, `version=0x24`,
    `opmode=0x10`, RSSI, `rx_packets`, `rx_recoveries`, `rx_fifo_overruns`);
  - force reinit with `rfm init`; the 5 s health check also reinitialises a bad radio.
- Use `rfm raw only` to print packets without queueing MQTT uploads.

### Radio packets are heard but not published / `_invalid`

- `rfm raw` prints the exact payload and CRC flag. `crc=0` indicates a radio/CRC issue.
- Packets parsed as invalid appear under `ukhasnet/v1/rx/<gateway>/_invalid` with `packet.raw`
  and `packet.error`; check grammar details in `docs/mqtt-schema.md`.
- Check `uploads_sent/ok/failed/timeouts/queued/dropped/retried` in `esp status` and `status`.
- Queue-full drops show `uploads_dropped`; broker outages trigger one retry then failure.

### Gateway own telemetry missing

- `cfg show` should show `sensor=on` and the desired interval.
- `htu status`: if `fault=1`, check `last_error`:
  - `diag short-circuit` / `diag open-circuit`: sensor hardware fault; replace sensor.
  - `crc`/`bus`/`timeout`: wiring or I2C issue; try `htu init` / `htu read`.
- `htu heater on|off` is the datasheet heater diagnostic: temperature should rise, RH should
  fall if the sensor is healthy. Turn it back off after testing.
- `htu send` queues one immediate telemetry packet for testing.

### Configuration not persisting or wrong after reboot

- `cfg show` displays the active settings. All `cfg` changes require `[y/N]` confirmation.
- Config uses A/B flash slots with CRC and sequence numbers; a failed/power-cut save should
  leave the previous slot intact.
- Check `status` / `cfg show`; legacy config at `0x0801F800` migrates automatically on first
  boot. `cfg clear` resets to defaults (including empty Wi-Fi/broker) after confirmation.

### Device resets or behaves unexpectedly

- `status` reports uptime, ESP resets/watchdog resets, and RFM recoveries.
- The STM32 IWDG resets after ~4 s if the main loop stops; check power supply and firmware.
- LED patterns above distinguish Wi-Fi, MQTT, time-sync, and sensor faults.
- In DFU recovery, hold the **BOOT** button while resetting/powering the board, then flash the
  `.dfu` artifact over USB.

## Current status and limitations

- ESP8266 Wi-Fi/MQTT firmware builds and runs; MQTT client uses MQTT 3.1.1 with QoS 1 and
  completion on PUBACK, ready for an MQTT backend that replaces the retired `ukhas.net` API.
- The v1 MQTT packet representation and JSON Schema are implemented in firmware: the ESP
  parses UKHASnet packets, timestamps them via SNTP, publishes valid and invalid packets to
  `ukhasnet/v1/rx/...`, and the STM32 RFM69 receive thread forwards received packets.
- End-to-end MQTT publishing is verified on hardware with a local broker: received radio
  packets and gateway test packets were observed arriving on `ukhasnet/v1/rx/...` with QoS 1
  PUBACK (`uploads_ok` increments).
- The RFM69HW SPI driver, receive-only UKHASnet configuration, RX polling, and shell
  diagnostics are implemented and verified over the air (RegVersion `0x24`, RX opmode, raw
  mode reception of node `JH9` packets with valid CRC).
- HTU21D I2C driver, CRC checks, temperature/humidity conversion, periodic gateway packets
  (`htu send`), raw diagnostic status, diagnostic-bit validation and heater control are
  implemented. Configurable sensor interval/enable is via `cfg sensor`. The sensor currently
  fitted on the test board reports a humidity short-circuit diagnostic (`0xFFFF`, status `11`)
  and an implausibly low temperature; temperature responds correctly to the heater test, so the
  sensor is likely faulty rather than a driver bug. Faulty readings are not published.
- SNTP host is configurable (`cfg ntp`, default `pool.ntp.org`) and time-sync state is reported
  in `esp status`. Early packets before time sync are reported as not ready.
- MQTT reconnects with exponential backoff, publishes a retained online status and offline LWT
  on `ukhasnet/v1/status/<gateway>`, and failed uploads are retried once.
- The STM32 firmware supports both Black Magic Probe flashing and USB DFU. The default build
  emits `ukhasnet-stm32.dfu`; the `dfu` shell command reboots into the ROM DFU bootloader, and
  `dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave` exits DFU back to the application without
  flashing.
- TLS is intentionally unsupported.
- Legacy firmware notes for the hardware are documented in
  [`docs/hardware.md`](docs/hardware.md).
- ChibiOS is pinned to 21.11.5, with the STM32 configuration ported to the ChibiOS 21 HAL/RTOS APIs.
