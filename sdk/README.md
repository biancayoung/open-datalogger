# Open Datalogger SDK

Host-side protocol libraries, JSON schemas, Web Bluetooth companion app, LR2021/FLRC wireless synchronization tools, and atomic observation event store.

## Modules

| Module | Language | Purpose |
| --- | --- | --- |
| [`protocol/`](protocol/README.md) | JavaScript (ESM) + Python | Open Logger Link Protocol (OLP v1) binary framing, CRC16/KERMIT, telemetry/control/storage/file-transfer codecs |
| [`schemas/v1/`](schemas/v1/README.md) | JSON Schema (2020-12) | Versioned `event-manifest.schema.json` and `device-metadata.schema.json` (compatible with Interspecies `observation.schema.json`) |
| [`web-ble-app/`](web-ble-app/README.md) | HTML / JS / Web Bluetooth | Field companion app (`en.html` English + `index.html` Chinese) for unbonded BLE control and Role A/B FLRC sync |
| [`flrc-sync/`](flrc-sync/README.md) | Node.js + Python bridge | `fast_sync.mjs` (dual-USB incremental mirror + byte verify) and `wireless_ble_sync.mjs` (zero-USB Station BLE Role A + Collector FLRC Role B pickup) |
| [`event-store/`](event-store/README.md) | Python (stdlib only) | Atomic outbox publisher, idempotent CRC32 verifier/ingester, recovery, retention tombstones, and CSV/JSON exporter |
