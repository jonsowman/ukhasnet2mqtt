# STM32 ↔ ESP8266 Link Protocol

Binary framed protocol over USART1 (`PB6` TX / `PB7` RX) at **115200 baud, 8N1**.
There is no hardware flow control; the protocol is designed for small bounded frames and
simple resynchronisation.

## Frame format

```text
0x00 | COBS( type:u8 | seq:u8 | flags:u8 | payload[0..192] | crc16:le ) | 0x00
```

- `0x00` is the frame delimiter. Empty runs of `0x00` are ignored.
- The payload between delimiters is **COBS encoded** (Consistent Overhead Byte Stuffing).
  It contains no `0x00` bytes, so the next delimiter unambiguously resynchronises after
  noise or a partial frame.
- `type`, `seq`, `flags` and `payload` are covered by **CRC-16/CCITT-FALSE**:
  polynomial `0x1021`, initial value `0xFFFF`, no reflection, no final XOR.
- CRC is transmitted little-endian (low byte first).
- Maximum decoded frame is 3 + 192 + 2 = 197 bytes; maximum wire frame including both
  delimiters is 201 bytes.
- On an invalid CRC, truncated COBS block or overflow, the receiver drops the frame and
  waits for the next delimiter.

## Header fields

- **type:** message type (`u8`)
- **seq:** request sequence number, 1–255 (`0` for unsolicited events)
- **flags:** bit mask:
  - `0x01` `EVENT` — unsolicited event
  - `0x02` `RESPONSE` — response to a request; `seq` matches the request
  - `0x04` `ERROR` — request failed

All multi-byte integers are little-endian. Strings in payloads are explicit length-prefixed
bytes (not NUL-terminated).

## Message types

| Type | Value | Direction | Payload |
|---|---|---|---|
| `READY` | `0x01` | ESP → STM32 | `protocol_version:u8, fw_major:u8, fw_minor:u8, fw_patch:u8` |
| `ACK` | `0x02` | ESP → STM32 | `status:u8`; response to `WIFI_SET` / `MQTT_SET` |
| `PING` | `0x10` | either | opaque payload (≤ 192 bytes) |
| `PONG` | `0x11` | either | echoed `PING` payload; `seq` matches `PING`; `flags = RESPONSE` |
| `WIFI_SET` | `0x20` | STM32 → ESP | `ssid_len:u8, pass_len:u8, ssid, pass` |
| `WIFI_STATE` | `0x21` | ESP → STM32 | `state:u8, ip[4]:u8` |
| `MQTT_SET` | `0x22` | STM32 → ESP | `host_len:u8, user_len:u8, pass_len:u8, origin_len:u8, port:u16, host, user, pass, origin` |
| `MQTT_STATE` | `0x23` | ESP → STM32 | `state:u8` |
| `UPLOAD` | `0x30` | STM32 → ESP | `data_len:u8, rssi:i16, age:u32, data` |
| `UPLOAD_RESULT` | `0x31` | ESP → STM32 | `status:u8`; response to `UPLOAD` |

Limits:

- WiFi SSID ≤ 32 bytes, WiFi password ≤ 64 bytes
- MQTT host ≤ 64 bytes, MQTT username ≤ 32 bytes, MQTT password ≤ 32 bytes
- origin/topic suffix ≤ 32 bytes
- upload data ≤ 64 bytes

States:

- `WIFI_STATE`: `0` idle, `1` connecting, `2` associated, `3` got IP (with IPv4 octets), `4` disconnected
- `MQTT_STATE`: `0` idle, `1` connecting, `2` connected, `3` disconnected, `4` error
- `ACK` status: `0` OK, `1` invalid payload, `2` busy
- `UPLOAD_RESULT` status: `0` published/PUBACK, `1` MQTT not ready, `2` publish failed,
  `3` invalid payload, `4` busy, `5` timeout

## Protocol behavior

### READY

After reset/boot the ESP sends `READY` every 500 ms (event, `seq=0`) until it receives
any valid frame from the STM32. The STM32 then pushes `WIFI_SET` followed by `MQTT_SET`
using stop-and-wait ACKs. Once both are ACKed, normal `PING` traffic starts every 500 ms.

### MQTT transport

- Broker host/port/user/pass and origin are configured by the STM32 over USB serial and
  persisted in the STM32's last 2 KiB flash page (`0x0801F800`–`0x0801FFFF`; firmware flash
  region is limited to `0x08000000`–`0x0801F7FF`).
- The ESP generates its MQTT client ID from its station MAC: `ukhas-<12 hex>`.
- Topic is `esp_868/<origin>`.
- Payload is JSON:
  ```json
  {"origin":"<origin>","data":"<data>","rssi":-80,"age":12}
  ```
- Publish uses **QoS 1**, **retain=false**.
- TLS is **not supported** in this build (plain MQTT only).
- `UPLOAD_RESULT` is sent after receiving the broker's PUBACK (or on error/timeout).

### PING/PONG

`PING` is a request; the receiver replies with `PONG` using the same `seq`, the same payload,
and `flags = RESPONSE`. `seq=0` is reserved for events and should not be used for requests.
