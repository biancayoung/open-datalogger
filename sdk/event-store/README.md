# Atomic Observation Event Store (`sdk/event-store/`)

Pure-Python (standard library only) implementation of:

- Deterministic `event_id` generation (`<DEVICE>-BOOT<NN>-<SEQ>`)
- Canonical JSON serialization and IEEE CRC32 manifest signing/verification (`schema_version = "1.0.0"`)
- Atomic outbox publishing (artifacts written + fsynced before manifest rename)
- Idempotent `HostEventStore` ingestion with artifact size/CRC32 validation and append-only JSONL journal
- CSV (`exports/events.csv`) and JSON (`exports/events.json`) export of verified events only
- Post-reboot `.tmp` cleanup (`recover_outbox`) and safe tombstone-audited station media retention (`apply_station_retention`)

## CLI Usage

```bash
python sdk/event-store/event_store.py --source-dir ./synced-events --store-dir ./archive
```
