#!/usr/bin/env python3
import argparse
import array
import collections
import datetime
import hashlib
import json
import math
import struct
import sys
import time
import wave
import zlib
from pathlib import Path

import serial

OLP_VERSION = 1
OLP_MAX_PAYLOAD = 1014
OLP_PING = 0x01
OLP_GET_INFO = 0x02
OLP_AUDIO_CAPTURE = 0x20
OLP_PONG = 0x81
OLP_INFO = 0x82
OLP_ACK = 0x8E
OLP_ERROR = 0x8F
OLP_AUDIO_META = 0xA0
OLP_AUDIO_DATA = 0xA1


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x8408 if crc & 1 else 0)
    return crc & 0xFFFF


def encode_frame(frame_type, sequence, payload=b""):
    if len(payload) > OLP_MAX_PAYLOAD:
        raise ValueError("OLP payload is too large")
    frame = bytearray(b"OL")
    frame.extend((OLP_VERSION, frame_type))
    frame.extend(struct.pack("<HH", len(payload), sequence))
    frame.extend(payload)
    frame.extend(struct.pack("<H", crc16(frame)))
    return bytes(frame)


class FrameDecoder:
    def __init__(self):
        self.buffer = bytearray()
        self.frames = collections.deque()

    def feed(self, data):
        self.buffer.extend(data)
        while True:
            start = self.buffer.find(b"OL")
            if start < 0:
                trailing_header = self.buffer[-1:] == b"O"
                self.buffer.clear()
                if trailing_header:
                    self.buffer.append(ord("O"))
                return
            if start:
                del self.buffer[:start]
            if len(self.buffer) < 8:
                return
            payload_length = struct.unpack_from("<H", self.buffer, 4)[0]
            if self.buffer[2] != OLP_VERSION or payload_length > OLP_MAX_PAYLOAD:
                del self.buffer[0]
                continue
            total = 10 + payload_length
            if len(self.buffer) < total:
                return
            candidate = bytes(self.buffer[:total])
            if crc16(candidate[:-2]) != struct.unpack_from("<H", candidate, total - 2)[0]:
                del self.buffer[0]
                continue
            del self.buffer[:total]
            self.frames.append(
                (
                    candidate[3],
                    struct.unpack_from("<H", candidate, 6)[0],
                    candidate[8:-2],
                )
            )


def read_frame(port, decoder, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if decoder.frames:
            return decoder.frames.popleft()
        waiting = getattr(port, "in_waiting", 0)
        decoder.feed(port.read(max(1, waiting)))
    raise TimeoutError("Timed out waiting for the capture firmware")


def expect_frame(port, decoder, expected_type, sequence, timeout=5):
    frame_type, actual_sequence, payload = read_frame(port, decoder, timeout)
    if frame_type == OLP_ERROR:
        code = payload[0] if payload else 0
        raise RuntimeError(f"Capture firmware returned OLP error {code}")
    if frame_type != expected_type or actual_sequence != sequence:
        raise RuntimeError(
            f"Unexpected OLP frame type=0x{frame_type:02x} sequence={actual_sequence}"
        )
    return payload


def write_wav(output, pcm, metadata):
    output.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(output), "wb") as wav:
        wav.setnchannels(metadata["channels"])
        wav.setsampwidth(metadata["bits_per_sample"] // 8)
        wav.setframerate(metadata["sample_rate_hz"])
        wav.writeframes(pcm)
    sidecar = output.with_suffix(output.suffix + ".json")
    sidecar.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")


def capture_wav(port, output):
    decoder = FrameDecoder()
    if hasattr(port, "reset_input_buffer"):
        port.reset_input_buffer()

    port.write(encode_frame(OLP_PING, 1))
    expect_frame(port, decoder, OLP_PONG, 1)
    port.write(encode_frame(OLP_GET_INFO, 2))
    info = expect_frame(port, decoder, OLP_INFO, 2).decode("utf-8")
    if "code=OPEN_LOGGER_AUDIO_CAPTURE" not in info:
        raise RuntimeError(f"Wrong firmware on this port: {info}")

    started = time.monotonic()
    port.write(encode_frame(OLP_AUDIO_CAPTURE, 3))
    payload = expect_frame(port, decoder, OLP_AUDIO_META, 3, timeout=8)
    if len(payload) != 20:
        raise RuntimeError("Invalid audio metadata length")
    rate, bits, channels, byte_count, capture_ms, expected_crc = struct.unpack(
        "<IHHIII", payload
    )
    if (rate, bits, channels, byte_count) != (16000, 16, 1, 32000):
        raise RuntimeError(
            f"Unexpected format: {rate} Hz, {bits}-bit, {channels} channels, {byte_count} bytes"
        )

    pcm = bytearray()
    while len(pcm) < byte_count:
        payload = expect_frame(port, decoder, OLP_AUDIO_DATA, 3, timeout=10)
        if len(payload) < 4:
            raise RuntimeError("Truncated audio data frame")
        offset = struct.unpack_from("<I", payload)[0]
        if offset != len(pcm):
            raise RuntimeError(f"Out-of-order audio chunk: offset {offset}, expected {len(pcm)}")
        chunk = payload[4:]
        if not chunk or len(chunk) > 512 or len(pcm) + len(chunk) > byte_count:
            raise RuntimeError("Invalid audio chunk length")
        pcm.extend(chunk)

    acknowledgement = expect_frame(port, decoder, OLP_ACK, 3)
    if len(acknowledgement) != 4 or struct.unpack("<I", acknowledgement)[0] != byte_count:
        raise RuntimeError("Invalid capture acknowledgement")
    actual_crc = zlib.crc32(pcm) & 0xFFFFFFFF
    if actual_crc != expected_crc:
        raise RuntimeError(f"Audio CRC mismatch: {actual_crc:08x} != {expected_crc:08x}")

    samples = array.array("h", pcm)
    if sys.byteorder != "little":
        samples.byteswap()
    rms = math.sqrt(sum(sample * sample for sample in samples) / len(samples))
    peak = max(abs(sample) for sample in samples)
    metadata = {
        "recorded_at": datetime.datetime.now().astimezone().isoformat(),
        "source_device": "Open Datalogger V1.0a XIAO nRF54LM20A PDM microphone",
        "firmware": info,
        "sample_rate_hz": rate,
        "bits_per_sample": bits,
        "channels": channels,
        "sample_count": len(samples),
        "duration_seconds": len(samples) / rate,
        "capture_ms_on_device": capture_ms,
        "transfer_seconds": round(time.monotonic() - started, 3),
        "pcm_bytes": byte_count,
        "crc32": f"{actual_crc:08x}",
        "sha256": hashlib.sha256(pcm).hexdigest(),
        "rms": round(rms, 3),
        "peak": peak,
    }
    write_wav(Path(output), bytes(pcm), metadata)
    return metadata


def main():
    parser = argparse.ArgumentParser(
        description="Capture one second of 16 kHz mono PCM and save a CRC-verified WAV."
    )
    parser.add_argument("--port", required=True, help="Debug UART port (e.g., COM3 or /dev/ttyACM0)")
    parser.add_argument("--output", required=True, type=Path, help="Output WAV path")
    args = parser.parse_args()

    with serial.Serial(args.port, 115200, timeout=0.1) as port:
        metadata = capture_wav(port, args.output)
    print(json.dumps(metadata, indent=2))
    print(f"Saved {args.output}")


if __name__ == "__main__":
    main()
