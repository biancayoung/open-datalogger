# LR2021 / FLRC Sync Tools (`sdk/flrc-sync/`)

Host-side CLI tools for incremental LR2021/FLRC mirroring between a Station (Role A) and Collector (Role B).

## Prerequisites

- Node.js 20+
- Python 3.10+ with `pyserial` (and `bleak` for `wireless_ble_sync.mjs`)
- Both Station and Collector flashed with firmware sharing the same private `lr24.key`

## 1. Dual-USB Incremental Mirror & Byte Verification (`fast_sync.mjs`)

```bash
node sdk/flrc-sync/fast_sync.mjs <stationPort> <collectorPort> --rate-cap 1
```

Optional flags: `--station-serial <ID>`, `--collector-serial <ID>`, `--verify-files f1,f2`, `--protocol-dir <DIR>`.

## 2. Wireless Station BLE Role A + Collector USB Role B (`wireless_ble_sync.mjs`)

Runs **zero USB cables** on the Station: triggers Role A over unbonded BLE, runs FLRC Role B on the USB-connected Collector, and pulls newly mirrored manifests + media from Collector `A_MIRROR/DATA/` into `--out-dir`.

```bash
node sdk/flrc-sync/wireless_ble_sync.mjs <collectorPort> --out-dir ./synced-events --rate-cap 1
```

Optional flags: `--station-ble <MAC>`, `--collector-serial <ID>`, `--download-limit 6`.
