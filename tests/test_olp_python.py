#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import importlib.util
import struct
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("olp", REPO_ROOT / "sdk/protocol/olp.py")
OLP = importlib.util.module_from_spec(SPEC)
sys.modules["olp"] = OLP
SPEC.loader.exec_module(OLP)


class OlpPythonTests(unittest.TestCase):
    def test_crc16_kermit_check_vector(self):
        self.assertEqual(OLP.crc16(b"123456789"), 0x6F91)

    def test_frame_round_trip_and_corruption_resync(self):
        payload = b"hello-olp"
        frame = OLP.encode_frame(OLP.TYPES["info_response"], 0x1234, payload)
        self.assertEqual(len(frame), len(payload) + 10)
        self.assertEqual(frame[6], 0x34)
        self.assertEqual(frame[7], 0x12)

        received = []
        logs = []
        decoder = OLP.FrameDecoder(received.append, logs.append)
        decoder.push(b"boot log line\n")
        for b in frame:
            decoder.push(bytes([b]))

        self.assertEqual(logs, ["boot log line"])
        self.assertEqual(len(received), 1)
        self.assertEqual(received[0].msg_type, OLP.TYPES["info_response"])
        self.assertEqual(received[0].sequence, 0x1234)
        self.assertEqual(received[0].payload, payload)

        corrupt = bytearray(frame)
        corrupt[9] ^= 0x80
        received.clear()
        decoder.push(bytes(corrupt))
        self.assertEqual(len(received), 0)
        decoder.push(frame)
        self.assertEqual(len(received), 1)

    def test_config_round_trip(self):
        raw = OLP.encode_config("Forest 01", 10000, 1000, True, False)
        cfg = OLP.decode_config(raw)
        self.assertEqual(
            cfg,
            {"name": "Forest 01", "sample_ms": 10000, "live_ms": 1000, "logging": True, "example_mode": False},
        )

    def test_decode_storage_and_telemetry_and_file_list(self):
        storage_payload = bytearray(13)
        storage_payload[0] = 1
        struct.pack_into("<II", storage_payload, 4, 1024, 512)
        st = OLP.decode_storage(bytes(storage_payload))
        self.assertTrue(st["mounted"])
        self.assertEqual(st["total_kib"], 1024)
        self.assertEqual(st["free_kib"], 512)

        tel_payload = bytearray(52)
        tel_payload[0] = 1
        tel_payload[1] = 0x1B
        struct.pack_into("<III", tel_payload, 4, 1234, 20, 30)
        struct.pack_into("<iiiiii", tel_payload, 16, 212, -209, 10335, -1539, 0, 0)
        struct.pack_into("<HH", tel_payload, 40, 14, 45)
        struct.pack_into("<I", tel_payload, 48, 42)
        tel = OLP.decode_telemetry(bytes(tel_payload))
        self.assertTrue(tel["imu_valid"] and tel["mic_valid"] and tel["sd_mounted"] and tel["sound_active"])
        self.assertEqual(tel["accel"], [0.212, -0.209, 10.335])
        self.assertEqual(tel["gyro"][0], -1.539)
        self.assertEqual(tel["sound_events"], 42)

        flist = bytes([7, 32, 0, 0, 0]) + b"ENV.CSV"
        parsed = OLP.parse_file_list(flist)
        self.assertEqual(parsed, [{"name": "ENV.CSV", "size": 32}])
        self.assertEqual(len(OLP.file_read_request("ENV.CSV", 32, 504)), 14)


if __name__ == "__main__":
    unittest.main()
