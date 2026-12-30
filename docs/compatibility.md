# Compatibility Matrix

This matrix tracks verified compatibility across Open Datalogger hardware SKUs, firmware targets, OLP wire protocol versions, SDK tools, and JSON schemas.

## Hardware SKU ↔ Firmware ↔ SDK

| Hardware SKU | Revision | Firmware Target | Firmware Version | OLP Protocol | Event Manifest Schema | Status |
| --- | --- | --- | --- | --- | --- | --- |
| [`nrf54-lr2021`](../hardware/skus/nrf54-lr2021/rev-1.0/README.md) | `rev-1.0` (V1.0a) | [`firmware/zephyr-nrf54`](../firmware/zephyr-nrf54/docs/rebuild.md) | `0.12.x` (`standard` & `vision`) | `OLP v1` (`0x4F 0x4C`, ver `1`) | [`v1.0.0`](../sdk/schemas/v1/event-manifest.schema.json) | Bench-verified |

## `nrf54-lr2021` Firmware Profile ↔ Grove Power Rail

| Firmware Profile | `J4` / `J5` Rail Voltage | Supported Peripherals | Safety Constraint |
| --- | --- | --- | --- |
| `standard` | `3.3 V` (`PR1 = 1`) | SHT4x on `J4`, onboard IMU/mic, microSD, LR2021 | Default safe profile for 3.3 V Grove sensors |
| `vision` (`vision.conf`) | `5.0 V` (`PR1 = 0`, measured `5.078 V`) | Grove Vision AI V2 (`0x62`) on `J5`, microSD, LR2021 | **`J4` must be empty or electrically isolated** (shared `Grove_IIC_Power` rail) |

## SDK & Host Runtime Requirements

| Component | Runtime | Dependencies | Notes |
| --- | --- | --- | --- |
| `sdk/protocol/olp.js`, `client.js` | Node.js `>= 20` or modern browser | Zero external npm dependencies | Wire-compatible with `firmware/zephyr-nrf54` |
| `sdk/protocol/olp.py` | Python `>= 3.10` | Python standard library only | Wire-compatible with `olp.js` |
| `sdk/event-store/event_store.py` | Python `>= 3.10` | Python standard library only | Produces `schema_version = "1.0.0"` manifests |
| `sdk/web-ble-app/` | Chrome / Edge (Web Bluetooth) | Served over `localhost` or HTTPS | Unbonded BLE recommended for sealed enclosures |
| `sdk/flrc-sync/fast_sync.mjs` | Node.js `>= 20` + Python `>= 3.10` | `pyserial` | Dual-USB incremental sync + CRC32 byte verification |
| `sdk/flrc-sync/wireless_ble_sync.mjs` | Node.js `>= 20` + Python `>= 3.10` | `pyserial`, `bleak` | Zero-USB Station BLE Role A + Collector USB Role B |

## Interspecies Ecosystem Compatibility

Event manifests emitted under [`sdk/schemas/v1/event-manifest.schema.json`](../sdk/schemas/v1/event-manifest.schema.json) preserve deterministic IDs, UTC clock quality provenance, CRC32 media hashes, and an optional `interspecies_observation` block for direct mapping to `Seeed-Solution/Open-Datalogger-For-Interspecies` (`observation.schema.json`).
