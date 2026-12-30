#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Versioned observation-event manifest contract, atomic filesystem outbox/store,
idempotent host ingester, CRC/completeness verifier, and CSV/JSON exporter.
"""
import argparse
import csv
import datetime
import json
import os
import zlib
from pathlib import Path

SCHEMA_VERSION = "1.0.0"

EVENT_STATES = ("pending", "partial", "verified", "exported", "failed")
CLOCK_QUALITIES = ("synced_high", "synced_degraded", "unsynchronized")

REQUIRED_MANIFEST_FIELDS = (
    "schema_version",
    "event_id",
    "device_id",
    "site_id",
    "boot_id",
    "firmware_version",
    "uptime_start_ms",
    "uptime_end_ms",
    "duration_ms",
    "clock_source",
    "clock_sync_status",
    "clock_sync_quality",
)


def make_event_id(device_id: str, boot_id: int, sequence: int) -> str:
    dev = "".join(ch for ch in str(device_id).upper() if ch.isalnum())[:12] or "STA01"
    return f"{dev}-BOOT{int(boot_id):02d}-{int(sequence):07d}"


def crc32_bytes(data: bytes) -> str:
    return f"{zlib.crc32(data) & 0xFFFFFFFF:08x}"


def crc32_file(path: Path) -> str:
    crc = 0
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(65536)
            if not chunk:
                break
            crc = zlib.crc32(chunk, crc)
    return f"{crc & 0xFFFFFFFF:08x}"


def canonical_manifest_bytes(manifest: dict) -> bytes:
    """Canonical JSON payload for schema_version 1.0.0: UTF-8, sorted keys, compact separators, manifest_crc32 & manifest_size_bytes omitted."""
    payload = {k: v for k, v in manifest.items() if k not in ("manifest_crc32", "manifest_size_bytes")}
    return json.dumps(payload, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def finalize_manifest(manifest: dict) -> dict:
    """Attach schema_version, canonical manifest_crc32, and serialized manifest_size_bytes."""
    doc = dict(manifest)
    doc["schema_version"] = SCHEMA_VERSION
    canonical = canonical_manifest_bytes(doc)
    doc["manifest_crc32"] = crc32_bytes(canonical)
    doc["manifest_size_bytes"] = 0
    raw = json.dumps(doc, indent=2, sort_keys=True).encode("utf-8") + b"\n"
    doc["manifest_size_bytes"] = len(raw)
    raw2 = json.dumps(doc, indent=2, sort_keys=True).encode("utf-8") + b"\n"
    if len(raw2) != len(raw):
        doc["manifest_size_bytes"] = len(raw2)
    return doc


def verify_manifest_integrity(manifest: dict) -> list:
    errors = []
    if manifest.get("schema_version") != SCHEMA_VERSION:
        errors.append(f"Unsupported schema_version: {manifest.get('schema_version')}")
    for field in REQUIRED_MANIFEST_FIELDS:
        if field not in manifest or manifest[field] in (None, ""):
            errors.append(f"Missing required field: {field}")
    if manifest.get("clock_sync_quality") not in CLOCK_QUALITIES:
        errors.append(f"Invalid clock_sync_quality: {manifest.get('clock_sync_quality')}")
    if manifest.get("clock_sync_status") != "synced" and manifest.get("clock_sync_quality") != "unsynchronized":
        errors.append("Unsynchronized clock must set clock_sync_quality='unsynchronized'")
    predictions = manifest.get("species_predictions", [])
    if not isinstance(predictions, list) or len(predictions) > 8:
        errors.append("species_predictions must be a top-k list containing at most 8 entries")
    else:
        seen_ids = set()
        if predictions and (not manifest.get("species_set_version") or manifest.get("species_class_count", 0) <= 0):
            errors.append("Species predictions require species_set_version and positive species_class_count")
        for prediction in predictions:
            class_id = prediction.get("class_id") if isinstance(prediction, dict) else None
            confidence = prediction.get("confidence") if isinstance(prediction, dict) else None
            if not isinstance(class_id, int) or not 0 <= class_id <= 255 or class_id in seen_ids:
                errors.append("Each species prediction requires a unique class_id in 0..255")
            if not isinstance(confidence, int) or not 0 <= confidence <= 100:
                errors.append("Each species prediction requires confidence in 0..100")
            if isinstance(class_id, int):
                seen_ids.add(class_id)
    expected_crc = manifest.get("manifest_crc32")
    if not expected_crc:
        errors.append("Missing manifest_crc32")
    else:
        actual_crc = crc32_bytes(canonical_manifest_bytes(manifest))
        if str(expected_crc).lower() != actual_crc:
            errors.append(f"manifest_crc32 mismatch: expected {expected_crc}, got {actual_crc}")
    return errors


def atomic_write_bytes(path: Path, data: bytes):
    """Write to temporary file, flush + fsync, then atomically rename into place."""
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = path.with_name(path.name + ".tmp")
    with tmp_path.open("wb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())
    os.replace(tmp_path, path)


def build_event_manifest(
    *,
    device_id: str,
    site_id: str,
    boot_id: int,
    sequence: int,
    firmware_version: str,
    uptime_start_ms: int,
    uptime_end_ms: int,
    noise_floor: int = 0,
    rms_max: int = 0,
    peak_max: int = 0,
    detector_thresholds: dict = None,
    utc_start: str = None,
    utc_end: str = None,
    clock_source: str = "uptime_only",
    clock_sync_status: str = "unsynchronized",
    clock_synced_at: str = None,
    clock_uncertainty_ms: int = None,
    clock_sync_quality: str = "unsynchronized",
    image_filename: str = None,
    image_expected_size_bytes: int = 0,
    image_actual_size_bytes: int = 0,
    image_crc32: str = None,
    audio_filename: str = None,
    audio_expected_size_bytes: int = 0,
    audio_actual_size_bytes: int = 0,
    audio_crc32: str = None,
    capture_status: str = "ok",
    audio_status: str = "not_captured",
    storage_status: str = "committed",
    dropped_audio_blocks: int = 0,
    queue_overflow_count: int = 0,
    error_code: int = 0,
    config_version: str = "1.0.0",
    config_crc32: str = None,
    model_version: str = "none",
    model_crc32: str = None,
    model_format: str = "none",
    vela_compiler_version: str = None,
    inference_processor: str = "open_datalogger_nrf54lm20a",
    inference_firmware_version: str = None,
    inference_sequence: int = 0,
    species_set_version: str = None,
    species_class_count: int = 0,
    species_predictions: list = None,
    preprocessing_version: str = "hpf-1khz-q8",
    student_probabilities: dict = None,
) -> dict:
    event_id = make_event_id(device_id, boot_id, sequence)
    doc = {
        "schema_version": SCHEMA_VERSION,
        "event_id": event_id,
        "device_id": device_id,
        "site_id": site_id,
        "boot_id": int(boot_id),
        "sequence": int(sequence),
        "firmware_version": firmware_version,
        "config_version": config_version,
        "config_crc32": config_crc32,
        "model_version": model_version,
        "model_crc32": model_crc32,
        "model_format": model_format,
        "vela_compiler_version": vela_compiler_version,
        "inference_processor": inference_processor,
        "inference_firmware_version": inference_firmware_version,
        "inference_sequence": int(inference_sequence),
        "species_set_version": species_set_version,
        "species_class_count": int(species_class_count),
        "species_predictions": species_predictions or [],
        "preprocessing_version": preprocessing_version,
        "utc_start": utc_start,
        "utc_end": utc_end,
        "uptime_start_ms": int(uptime_start_ms),
        "uptime_end_ms": int(uptime_end_ms),
        "duration_ms": max(0, int(uptime_end_ms) - int(uptime_start_ms)),
        "clock_source": clock_source,
        "clock_sync_status": clock_sync_status,
        "clock_synced_at": clock_synced_at,
        "clock_uncertainty_ms": clock_uncertainty_ms,
        "clock_sync_quality": clock_sync_quality,
        "noise_floor": int(noise_floor),
        "rms_max": int(rms_max),
        "peak_max": int(peak_max),
        "detector_thresholds": detector_thresholds or {},
        "student_probabilities": student_probabilities or {},
        "audio_filename": audio_filename,
        "audio_expected_size_bytes": int(audio_expected_size_bytes),
        "audio_actual_size_bytes": int(audio_actual_size_bytes),
        "audio_crc32": audio_crc32,
        "image_filename": image_filename,
        "image_expected_size_bytes": int(image_expected_size_bytes),
        "image_actual_size_bytes": int(image_actual_size_bytes),
        "image_crc32": image_crc32,
        "capture_status": capture_status,
        "audio_status": audio_status,
        "storage_status": storage_status,
        "sync_status": "pending",
        "ingest_status": "pending",
        "export_status": "pending",
        "dropped_audio_blocks": int(dropped_audio_blocks),
        "queue_overflow_count": int(queue_overflow_count),
        "error_code": int(error_code),
    }
    return finalize_manifest(doc)


def publish_event_bundle(outbox_dir: Path, manifest: dict, image_bytes: bytes = None, audio_bytes: bytes = None) -> Path:
    """
    Atomically publish event artifacts first, then publish the finalized manifest LAST
    so a visible manifest never points to an uncommitted artifact.
    """
    outbox_dir.mkdir(parents=True, exist_ok=True)
    doc = dict(manifest)
    event_id = doc["event_id"]

    if image_bytes is not None:
        img_name = doc.get("image_filename") or f"{event_id}.JPG"
        doc["image_filename"] = img_name
        doc["image_expected_size_bytes"] = doc.get("image_expected_size_bytes") or len(image_bytes)
        doc["image_actual_size_bytes"] = len(image_bytes)
        doc["image_crc32"] = crc32_bytes(image_bytes)
        atomic_write_bytes(outbox_dir / img_name, image_bytes)

    if audio_bytes is not None:
        wav_name = doc.get("audio_filename") or f"{event_id}.WAV"
        doc["audio_filename"] = wav_name
        doc["audio_expected_size_bytes"] = doc.get("audio_expected_size_bytes") or len(audio_bytes)
        doc["audio_actual_size_bytes"] = len(audio_bytes)
        doc["audio_crc32"] = crc32_bytes(audio_bytes)
        atomic_write_bytes(outbox_dir / wav_name, audio_bytes)

    finalized = finalize_manifest(doc)
    manifest_path = outbox_dir / f"{event_id}.JSON"
    atomic_write_bytes(manifest_path, (json.dumps(finalized, indent=2, sort_keys=True) + "\n").encode("utf-8"))
    return manifest_path


class HostEventStore:
    """Filesystem-backed host archive with idempotent ingest, completeness/CRC verification, journal, and CSV/JSON export."""

    def __init__(self, root_dir: Path):
        self.root = Path(root_dir)
        self.events_dir = self.root / "events"
        self.exports_dir = self.root / "exports"
        self.journal_path = self.root / "ingest-journal.jsonl"
        self.events_dir.mkdir(parents=True, exist_ok=True)
        self.exports_dir.mkdir(parents=True, exist_ok=True)

    def _append_journal(self, record: dict):
        record = {"recorded_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"), **record}
        with self.journal_path.open("a", encoding="utf-8") as stream:
            stream.write(json.dumps(record, sort_keys=True) + "\n")
            stream.flush()
            os.fsync(stream.fileno())

    def _verify_artifact(self, source_dir: Path, filename: str, expected_size: int, actual_size: int, expected_crc: str, label: str):
        errors = []
        if not filename:
            return errors, None
        path = source_dir / filename
        if not path.is_file():
            errors.append(f"Missing {label} artifact: {filename}")
            return errors, None
        disk_size = path.stat().st_size
        if expected_size and disk_size != expected_size:
            errors.append(f"{label} size mismatch (expected {expected_size}, disk {disk_size})")
        if actual_size and disk_size != actual_size:
            errors.append(f"{label} actual_size mismatch (manifest {actual_size}, disk {disk_size})")
        disk_crc = crc32_file(path)
        if expected_crc and disk_crc != str(expected_crc).lower():
            errors.append(f"{label} CRC32 mismatch (manifest {expected_crc}, disk {disk_crc})")
        return errors, path

    def ingest_manifest(self, manifest_path: Path) -> dict:
        source_dir = manifest_path.parent
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception as exc:
            entry = {"event_id": manifest_path.stem, "status": "failed", "errors": [f"Invalid JSON: {exc}"]}
            self._append_journal(entry)
            return entry

        event_id = manifest.get("event_id") or manifest_path.stem
        target_dir = self.events_dir / event_id
        state_file = target_dir / "ingest-state.json"

        if state_file.is_file():
            existing = json.loads(state_file.read_text(encoding="utf-8"))
            if existing.get("status") in ("verified", "exported"):
                return {"event_id": event_id, "status": existing["status"], "duplicate_skipped": True, "errors": []}

        errors = verify_manifest_integrity(manifest)
        img_errs, img_path = self._verify_artifact(
            source_dir,
            manifest.get("image_filename"),
            manifest.get("image_expected_size_bytes", 0),
            manifest.get("image_actual_size_bytes", 0),
            manifest.get("image_crc32"),
            "image",
        )
        wav_errs, wav_path = self._verify_artifact(
            source_dir,
            manifest.get("audio_filename"),
            manifest.get("audio_expected_size_bytes", 0),
            manifest.get("audio_actual_size_bytes", 0),
            manifest.get("audio_crc32"),
            "audio",
        )
        errors.extend(img_errs)
        errors.extend(wav_errs)

        if errors:
            status = "partial" if (img_errs or wav_errs) and not verify_manifest_integrity(manifest) else "failed"
            target_dir.mkdir(parents=True, exist_ok=True)
            state = {"event_id": event_id, "status": status, "errors": errors, "source_manifest": str(manifest_path)}
            atomic_write_bytes(state_file, (json.dumps(state, indent=2) + "\n").encode("utf-8"))
            self._append_journal(state)
            return state

        target_dir.mkdir(parents=True, exist_ok=True)
        copied = {}
        if img_path is not None:
            dest_img = target_dir / img_path.name
            atomic_write_bytes(dest_img, img_path.read_bytes())
            copied["image"] = f"events/{event_id}/{img_path.name}"
        if wav_path is not None:
            dest_wav = target_dir / wav_path.name
            atomic_write_bytes(dest_wav, wav_path.read_bytes())
            copied["audio"] = f"events/{event_id}/{wav_path.name}"

        manifest["ingest_status"] = "verified"
        atomic_write_bytes(
            target_dir / f"{event_id}.JSON",
            (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode("utf-8"),
        )
        state = {
            "event_id": event_id,
            "status": "verified",
            "errors": [],
            "artifacts": copied,
            "clock_sync_quality": manifest.get("clock_sync_quality"),
        }
        atomic_write_bytes(state_file, (json.dumps(state, indent=2) + "\n").encode("utf-8"))
        self._append_journal(state)
        return state

    def ingest_directory(self, source_dir: Path) -> list:
        results = []
        for path in sorted(Path(source_dir).glob("*.JSON")):
            results.append(self.ingest_manifest(path))
        return results

    def export_verified(self) -> dict:
        rows = []
        for state_file in sorted(self.events_dir.glob("*/ingest-state.json")):
            state = json.loads(state_file.read_text(encoding="utf-8"))
            if state.get("status") not in ("verified", "exported"):
                continue
            event_id = state["event_id"]
            manifest_path = state_file.parent / f"{event_id}.JSON"
            if not manifest_path.is_file():
                continue
            m = json.loads(manifest_path.read_text(encoding="utf-8"))
            artifacts = state.get("artifacts", {})
            predictions = m.get("species_predictions", [])
            top_prediction = predictions[0] if predictions else {}
            rows.append({
                "event_id": event_id,
                "schema_version": m.get("schema_version"),
                "device_id": m.get("device_id"),
                "site_id": m.get("site_id"),
                "boot_id": m.get("boot_id"),
                "firmware_version": m.get("firmware_version"),
                "utc_start": m.get("utc_start") or "",
                "uptime_start_ms": m.get("uptime_start_ms"),
                "duration_ms": m.get("duration_ms"),
                "clock_sync_status": m.get("clock_sync_status"),
                "clock_sync_quality": m.get("clock_sync_quality"),
                "rms_max": m.get("rms_max"),
                "peak_max": m.get("peak_max"),
                "inference_processor": m.get("inference_processor") or "",
                "inference_sequence": m.get("inference_sequence", 0),
                "model_version": m.get("model_version") or "",
                "species_set_version": m.get("species_set_version") or "",
                "top_species_id": top_prediction.get("class_id", ""),
                "top_species_confidence": top_prediction.get("confidence", ""),
                "image_relpath": artifacts.get("image", ""),
                "image_crc32": m.get("image_crc32") or "",
                "audio_relpath": artifacts.get("audio", ""),
                "audio_crc32": m.get("audio_crc32") or "",
                "manifest_crc32": m.get("manifest_crc32") or "",
            })
            if state.get("status") != "exported":
                state["status"] = "exported"
                atomic_write_bytes(state_file, (json.dumps(state, indent=2) + "\n").encode("utf-8"))

        json_path = self.exports_dir / "events.json"
        csv_path = self.exports_dir / "events.csv"
        atomic_write_bytes(json_path, (json.dumps({"exported_events": len(rows), "events": rows}, indent=2) + "\n").encode("utf-8"))

        fieldnames = [
            "event_id", "schema_version", "device_id", "site_id", "boot_id", "firmware_version",
            "utc_start", "uptime_start_ms", "duration_ms", "clock_sync_status", "clock_sync_quality",
            "rms_max", "peak_max", "inference_processor", "inference_sequence", "model_version",
            "species_set_version", "top_species_id", "top_species_confidence",
            "image_relpath", "image_crc32", "audio_relpath", "audio_crc32", "manifest_crc32",
        ]
        tmp_csv = csv_path.with_name(csv_path.name + ".tmp")
        with tmp_csv.open("w", encoding="utf-8", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=fieldnames)
            writer.writeheader()
            writer.writerows(rows)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(tmp_csv, csv_path)
        return {"exported_events": len(rows), "csv_path": str(csv_path), "json_path": str(json_path)}


def recover_outbox(outbox_dir: Path) -> dict:
    """
    Scan outbox after reboot/power-cut:
    - Quarantine/remove incomplete *.tmp files (never publish partial artifacts as complete).
    - Identify orphaned media files without a valid manifest for inspection/resume.
    """
    outbox = Path(outbox_dir)
    removed_tmp = []
    valid_manifests = set()
    invalid_manifests = []
    if not outbox.is_dir():
        return {"removed_tmp": [], "valid_manifests": 0, "invalid_manifests": [], "orphan_media": []}

    for p in sorted(outbox.iterdir()):
        if not p.is_file():
            continue
        if p.name.lower().endswith(".tmp"):
            p.unlink()
            removed_tmp.append(p.name)
    for p in sorted(outbox.glob("*.JSON")):
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
            errs = verify_manifest_integrity(doc)
            if errs:
                invalid_manifests.append({"file": p.name, "errors": errs})
            else:
                valid_manifests.add(doc["event_id"])
        except Exception as exc:
            invalid_manifests.append({"file": p.name, "errors": [str(exc)]})

    referenced = set()
    for p in sorted(outbox.glob("*.JSON")):
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
            if doc.get("image_filename"):
                referenced.add(doc["image_filename"])
            if doc.get("audio_filename"):
                referenced.add(doc["audio_filename"])
        except Exception:
            pass

    orphan_media = []
    for p in sorted(outbox.iterdir()):
        if not p.is_file():
            continue
        if p.suffix.upper() in (".JPG", ".JPEG", ".WAV") and p.name not in referenced:
            orphan_media.append(p.name)
    return {
        "removed_tmp": removed_tmp,
        "valid_manifests": len(valid_manifests),
        "invalid_manifests": invalid_manifests,
        "orphan_media": orphan_media,
    }


def apply_station_retention(
    outbox_dir: Path,
    *,
    verified_ids: set,
    exported_ids: set,
    grace_seconds: float = 0.0,
    max_bytes: int = 0,
    policy_version: str = "1.0.0",
    actor: str = "retention-worker",
) -> dict:
    """
    Station outbox retention:
    - NEVER delete unsynced, partial, or failed events.
    - Delete media only after mirror verification + host export + grace period expiry.
    - Preserve versioned tombstones and append audit records.
    """
    outbox = Path(outbox_dir)
    tombstones_dir = outbox / "tombstones"
    audit_path = outbox / "retention-audit.jsonl"
    now = datetime.datetime.now(datetime.timezone.utc).timestamp()

    candidates = []
    total_bytes = 0
    for p in sorted(outbox.iterdir()):
        if p.is_file():
            total_bytes += p.stat().st_size

    for mpath in sorted(outbox.glob("*.JSON")):
        try:
            doc = json.loads(mpath.read_text(encoding="utf-8"))
        except Exception:
            continue
        if verify_manifest_integrity(doc):
            continue
        eid = doc["event_id"]
        if eid not in verified_ids or eid not in exported_ids:
            continue
        age = now - mpath.stat().st_mtime
        if age < grace_seconds:
            continue
        media_files = []
        for key in ("image_filename", "audio_filename"):
            fname = doc.get(key)
            if fname and (outbox / fname).is_file():
                media_files.append(outbox / fname)
        if media_files:
            candidates.append((mpath.stat().st_mtime, eid, media_files))

    candidates.sort(key=lambda item: item[0])
    expired_events = []
    freed_bytes = 0
    for _, eid, media_files in candidates:
        if max_bytes > 0 and (total_bytes - freed_bytes) <= max_bytes:
            break
        deleted_names = []
        for mf in media_files:
            sz = mf.stat().st_size
            mf.unlink()
            freed_bytes += sz
            deleted_names.append(mf.name)
        tombstone = {
            "schema_version": SCHEMA_VERSION,
            "event_id": eid,
            "deletion_scope": "station_media_only",
            "deleted_files": deleted_names,
            "reason": "verified_exported_grace_expired",
            "actor": actor,
            "utc_time": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
            "policy_version": policy_version,
        }
        tombstones_dir.mkdir(parents=True, exist_ok=True)
        atomic_write_bytes(tombstones_dir / f"{eid}.TOMBSTONE.JSON", (json.dumps(tombstone, indent=2, sort_keys=True) + "\n").encode("utf-8"))
        with audit_path.open("a", encoding="utf-8") as stream:
            stream.write(json.dumps(tombstone, sort_keys=True) + "\n")
        expired_events.append(eid)

    return {
        "expired_events": expired_events,
        "freed_bytes": freed_bytes,
        "remaining_bytes": max(0, total_bytes - freed_bytes),
    }


def main():
    parser = argparse.ArgumentParser(description="Ingest, verify, and export versioned observation events.")
    parser.add_argument("--source-dir", type=Path, required=True, help="Directory containing station/mirror *.JSON + media")
    parser.add_argument("--store-dir", type=Path, default=Path("archive"))
    args = parser.parse_args()

    store = HostEventStore(args.store_dir)
    ingested = store.ingest_directory(args.source_dir)
    exported = store.export_verified()
    print(json.dumps({"ingested": ingested, "exported": exported}, indent=2))


if __name__ == "__main__":
    main()
