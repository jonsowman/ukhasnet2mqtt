#!/usr/bin/env python3
"""Host-side codec for the STM32 <-> ESP8266 framed UART protocol."""

from dataclasses import dataclass
import struct
from typing import Optional, Tuple

PROTOCOL_VERSION = 1
MAX_PAYLOAD = 128
DELIMITER = 0x00

FLAG_EVENT = 0x01
FLAG_RESPONSE = 0x02
FLAG_ERROR = 0x04

MSG_READY = 0x01
MSG_PING = 0x10
MSG_PONG = 0x11


@dataclass
class Frame:
    type: int
    seq: int
    flags: int
    payload: bytes


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def cobs_encode(data: bytes) -> bytes:
    out = bytearray([0])
    code_index = 0
    code = 1
    for byte in data:
        if byte == 0:
            out[code_index] = code
            code = 1
            code_index = len(out)
            out.append(0)
        else:
            out.append(byte)
            code += 1
            if code == 0xFF:
                out[code_index] = code
                code = 1
                code_index = len(out)
                out.append(0)
    out[code_index] = code
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    while i < len(data):
        code = data[i]
        if code == 0:
            raise ValueError("zero byte inside COBS payload")
        i += 1
        for _ in range(1, code):
            if i >= len(data):
                raise ValueError("truncated COBS block")
            out.append(data[i])
            i += 1
        if code != 0xFF and i < len(data):
            out.append(0)
    return bytes(out)


def encode_frame(frame_type: int, seq: int, flags: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"payload too large: {len(payload)}")
    body = bytes([frame_type, seq, flags]) + payload
    decoded = body + struct.pack("<H", crc16_ccitt(body))
    return bytes([DELIMITER]) + cobs_encode(decoded) + bytes([DELIMITER])


def decode_encoded(encoded: bytes) -> Optional[Frame]:
    if not encoded:
        return None
    try:
        decoded = cobs_decode(encoded)
    except ValueError:
        return None
    if len(decoded) < 5:
        return None
    body = decoded[:-2]
    (got_crc,) = struct.unpack("<H", decoded[-2:])
    if got_crc != crc16_ccitt(body):
        return None
    frame_type, seq, flags = body[:3]
    payload = body[3:]
    if len(payload) > MAX_PAYLOAD:
        return None
    return Frame(frame_type, seq, flags, payload)


class StreamDecoder:
    """Incremental 0x00-delimited COBS frame decoder for host tests."""

    def __init__(self) -> None:
        self.buf = bytearray()
        self.errors = 0

    def feed(self, data: bytes):
        frames = []
        for byte in data:
            if byte == DELIMITER:
                if self.buf:
                    frame = decode_encoded(bytes(self.buf))
                    if frame is None:
                        self.errors += 1
                    else:
                        frames.append(frame)
                    self.buf.clear()
            else:
                if len(self.buf) < 300:
                    self.buf.append(byte)
                else:
                    self.buf.clear()
                    self.errors += 1
        return frames


def decode_ready_payload(payload: bytes) -> Optional[Tuple[int, int, int, int]]:
    if len(payload) != 4:
        return None
    return payload[0], payload[1], payload[2], payload[3]
