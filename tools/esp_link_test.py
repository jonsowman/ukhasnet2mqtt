#!/usr/bin/env python3
"""Test the framed STM32<->ESP link through the old STM32 passthrough shell.

This puts the legacy STM32 firmware into `esp pt norm` passthrough mode, then
acts as the STM32 host using the binary framed protocol:

  READY (ESP -> host) -> PING seq=1 (host -> ESP) -> PONG seq=1 (ESP -> host)
"""

import argparse
import sys
import time

import serial

from esp_flash import find_probe_port, find_stm32_port, reset_stm32_via_probe
from esp_link import (
    FLAG_EVENT,
    FLAG_RESPONSE,
    MSG_PING,
    MSG_PONG,
    MSG_READY,
    PROTOCOL_VERSION,
    StreamDecoder,
    decode_ready_payload,
    encode_frame,
)


def wait_for_shell(ser, timeout=3.0):
    ser.write(b"\r\n")
    deadline = time.time() + timeout
    buf = b""
    while time.time() < deadline:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
        if b"ch>" in buf:
            return
    raise RuntimeError(f"no STM32 shell prompt; got {buf!r}")


def enter_normal_passthrough(ser, timeout=5.0):
    ser.reset_input_buffer()
    ser.write(b"esp pt norm\r\n")
    deadline = time.time() + timeout
    buf = b""
    while time.time() < deadline:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
        if b"done!" in buf:
            return
    raise RuntimeError(f"no `done!` from esp pt norm; got {buf!r}")


def wait_for(decoder, ser, predicate, timeout):
    deadline = time.time() + timeout
    seen = []
    while time.time() < deadline:
        chunk = ser.read(4096)
        if not chunk:
            continue
        for frame in decoder.feed(chunk):
            seen.append(frame)
            if predicate(frame):
                return frame, seen
    return None, seen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="STM32 USB CDC serial port")
    parser.add_argument("--probe-port", help="Black Magic Probe GDB port")
    parser.add_argument("--no-reset", action="store_true")
    parser.add_argument("--timeout", type=float, default=3.0)
    args = parser.parse_args()

    port = args.port or find_stm32_port()
    print(f"STM32 port: {port}")

    ser = serial.Serial(port, 115200, timeout=0.05, write_timeout=1.0)
    reset_needed = False
    try:
        time.sleep(0.5)
        wait_for_shell(ser)
        enter_normal_passthrough(ser)
        reset_needed = True
        print("STM32 in normal-mode passthrough")

        decoder = StreamDecoder()
        frame, seen = wait_for(
            decoder,
            ser,
            lambda f: f.type == MSG_READY and f.flags & FLAG_EVENT,
            args.timeout,
        )
        if frame is None:
            raise RuntimeError(f"no READY frame received; saw {seen!r}")

        versions = decode_ready_payload(frame.payload)
        if versions is None:
            raise RuntimeError(f"invalid READY payload: {frame.payload.hex()}")
        proto, major, minor, patch = versions
        print(f"READY: proto={proto} fw={major}.{minor}.{patch}")
        if proto != PROTOCOL_VERSION:
            raise RuntimeError(f"unexpected protocol version {proto}")

        ping_payload = b"link-test"
        seq = 1
        ser.write(encode_frame(MSG_PING, seq, 0, ping_payload))
        pong, seen = wait_for(
            decoder,
            ser,
            lambda f: f.type == MSG_PONG and f.seq == seq,
            args.timeout,
        )
        if pong is None:
            raise RuntimeError(f"no PONG for seq {seq}; saw {seen!r}")
        if pong.flags != FLAG_RESPONSE or pong.payload != ping_payload:
            raise RuntimeError(
                f"unexpected PONG flags={pong.flags:#x} payload={pong.payload!r}"
            )
        print(f"PONG seq={pong.seq} payload={pong.payload!r}: OK")

        seq = 2
        ser.write(encode_frame(MSG_PING, seq, 0, b""))
        pong, seen = wait_for(
            decoder,
            ser,
            lambda f: f.type == MSG_PONG and f.seq == seq,
            args.timeout,
        )
        if pong is None:
            raise RuntimeError(f"no PONG for seq {seq}; saw {seen!r}")
        print(f"PONG seq={pong.seq} empty payload: OK")
        print("LINK TEST PASSED")
    finally:
        try:
            ser.close()
        except Exception:
            pass

    if reset_needed and not args.no_reset:
        probe_port = args.probe_port or find_probe_port()
        if reset_stm32_via_probe(probe_port):
            print("Reset STM32 via Black Magic Probe")
        else:
            print("warning: could not reset STM32 via probe; reset manually")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
