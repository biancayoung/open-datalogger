# Open Datalogger

**Multi-SKU Open-Source Hardware, Firmware, and Host SDK for Field Wildlife, Ecological, and Environmental Data Collection**

[English](README.md) · [简体中文](README.zh-CN.md) · [Compatibility Matrix](docs/compatibility.md) · [Roadmap](ROADMAP.md) · [Contributing](CONTRIBUTING.md)

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![CI](https://github.com/biancayoung/open-datalogger/actions/workflows/ci.yml/badge.svg)](https://github.com/biancayoung/open-datalogger/actions/workflows/ci.yml)

Open Datalogger is an open-source, modular hardware and software platform for field data collection in wildlife, ecological, and environmental research.

Built to support multiple hardware SKUs, sensor modalities, and connectivity options—from acoustic and camera monitoring to environmental and habitat sensing—this repository houses the core board designs, firmware, communication protocols, and host SDKs that independent field examples and community projects build on.

Part of the [Seeed × Interspecies](https://github.com/Seeed-Solution/seeed-interspecies) open hardware ecosystem.

```mermaid
flowchart LR
    S["Sensors & Edge Modules<br/>(Grove I2C / Audio / Vision / Env)"] --> D["Open Datalogger SKU<br/>(Carrier PCB + MCU Firmware)"]
    D --> M["Local microSD Outbox<br/>(Atomic Manifests + Media)"]
    D --> W["Wireless / Wired Link<br/>(BLE / LR2021 FLRC / USB / Future)"]
    W --> H["Host SDK & Web BLE App<br/>(OLP v1 + Sync CLIs)"]
    H --> A["Verified Event Store<br/>(CRC32 CSV/JSON & Examples)"]
```

## Supported Hardware SKUs

| SKU | Revision | MCU & Connectivity | Firmware / Protocol | Status | Details |
| --- | --- | --- | --- | --- | --- |
| `nrf54-lr2021` | `rev-1.0` (V1.0a) | XIAO nRF54LM20A + Wio-LR2021 (2.4 GHz LoRa/FLRC + BLE 5.x) | Zephyr RTOS (`0.12.x`), OLP v1, unbonded Web BLE, CRC32 event store | Bench-verified | [Hardware](hardware/skus/nrf54-lr2021/rev-1.0/README.md) · [Bench Report](hardware/skus/nrf54-lr2021/rev-1.0/bench-report.md) |
| `_sku-template` | — | Template for future SKUs (e.g., ESP32, Linux, LoRaWAN, Wi-Fi, cellular) | — | Template | [SKU Template](hardware/skus/_sku-template/README.md) |

## Repository Layout

| Directory | Contents |
| --- | --- |
| [`hardware/`](hardware/README.md) | Cross-SKU hardware conventions (`common/`), `nrf54-lr2021` `rev-1.0` schematics + pinout/antenna/803040 battery guides + bench report, and `_sku-template/` |
| [`firmware/`](firmware/README.md) | `zephyr-nrf54/` clean Zephyr RTOS firmware (`standard` & `vision` profiles), parameterized build scripts, and protocol/hardware/rebuild documentation |
| [`sdk/`](sdk/README.md) | OLP v1 libraries (`JS` + `Python`), JSON Schemas (`v1`), Web BLE field companion (`en.html` & `index.html`), LR2021/FLRC sync CLIs (`fast_sync.mjs`, `wireless_ble_sync.mjs`), and atomic `HostEventStore` (`event_store.py`) |
| [`examples/`](examples/README.md) | Standardized 4-file `_template/` for domain application examples |
| [`tests/`](tests/) | Offline protocol, event-store, and schema unit tests (zero live COM ports required) |
| [`docs/compatibility.md`](docs/compatibility.md) | SKU ↔ firmware ↔ SDK ↔ schema compatibility matrix |

## Verified Reference SKU: `nrf54-lr2021` (`rev-1.0`)

- **MCU & BLE:** Seeed Studio XIAO nRF54LM20A (`xiao_nrf54lm20a/nrf54lm20a/cpuapp`), onboard `nPM1300` PMIC, `MHF4` 2.4 GHz BLE antenna port.
- **High-Speed Wireless Mirror:** Wio-LR2021 (`SPI23`) with 2.4 GHz LoRa discovery + FLRC incremental file sync on left carrier `ANT1`.
- **Storage & Expansion:** Dedicated microSD (`SPI24`, `FS_MOUNT_FLAG_NO_FORMAT`), `J4` 3.3 V Grove I²C, `J5` selectable 3.3 V / 5 V Grove I²C (`0x62` @ 400 kHz).
- **Bench Verification Highlights** ([full report](hardware/skus/nrf54-lr2021/rev-1.0/bench-report.md)):
  - `J5` 5 V boost rail measured at **5.078 V** idle and **5.078 V** (**0.000 V droop**) under active unbonded BLE + FLRC TX.
  - Unbonded wireless BLE Role A (`-45 dBm`, zero USB on Station) + LR2021/FLRC Role B (`-49` to `-56 dBm` bench / `-66 dBm` outdoor) with **0 radio errors** and **100% byte-for-byte CRC32 match**.

## Quick Start (`nrf54-lr2021` Reference SKU)

### 1. Run Offline SDK & Protocol Tests

```bash
node tests/protocol.test.mjs
python -m unittest discover -s tests -p "test_*.py" -v
```

### 2. Launch the Web BLE Field Companion

```bash
python -m http.server 8080 --directory sdk
# Open http://localhost:8080/web-ble-app/en.html in Chrome or Edge
```

### 3. Run Wireless BLE + FLRC Sync & Atomic Event Ingest

```bash
# Wireless Station (BLE Role A, zero USB) -> Collector (USB Role B)
node sdk/flrc-sync/wireless_ble_sync.mjs <COLLECTOR_PORT> --out-dir ./synced-events --rate-cap 1

# Verify manifest/artifact CRC32s and export CSV/JSON
python sdk/event-store/event_store.py --source-dir ./synced-events --store-dir ./archive
```

### 4. Build Zephyr Firmware (`nrf54-lr2021`)

```powershell
. .\firmware\zephyr-nrf54\tools\zephyr-env.ps1
.\firmware\zephyr-nrf54\tools\build-firmware.ps1 -Profile standard
```

> **Security Note:** Never commit `.env`, `lr24.key`, `.local/`, `build-*/`, or compiled `.hex`/`.bin`/`.elf` images — firmware binaries embed the private local radio group key.

## License & Citation

Licensed under the [Apache License 2.0](LICENSE). If you use Open Datalogger in research or field deployments, please cite [`CITATION.cff`](CITATION.cff).
