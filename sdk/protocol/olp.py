# SPDX-License-Identifier: Apache-2.0
"""
Open Logger Link Protocol (OLP v1) Python codec.

Wire-compatible with sdk/protocol/olp.js and firmware/zephyr-nrf54/open_logger/src/olp.c.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Callable, Dict, List, Optional

MAGIC = b"OL"
VERSION = 1
MAX_FRAME = 1024
MAX_FILE_CHUNK = 504

SERVICE_UUID = "4f4c0001-0001-4f4c-0001-4f4c00000001"
RX_CHARACTERISTIC_UUID = "4f4c0002-0001-4f4c-0001-4f4c00000001"
TX_CHARACTERISTIC_UUID = "4f4c0003-0001-4f4c-0001-4f4c00000001"

TYPES: Dict[str, int] = {
    "ping": 0x01,
    "info": 0x02,
    "get_config": 0x03,
    "set_config": 0x04,
    "sample": 0x05,
    "files": 0x06,
    "read": 0x07,
    "get_control": 0x08,
    "set_control": 0x09,
    "run_diagnostic": 0x0A,
    "diagnostic_status": 0x0B,
    "storage": 0x0C,
    "telemetry": 0x0D,
    "vision": 0x10,
    "photo": 0x11,
    "sync": 0x12,
    "mirror_list": 0x13,
    "mirror_read": 0x14,
    "sync_time": 0x15,
    "sd_bench": 0x16,
    "pong": 0x81,
    "info_response": 0x82,
    "config_response": 0x83,
    "sample_response": 0x85,
    "files_response": 0x86,
    "file_data": 0x87,
    "control_state": 0x88,
    "diagnostic_result": 0x8A,
    "diagnostic_status_response": 0x8B,
    "storage_response": 0x8C,
    "telemetry_response": 0x8D,
    "ack": 0x8E,
    "error": 0x8F,
    "vision_response": 0x90,
    "photo_response": 0x91,
    "sync_response": 0x92,
    "sync_timing": 0x95,
    "sd_result": 0x96,
}

DIAGNOSTIC_IMU = 1
DIAGNOSTIC_MIC = 2
DIAGNOSTIC_LORA = 4
DIAGNOSTIC_SD = 8
DIAGNOSTIC_ALL = 15

DIAGNOSTIC_STATUS_NOT_RUN = 0
DIAGNOSTIC_STATUS_RUNNING = 1
DIAGNOSTIC_STATUS_PASSED = 2
DIAGNOSTIC_STATUS_FAILED = 3
DIAGNOSTIC_STATUS_ATTENTION = 4


@dataclass(frozen=True)
class OlpFrame:
    msg_type: int
    sequence: int
    payload: bytes
    raw: bytes


def crc16(data: bytes) -> int:
    """CRC-16/KERMIT (reflected polynomial 0x1021, seed 0xFFFF), matching Zephyr crc16_ccitt()."""
    crc = 0xFFFF
    for byte in data:
        e = (crc ^ byte) & 0xFF
        f = (e ^ ((e << 4) & 0xFF)) & 0xFF
        crc = ((crc >> 8) ^ ((f << 8) & 0xFFFF) ^ ((f << 3) & 0xFFFF) ^ (f >> 4)) & 0xFFFF
    return crc


def encode_frame(msg_type: int, sequence: int = 0, payload: bytes = b"") -> bytes:
    """Encode an OLP v1 binary frame with 8-byte header and 2-byte trailing CRC16."""
    if len(payload) > MAX_FRAME - 10:
        raise ValueError(f"Payload too large: {len(payload)} bytes")
    header = struct.pack("<2sBBHH", MAGIC, VERSION, msg_type & 0xFF, len(payload), sequence & 0xFFFF)
    body = header + payload
    return body + struct.pack("<H", crc16(body))


class FrameDecoder:
    """Streaming OLP v1 frame decoder with log-line pass-through and CRC resynchronization."""

    def __init__(
        self,
        on_frame: Callable[[OlpFrame], None],
        on_log: Optional[Callable[[str], None]] = None,
    ) -> None:
        self._buf = bytearray()
        self._on_frame = on_frame
        self._on_log = on_log

    def reset(self) -> None:
        self._buf.clear()

    def push(self, chunk: bytes) -> None:
        self._buf.extend(chunk)
        offset = 0
        buf = self._buf
        while len(buf) - offset >= 2:
            if buf[offset] != MAGIC[0] or buf[offset + 1] != MAGIC[1]:
                nl = buf.find(b"\n", offset)
                end = len(buf) if nl < 0 else nl + 1
                raw = bytes(buf[offset:end])
                if self._on_log is not None:
                    text = raw.decode("utf-8", errors="replace").strip()
                    if text:
                        self._on_log(text)
                offset = end
                continue
            if len(buf) - offset < 8:
                break
            if buf[offset + 2] != VERSION:
                offset += 1
                continue
            length = buf[offset + 4] | (buf[offset + 5] << 8)
            total = length + 10
            if total > MAX_FRAME:
                offset += 1
                continue
            if len(buf) - offset < total:
                break
            frame_bytes = bytes(buf[offset : offset + total])
            expected_crc = struct.unpack_from("<H", frame_bytes, total - 2)[0]
            if crc16(frame_bytes[:-2]) != expected_crc:
                offset += 1
                continue
            seq = struct.unpack_from("<H", frame_bytes, 6)[0]
            payload = frame_bytes[8 : 8 + length]
            self._on_frame(OlpFrame(msg_type=frame_bytes[3], sequence=seq, payload=payload, raw=frame_bytes))
            offset += total
        if offset:
            del self._buf[:offset]


def encode_config(name: str, sample_ms: int, live_ms: int, logging: bool, example_mode: bool = False) -> bytes:
    encoded = name.encode("utf-8")
    if not encoded or len(encoded) >= 24:
        raise ValueError("Device name must be 1-23 UTF-8 bytes")
    if not (1000 <= sample_ms <= 86400000) or not (250 <= live_ms <= 60000):
        raise ValueError("Sample or live interval out of range")
    flags = (1 if logging else 0) | (2 if example_mode else 0)
    return struct.pack("<BIIB", len(encoded), sample_ms, live_ms, flags) + encoded


def decode_config(payload: bytes) -> dict:
    if len(payload) < 10 or payload[0] + 10 != len(payload):
        raise ValueError("Invalid config payload length")
    _, sample_ms, live_ms, flags = struct.unpack_from("<BIIB", payload, 0)
    return {
        "name": payload[10:].decode("utf-8"),
        "sample_ms": sample_ms,
        "live_ms": live_ms,
        "logging": bool(flags & 1),
        "example_mode": bool(flags & 2),
    }


def decode_sample(payload: bytes) -> dict:
    if len(payload) != 44:
        raise ValueError(f"Expected 44-byte sample payload, got {len(payload)}")
    version = payload[1]
    sequence, uptime, available, temp_c100, hum_c100, pressure, vision, sound, batt_mv, batt_pct = struct.unpack_from(
        "<IQIIiIIIHB", payload, 4
    )
    return {
        "version": version,
        "sequence": sequence,
        "uptime": uptime,
        "available": available,
        "temperature": temp_c100 / 100.0,
        "humidity": hum_c100 / 100.0,
        "pressure": pressure,
        "vision": vision,
        "sound": sound,
        "battery_mv": batt_mv,
        "battery_percent": None if batt_pct == 255 else batt_pct,
    }


def decode_storage(payload: bytes) -> dict:
    if len(payload) < 13:
        raise ValueError(f"Expected >= 13-byte storage payload, got {len(payload)}")
    flags = payload[0]
    errno = payload[1]
    total_kib, free_kib = struct.unpack_from("<II", payload, 4)
    return {
        "mounted": bool(flags & 1),
        "paused": bool(flags & 2),
        "errno": errno,
        "total_kib": total_kib,
        "free_kib": free_kib,
    }


def decode_telemetry(payload: bytes) -> dict:
    if len(payload) < 52:
        raise ValueError(f"Expected >= 52-byte telemetry payload, got {len(payload)}")
    version, flags = payload[0], payload[1]
    uptime_ms, imu_seq, mic_seq = struct.unpack_from("<III", payload, 4)
    ax, ay, az, gx, gy, gz = struct.unpack_from("<iiiiii", payload, 16)
    mic_rms, mic_peak = struct.unpack_from("<HH", payload, 40)
    sound_events = struct.unpack_from("<I", payload, 48)[0]
    return {
        "version": version,
        "imu_valid": bool(flags & 0x01),
        "mic_valid": bool(flags & 0x02),
        "sd_mounted": bool(flags & 0x08),
        "sound_active": bool(flags & 0x10),
        "uptime_ms": uptime_ms,
        "imu_seq": imu_seq,
        "mic_seq": mic_seq,
        "accel": [ax / 1000.0, ay / 1000.0, az / 1000.0],
        "gyro": [gx / 1000.0, gy / 1000.0, gz / 1000.0],
        "mic_rms": mic_rms,
        "mic_peak": mic_peak,
        "sound_events": sound_events,
    }


def control_request(item: int, value: int) -> bytes:
    return struct.pack("<BH", item & 0xFF, value & 0xFFFF)


def decode_control(payload: bytes) -> dict:
    if len(payload) != 12:
        raise ValueError(f"Expected 12-byte control payload, got {len(payload)}")
    batt_mv = struct.unpack_from("<H", payload, 4)[0]
    return {
        "version": payload[0],
        "power_mode": payload[1],
        "grove_voltage": payload[2],
        "battery_percent": None if payload[3] == 255 else payload[3],
        "battery_mv": batt_mv,
        "charge_state": payload[6],
        "peripherals": payload[7],
        "support_mask": payload[8],
        "chrg_sta_high": payload[9] != 0,
        "charge_done_high": payload[10] != 0,
        "grove_rail": payload[11] or payload[2],
    }


def parse_file_list(payload: bytes) -> List[dict]:
    files: List[dict] = []
    offset = 0
    while offset < len(payload):
        if offset + 5 > len(payload):
            raise ValueError("Truncated file list entry header")
        name_len = payload[offset]
        size = struct.unpack_from("<I", payload, offset + 1)[0]
        offset += 5
        if offset + name_len > len(payload):
            raise ValueError("Truncated file list entry name")
        name = payload[offset : offset + name_len].decode("utf-8")
        offset += name_len
        files.append({"name": name, "size": size})
    return files


def file_read_request(name: str, offset: int, length: int = MAX_FILE_CHUNK) -> bytes:
    encoded = name.encode("utf-8")
    if not encoded or len(encoded) > 255:
        raise ValueError("Filename must be 1-255 UTF-8 bytes")
    return struct.pack("<IHB", offset, length, len(encoded)) + encoded
