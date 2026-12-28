#!/usr/bin/env python3
"""Flash the STM32F072 firmware binary through a Black Magic Probe (raw RSP).

GDB in the bundled ARM toolchain crashes on `attach` in batch mode, so this
uses the Black Magic Probe's GDB remote protocol directly, including the
`vFlashErase` / `vFlashWrite` / `vFlashDone` packets.
"""

import argparse
import glob
import os
import sys
import time
from pathlib import Path

import serial
from serial.tools import list_ports

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BIN = ROOT / "firmware" / "stm32" / "build" / "ukhasnet-stm32.bin"
FLASH_BASE = 0x08000000
FLASH_PAGE = 0x800


def die(msg):
    print(f"error: {msg}", file=sys.stderr)
    raise SystemExit(1)


def find_probe_port():
    paths = glob.glob(
        "/dev/serial/by-id/usb-Black_Sphere_Technologies_Black_Magic_Probe_*-if00"
    )
    if paths:
        return os.path.realpath(paths[0])
    for p in list_ports.comports():
        if p.vid == 0x1D50 and p.pid == 0x6018 and p.device.endswith("0"):
            return p.device
    return None


class ProbeRSP:
    def __init__(self, port):
        self.ser = serial.Serial(port, 115200, timeout=0.1, write_timeout=1.0)
        time.sleep(1.5)
        self.ser.reset_input_buffer()

    def _send_packet(self, payload):
        checksum = sum(payload) & 0xFF
        self.ser.write(b"$" + payload + b"#" + f"{checksum:02x}".encode())

    def _recv_packet(self, deadline):
        while time.time() < deadline:
            b = self.ser.read(1)
            if not b:
                continue
            if b in (b"+", b"-"):
                continue
            if b != b"$":
                continue
            body = bytearray()
            while time.time() < deadline:
                c = self.ser.read(1)
                if not c:
                    continue
                if c == b"#":
                    cs = self.ser.read(2)
                    self.ser.write(b"+")
                    return bytes(body)
                body += c
        return None

    def command(self, payload, timeout=3.0, allow_stop=False):
        self._send_packet(payload)
        deadline = time.time() + timeout
        saw_stop = False
        while time.time() < deadline:
            body = self._recv_packet(deadline)
            if body is None:
                break
            if body == b"OK":
                return b"OK"
            if body.startswith(b"E"):
                raise RuntimeError(f"target returned {body!r}")
            if body.startswith((b"T", b"S")):
                if allow_stop:
                    saw_stop = True
                    continue
                return body
        if saw_stop:
            return b"T05"
        raise TimeoutError(f"timeout waiting for response to {payload[:32]!r}")

    def qrcmd(self, command, timeout=3.0):
        self._send_packet(b"qRcmd," + command.encode().hex().encode())
        deadline = time.time() + timeout
        out = bytearray()
        while time.time() < deadline:
            body = self._recv_packet(deadline)
            if body is None:
                break
            if body == b"OK":
                break
            if body.startswith(b"O"):
                try:
                    out += bytes.fromhex(body[1:].decode())
                except ValueError:
                    pass
            elif body.startswith(b"E"):
                raise RuntimeError(f"monitor {command} failed: {body!r}")
            elif body.startswith((b"T", b"S")):
                # Async stop notification; keep waiting for monitor completion.
                continue
        return out.decode(errors="replace")

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass


def escape_binary(data: bytes) -> bytes:
    out = bytearray()
    for b in data:
        if b in (0x24, 0x23, 0x7D, 0x2A):  # $ # } *
            out += bytes([0x7D, b ^ 0x20])
        else:
            out.append(b)
    return bytes(out)


def flash(probe_port, bin_path, base=FLASH_BASE):
    data = bin_path.read_bytes()
    if not data:
        die(f"empty image: {bin_path}")

    erase_len = (len(data) + FLASH_PAGE - 1) & ~(FLASH_PAGE - 1)
    print(f"flashing {bin_path} ({len(data)} bytes) at 0x{base:08x}, erase 0x{erase_len:x}")

    probe = ProbeRSP(probe_port)
    try:
        print("scanning SWD...")
        scan = probe.qrcmd("swdp_scan")
        if scan.strip():
            print(scan.strip())

        print("attaching target 1...")
        probe.command(b"vAttach;1", timeout=3.0, allow_stop=True)
        # Drain the T05 stop notification if it follows OK/attach.
        time.sleep(0.1)
        end = time.time() + 0.2
        while time.time() < end:
            if probe._recv_packet(end) is None:
                break

        print(f"erasing 0x{erase_len:x} bytes...")
        probe.command(f"vFlashErase:{base:x},{erase_len:x}".encode(), timeout=10.0)

        chunk = 512
        sent = 0
        while sent < len(data):
            part = data[sent:sent + chunk]
            payload = f"vFlashWrite:{base + sent:x}:".encode() + escape_binary(part)
            probe.command(payload, timeout=5.0)
            sent += len(part)
            if sent % (8 * 1024) == 0 or sent == len(data):
                print(f"  wrote {sent}/{len(data)} bytes")

        print("committing flash...")
        probe.command(b"vFlashDone", timeout=10.0)

        # The target stays halted after the flash operation; request a system
        # reset through AIRCR so the new firmware starts before detaching.
        print("resetting target...")
        try:
            probe.command(b"Me000ed0c,4:0400fa05", timeout=3.0)
        except Exception as exc:
            print(f"warning: reset request: {exc}")

        print("detaching...")
        try:
            probe.command(b"D", timeout=2.0, allow_stop=True)
        except Exception as exc:
            print(f"warning: detach: {exc}")
    finally:
        probe.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--probe-port",
        help="Black Magic Probe GDB CDC port (auto-detect by USB ID if omitted)",
    )
    parser.add_argument(
        "--bin",
        default=str(DEFAULT_BIN),
        help=f"STM32 firmware binary (default: {DEFAULT_BIN})",
    )
    parser.add_argument("--base", type=lambda s: int(s, 0), default=FLASH_BASE)
    args = parser.parse_args()

    probe_port = args.probe_port or find_probe_port()
    if not probe_port:
        die("Black Magic Probe not found; pass --probe-port")
    bin_path = Path(args.bin)
    if not bin_path.is_file():
        die(f"binary not found: {bin_path}")

    flash(probe_port, bin_path, args.base)
    print("STM32 flash done")


if __name__ == "__main__":
    main()
