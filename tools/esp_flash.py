#!/usr/bin/env python3
"""Flash the ESP8266 through the STM32 firmware's UART passthrough.

The original STM32 firmware (e238e48) has an `esp pt boot` shell command that
puts the ESP8266 into its serial bootloader and forwards its UART0 to the STM32
USB CDC port. This script:

1. Finds the STM32 USB CDC port (VID:PID 0483:5740).
2. Sends `esp pt boot` over the STM32 shell and waits for `done!`.
3. Connects esptool to the ESP8266 ROM loader on the same port.
4. Writes the 512 KiB non-FOTA layout at 0x00000 / 0x10000 / 0x7C000 / 0x7E000.
5. Optionally resets the STM32 via the Black Magic Probe to leave passthrough.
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
SDK_DIR = ROOT / "third_party" / "ESP8266_NONOS_SDK"
ESP_BUILD_DIR = ROOT / "firmware" / "esp8266" / "build"

DEFAULT_FLASH_BIN = ESP_BUILD_DIR / "eagle.flash.bin"
DEFAULT_IROM_BIN = ESP_BUILD_DIR / "eagle.irom0text.bin"
DEFAULT_INIT_DATA_BIN = SDK_DIR / "bin" / "esp_init_data_default_v08.bin"
DEFAULT_BLANK_BIN = SDK_DIR / "bin" / "blank.bin"


def die(msg):
    print(f"error: {msg}", file=sys.stderr)
    raise SystemExit(1)


def request_stm32_bootloader(port, baud=115200):
    """Send `esp pt boot` to the legacy STM32 shell and wait for confirmation."""
    try:
        ser = serial.Serial(port, baud, timeout=0.2, write_timeout=1.0)
    except serial.SerialException as exc:
        die(f"could not open STM32 VCP {port}: {exc}")

    with ser:
        time.sleep(0.5)
        ser.reset_input_buffer()

        # Wake/check shell prompt.
        ser.write(b"\r\n")
        deadline = time.time() + 3.0
        buf = b""
        while time.time() < deadline:
            chunk = ser.read(4096)
            if chunk:
                buf += chunk
            if b"ch>" in buf:
                break
        if b"ch>" not in buf:
            die(
                "did not see ChibiOS shell prompt `ch>` on the STM32 port. "
                "Is the original e238e48 firmware running? Output was: "
                f"{buf!r}"
            )

        ser.write(b"esp pt boot\r\n")
        deadline = time.time() + 5.0
        buf = b""
        while time.time() < deadline:
            chunk = ser.read(4096)
            if chunk:
                buf += chunk
            if b"done!" in buf:
                break
        if b"done!" not in buf:
            die(f"STM32 did not enter ESP bootloader passthrough; output was: {buf!r}")
        print("STM32 is in ESP bootloader passthrough")


def install_esptool_sync_workaround():
    """Patch esptool's ESP8266 sync for the old STM32 passthrough.

    The ESP ROM sends 8 sync-response frames for one SYNC command. The old
    STM32 passthrough drops bytes when those frames arrive back-to-back, so
    stock esptool fails while reading the extra responses. Keep one valid
    response and flush the rest.
    """
    from esptool.targets.esp8266 import ESP8266ROM

    def sync(self):
        self.flush_input()
        val, _ = self.command(
            self.ESP_SYNC,
            b"\x07\x07\x12\x20" + 32 * b"\x55",
            timeout=0.5,
        )
        time.sleep(0.25)
        self.flush_input()
        self.sync_stub_detected = val == 0

    ESP8266ROM.sync = sync


def connect_esp(port, baud=115200):
    install_esptool_sync_workaround()
    from esptool.targets.esp8266 import ESP8266ROM

    esp = ESP8266ROM(port, baud)
    esp.connect("no_reset", attempts=1, warnings=False)
    return esp


def find_stm32_port():
    candidates = []
    for p in list_ports.comports():
        if p.vid == 0x0483 and p.pid == 0x5740:
            candidates.append(p.device)
    if len(candidates) == 1:
        return candidates[0]
    if not candidates:
        for path in glob.glob("/dev/serial/by-id/*ChibiOS_RT_Virtual_COM_Port*"):
            candidates.append(os.path.realpath(path))
    if len(candidates) == 1:
        return candidates[0]
    if not candidates:
        die("STM32 USB CDC port (0483:5740) not found; pass --port explicitly")
    die(f"multiple STM32 USB CDC ports found: {candidates}; pass --port explicitly")


def find_probe_port():
    paths = glob.glob(
        "/dev/serial/by-id/usb-Black_Sphere_Technologies_Black_Magic_Probe_*-if00"
    )
    if paths:
        return os.path.realpath(paths[0])
    for p in list_ports.comports():
        if p.vid == 0x1D50 and p.pid == 0x6018:
            # The first CDC ACM interface is the GDB server.
            if p.device.endswith("0"):
                return p.device
    return None


class ProbeRSP:
    def __init__(self, port):
        self.ser = serial.Serial(port, 115200, timeout=0.1, write_timeout=1.0)
        time.sleep(1.5)
        self.ser.reset_input_buffer()

    def send(self, data):
        pkt = b"$" + data + b"#" + f"{sum(data) & 0xFF:02x}".encode()
        self.ser.write(pkt)

    def recv(self, timeout=2.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            b = self.ser.read(1)
            if not b:
                continue
            if b != b"$":
                continue
            body = b""
            while time.time() < deadline:
                c = self.ser.read(1)
                if not c:
                    continue
                if c == b"#":
                    self.ser.read(2)
                    self.ser.write(b"+")
                    return body
                body += c
        return None

    def qrcmd(self, cmd, timeout=3.0):
        self.send(b"qRcmd," + cmd.encode().hex().encode())
        deadline = time.time() + timeout
        out = b""
        while time.time() < deadline:
            body = self.recv(deadline - time.time())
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
                break
        return out.decode(errors="replace")

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass


def reset_stm32_via_probe(probe_port=None):
    """Reset the STM32 through the Black Magic Probe so it leaves passthrough."""
    probe_port = probe_port or find_probe_port()
    if not probe_port:
        return False
    try:
        probe = ProbeRSP(probe_port)
    except Exception as exc:
        print(f"warning: could not open probe {probe_port}: {exc}")
        return False

    try:
        probe.qrcmd("swdp_scan")
        probe.send(b"vAttach;1")
        time.sleep(0.2)
        # Drain attach reply/stop notification.
        deadline = time.time() + 0.4
        while time.time() < deadline:
            if probe.recv(0.1) is None:
                break
        # SYSRESETREQ via AIRCR.
        probe.send(b"Me000ed0c,4:0400fa05")
        deadline = time.time() + 2.0
        got_ok = False
        while time.time() < deadline:
            body = probe.recv(max(0.1, deadline - time.time()))
            if body == b"OK":
                got_ok = True
                break
        probe.send(b"D")
        time.sleep(0.2)
        return got_ok
    finally:
        probe.close()


def cmd_flash_id(args):
    port = args.port or find_stm32_port()
    if not args.already_in_bootloader:
        request_stm32_bootloader(port)
    esp = connect_esp(port)
    try:
        from esptool.cmds import DETECTED_FLASH_SIZES

        esp.flash_spi_attach(0)
        fid = esp.flash_id()
        low = (fid >> 16) & 0xFF
        print(f"chip: {esp.get_chip_description()}")
        print(f"flash id: 0x{fid:06x}")
        print(f"manufacturer: {(fid & 0xff):02x}")
        print(f"device: {((fid >> 8) & 0xff):02x}{((fid >> 16) & 0xff):02x}")
        print(f"flash size: {DETECTED_FLASH_SIZES.get(low, 'unknown')}")
    finally:
        esp._port.close()

    if args.reset:
        if reset_stm32_via_probe(args.probe_port):
            print("Reset STM32 via Black Magic Probe; passthrough exited")
        else:
            print(
                "warning: could not reset STM32 via probe; unplug/replug the STM32 "
                "USB or reset it through SWD to leave passthrough"
            )


def cmd_flash(args):
    port = args.port or find_stm32_port()
    files = {
        "flash": Path(args.flash_bin),
        "irom": Path(args.irom_bin),
        "init": Path(args.init_data_bin),
        "blank": Path(args.blank_bin),
    }
    for name, path in files.items():
        if not path.is_file():
            die(f"missing {name} image: {path}")
        print(f"{name}: {path} ({path.stat().st_size} bytes)")

    if not args.already_in_bootloader:
        request_stm32_bootloader(port)

    esp = connect_esp(port)
    try:
        import esptool

        argv = [
            "--chip",
            "esp8266",
            "--port",
            port,
            "--baud",
            "115200",
            "--before",
            "no_reset",
            "--after",
            "no_reset",
            "--no-stub",
            "write_flash",
            "--flash_mode",
            "dout",
            "--flash_freq",
            "40m",
            "--flash_size",
            "512KB",
            "0x00000",
            str(files["flash"]),
            "0x10000",
            str(files["irom"]),
            "0x7C000",
            str(files["init"]),
            "0x7E000",
            str(files["blank"]),
        ]
        esptool.main(argv, esp=esp)
    finally:
        try:
            esp._port.close()
        except Exception:
            pass

    if args.reset:
        if reset_stm32_via_probe(args.probe_port):
            print("Reset STM32 via Black Magic Probe; passthrough exited")
        else:
            print(
                "warning: could not reset STM32 via probe; unplug/replug the STM32 "
                "USB or reset it through SWD to leave passthrough"
            )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--already-in-bootloader",
        action="store_true",
        help="do not send `esp pt boot`; STM32 is already bridging the ESP",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_id = sub.add_parser("flash-id", help="read the ESP8266 SPI flash JEDEC ID")
    p_id.add_argument("--port", help="STM32 USB CDC serial port")
    p_id.add_argument("--probe-port", help="Black Magic Probe GDB port for STM32 reset")
    p_id.add_argument(
        "--no-reset",
        dest="reset",
        action="store_false",
        default=True,
        help="leave STM32 in ESP passthrough (default: reset through probe)",
    )
    p_id.set_defaults(func=cmd_flash_id)

    p_flash = sub.add_parser("flash", help="write the 512 KiB non-FOTA firmware layout")
    p_flash.add_argument("--port", help="STM32 USB CDC serial port")
    p_flash.add_argument("--flash-bin", default=str(DEFAULT_FLASH_BIN))
    p_flash.add_argument("--irom-bin", default=str(DEFAULT_IROM_BIN))
    p_flash.add_argument("--init-data-bin", default=str(DEFAULT_INIT_DATA_BIN))
    p_flash.add_argument("--blank-bin", default=str(DEFAULT_BLANK_BIN))
    p_flash.add_argument("--probe-port", help="Black Magic Probe GDB port for STM32 reset")
    p_flash.add_argument(
        "--no-reset",
        dest="reset",
        action="store_false",
        default=True,
        help="leave STM32 in ESP passthrough (default: reset through probe)",
    )
    p_flash.set_defaults(func=cmd_flash)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
