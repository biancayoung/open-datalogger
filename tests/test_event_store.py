#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import csv
import importlib.util
import json
import re
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("event_store", REPO_ROOT / "sdk/event-store/event_store.py")
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class EventStoreTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.outbox = self.root / "outbox"
        self.archive = self.root / "archive"
        self.store = MOD.HostEventStore(self.archive)

    def tearDown(self):
        self.tmp.cleanup()

    def _sample_manifest(self, seq=1, clock_synced=False, **extra):
        return MOD.build_event_manifest(
            device_id="STA01",
            site_id="site-field-01",
            boot_id=7,
            sequence=seq,
            firmware_version="0.12.1",
            uptime_start_ms=10000,
            uptime_end_ms=12500,
            noise_floor=4,
            rms_max=364,
            peak_max=1390,
            detector_thresholds={"min_start_rms": 25, "min_end_rms": 12},
            utc_start="2026-12-24T06:15:30Z" if clock_synced else None,
            utc_end="2026-12-24T06:15:32Z" if clock_synced else None,
            clock_source="olp_utc" if clock_synced else "uptime_only",
            clock_sync_status="synced" if clock_synced else "unsynchronized",
            clock_uncertainty_ms=50 if clock_synced else None,
            clock_sync_quality="synced_high" if clock_synced else "unsynchronized",
            **extra,
        )

    def test_publish_ingest_idempotency_and_export(self):
        manifest = self._sample_manifest(seq=42, clock_synced=True)
        jpeg = b"\xff\xd8\xff\xe0" + (b"X" * 1024) + b"\xff\xd9"
        manifest_path = MOD.publish_event_bundle(self.outbox, manifest, image_bytes=jpeg)

        self.assertEqual(manifest_path.name, "STA01-BOOT07-0000042.JSON")
        self.assertTrue((self.outbox / "STA01-BOOT07-0000042.JPG").is_file())
        self.assertFalse((self.outbox / "STA01-BOOT07-0000042.JSON.tmp").exists())

        first = self.store.ingest_manifest(manifest_path)
        self.assertEqual(first["status"], "verified")
        self.assertEqual(first["errors"], [])

        second = self.store.ingest_manifest(manifest_path)
        self.assertTrue(second.get("duplicate_skipped"))

        exported = self.store.export_verified()
        self.assertEqual(exported["exported_events"], 1)
        with Path(exported["csv_path"]).open(encoding="utf-8") as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["event_id"], "STA01-BOOT07-0000042")
        self.assertEqual(rows[0]["clock_sync_quality"], "synced_high")
        self.assertEqual(rows[0]["image_crc32"], MOD.crc32_bytes(jpeg))

    def test_rejects_missing_or_corrupted_artifact_as_partial(self):
        manifest = self._sample_manifest(seq=43)
        jpeg = b"\xff\xd8\xff\xe0" + (b"Y" * 512) + b"\xff\xd9"
        manifest_path = MOD.publish_event_bundle(self.outbox, manifest, image_bytes=jpeg)

        (self.outbox / "STA01-BOOT07-0000043.JPG").write_bytes(b"\xff\xd8corrupt")
        res = self.store.ingest_manifest(manifest_path)
        self.assertEqual(res["status"], "partial")
        self.assertTrue(any("size mismatch" in e or "CRC32 mismatch" in e for e in res["errors"]))
        exported = self.store.export_verified()
        self.assertEqual(exported["exported_events"], 0)

    def test_rejects_tampered_manifest_crc(self):
        manifest = self._sample_manifest(seq=44, clock_synced=False)
        manifest_path = MOD.publish_event_bundle(self.outbox, manifest)
        doc = json.loads(manifest_path.read_text(encoding="utf-8"))
        doc["rms_max"] = 9999
        manifest_path.write_text(json.dumps(doc), encoding="utf-8")

        res = self.store.ingest_manifest(manifest_path)
        self.assertEqual(res["status"], "failed")
        self.assertTrue(any("manifest_crc32 mismatch" in e for e in res["errors"]))

    def test_species_predictions_validation_and_export(self):
        manifest = self._sample_manifest(
            seq=45,
            inference_processor="Grove Vision AI V2 / HX6538 / Ethos-U55",
            inference_firmware_version="audio-0.1.0",
            inference_sequence=99,
            model_version="example-student-v1",
            model_crc32="01234567",
            model_format="TFLite INT8 Vela",
            vela_compiler_version="5.3.0",
            species_set_version="example-set-v1",
            species_class_count=10,
            species_predictions=[{"class_id": 3, "confidence": 87, "name": "Example Species"}],
        )
        mpath = MOD.publish_event_bundle(self.outbox, manifest, image_bytes=b"\xff\xd8img\xff\xd9")
        self.assertEqual(self.store.ingest_manifest(mpath)["status"], "verified")
        exported = self.store.export_verified()
        with Path(exported["csv_path"]).open(encoding="utf-8", newline="") as stream:
            row = next(csv.DictReader(stream))
        self.assertEqual(row["top_species_id"], "3")
        self.assertEqual(row["top_species_confidence"], "87")

        bad = self._sample_manifest(seq=46, species_predictions=[{"class_id": 3, "confidence": 101}])
        errors = MOD.verify_manifest_integrity(bad)
        self.assertTrue(any("confidence" in e for e in errors))

    def test_outbox_recovery_and_retention(self):
        manifest = self._sample_manifest(seq=47)
        mpath = MOD.publish_event_bundle(self.outbox, manifest, image_bytes=b"\xff\xd8" + b"Z" * 128 + b"\xff\xd9")
        (self.outbox / "PARTIAL.JSON.tmp").write_bytes(b"{incomplete")
        (self.outbox / "ORPHAN.JPG").write_bytes(b"\xff\xd8\xff\xd9")

        rec = MOD.recover_outbox(self.outbox)
        self.assertEqual(rec["removed_tmp"], ["PARTIAL.JSON.tmp"])
        self.assertEqual(rec["valid_manifests"], 1)
        self.assertEqual(rec["orphan_media"], ["ORPHAN.JPG"])

        eid = manifest["event_id"]
        ret = MOD.apply_station_retention(
            self.outbox, verified_ids={eid}, exported_ids={eid}, grace_seconds=0.0
        )
        self.assertEqual(ret["expired_events"], [eid])
        self.assertTrue((self.outbox / "tombstones" / f"{eid}.TOMBSTONE.JSON").is_file())
        self.assertTrue(mpath.is_file())

    def test_schemas_are_valid_json_and_match_required_fields(self):
        for name in ("event-manifest.schema.json", "device-metadata.schema.json"):
            schema_path = REPO_ROOT / "sdk/schemas/v1" / name
            doc = json.loads(schema_path.read_text(encoding="utf-8"))
            self.assertEqual(doc["$schema"], "https://json-schema.org/draft/2020-12/schema")
            self.assertIn("required", doc)

        manifest_schema = json.loads((REPO_ROOT / "sdk/schemas/v1/event-manifest.schema.json").read_text(encoding="utf-8"))
        for field in MOD.REQUIRED_MANIFEST_FIELDS:
            self.assertIn(field, manifest_schema["required"])

    def test_firmware_manifest_keys_are_strictly_alphabetical(self):
        main_c = (REPO_ROOT / "firmware/zephyr-nrf54/open_logger/src/main.c").read_text(encoding="utf-8")
        start = main_c.index("static void publish_observation_manifest(")
        end = main_c.index("uint32_t mcrc = crc32_ieee(", start)
        fn = main_c[start:end]
        cfg_keys = re.findall(r'\\"([a-z0-9_]+)\\":', fn.split("grove_config_fields, sizeof(grove_config_fields),")[1].split(");")[0])
        mdl_keys = re.findall(r'\\"([a-z0-9_]+)\\":', fn.split("grove_model_fields, sizeof(grove_model_fields),")[1].split(");")[0])
        prep_keys = re.findall(r'\\"([a-z0-9_]+)\\":', fn.split("grove_prep_field, sizeof(grove_prep_field),")[1].split(");")[0])
        sp_keys = re.findall(r'\\"([a-z0-9_]+)\\":', fn.split("grove_species_fields, sizeof(grove_species_fields),")[1].split(");")[0])
        vela_keys = re.findall(r'\\"([a-z0-9_]+)\\":', fn.split("grove_vela_field, sizeof(grove_vela_field),")[1].split(");")[0])
        fmt_block = fn.split("canonical, sizeof(canonical),")[1].split("boot_id, capture_status")[0]
        raw_fmt = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', fmt_block)).replace('\\"', '"')
        filled = re.sub(r':"%s"', ':"x"', raw_fmt)
        filled = re.sub(r':%s(?=[,%}])', ':null', filled)
        filled = re.sub(r':%[ud]', ':0', filled)
        slot_strs = [
            ",".join(f'"{k}":0' for k in cfg_keys) + ",",
            ",".join(f'"{k}":0' for k in mdl_keys) + ",",
            ",".join(f'"{k}":0' for k in prep_keys) + ",",
            ",".join(f'"{k}":0' for k in sp_keys) + ",",
            "," + ",".join(f'"{k}":0' for k in vela_keys),
        ]
        for s in slot_strs:
            filled = filled.replace("%s", s, 1)
        parsed = json.loads(filled)
        ordered_keys = list(parsed.keys())
        self.assertEqual(ordered_keys, sorted(ordered_keys), "Firmware manifest keys must be strictly alphabetical")


if __name__ == "__main__":
    unittest.main()
