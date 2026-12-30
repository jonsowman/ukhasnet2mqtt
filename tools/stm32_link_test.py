#!/usr/bin/env python3
"""Smoke-test the real STM32 <-> ESP8266 framed link over USB CDC shell."""

import argparse
import re
import sys
import time

import serial

from esp_flash import find_stm32_port

STATUS_RE = re.compile(
    r"esp ready=(\d+) proto=(\d+) fw=(\d+)\.(\d+)\.(\d+) "
    r"wifi=(\d+) ip=(\d+)\.(\d+)\.(\d+)\.(\d+) mqtt=(\d+) "
    r"time_sync=(\d+) epoch=(\d+) free_heap=(\d+) "
    r"mqtt_reconnects=(\d+) mqtt_disconnects=(\d+) "
    r"pings=(\d+) pongs=(\d+) timeouts=(\d+) pong_errors=(\d+) "
    r"ready_events=(\d+) rx_frames=(\d+) rx_errors=(\d+) resets=(\d+) "
    r"config_acks=(\d+) config_errors=(\d+) "
    r"uploads_sent=(\d+) uploads_ok=(\d+) uploads_failed=(\d+) "
    r"upload_timeouts=(\d+) uploads_queued=(\d+) uploads_dropped=(\d+) "
    r"uploads_retried=(\d+) esp_watchdog_resets=(\d+) "
    r"last_pong_seq=(\d+) last_pong_len=(\d+) "
    r"last_upload_status=(\d+)"
)


def read_until(ser, marker, timeout):
    deadline = time.time() + timeout
    buf = b""
    while time.time() < deadline:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
            if marker in buf:
                return buf
    return buf


def query_status(ser, timeout=2.0):
    ser.reset_input_buffer()
    ser.write(b"esp status\r\n")
    data = read_until(ser, b"ch> ", timeout).decode(errors="replace")
    match = STATUS_RE.search(data)
    if not match:
        raise RuntimeError(f"could not parse status response: {data!r}")
    keys = [
        "ready", "proto", "fw_major", "fw_minor", "fw_patch",
        "wifi_state", "ip0", "ip1", "ip2", "ip3", "mqtt_state",
        "time_sync", "epoch", "free_heap", "mqtt_reconnects",
        "mqtt_disconnects",
        "pings", "pongs", "timeouts", "pong_errors", "ready_events",
        "rx_frames", "rx_errors", "resets", "config_acks", "config_errors",
        "uploads_sent", "uploads_ok", "uploads_failed", "upload_timeouts",
        "uploads_queued", "uploads_dropped", "uploads_retried",
        "esp_watchdog_resets", "last_pong_seq", "last_pong_len",
        "last_upload_status",
    ]
    return dict(zip(keys, map(int, match.groups()))), data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="STM32 USB CDC serial port")
    parser.add_argument("--timeout", type=float, default=10.0)
    args = parser.parse_args()

    port = args.port or find_stm32_port()
    print(f"STM32 port: {port}")

    with serial.Serial(port, 115200, timeout=0.1, write_timeout=1.0) as ser:
        time.sleep(0.5)
        ser.reset_input_buffer()
        ser.write(b"\r\n")
        data = read_until(ser, b"ch> ", 3.0)
        if b"ch>" not in data:
            raise RuntimeError(f"no shell prompt: {data!r}")

        deadline = time.time() + args.timeout
        last = None
        while time.time() < deadline:
            last, raw = query_status(ser)
            if (last["ready"] == 1 and last["pongs"] >= 2 and
                    last["config_acks"] >= 3):
                print(raw.strip())
                print(
                    "STM32 LINK TEST PASSED "
                    f"(pings={last['pings']} pongs={last['pongs']} "
                    f"config_acks={last['config_acks']} "
                    f"timeouts={last['timeouts']} "
                    f"pong_errors={last['pong_errors']})"
                )
                return
            time.sleep(0.5)

        raise RuntimeError(f"link did not pass in time; last status={last!r}")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
