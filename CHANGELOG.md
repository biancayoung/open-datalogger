# Changelog

All notable changes to `Seeed-Solution/open-datalogger` are documented in this file.

## [0.1.0] - 2026-12-30

### Added
- **Multi-SKU Hardware Architecture (`hardware/`):**
  - Cross-SKU hardware conventions (`hardware/common/README.md`).
  - `nrf54-lr2021` `rev-1.0` (V1.0a) KiCad schematics, 8-page PDF, module-level BOM (`bom.md`), SKU guides (`j5-grove-pinout.md`, `antenna-guide.md`, `power-battery-803040.md`), assembly README, enclosure envelope notes, and verified bench report (5.078 V `J5` rail stability with 0 V droop under active BLE + FLRC TX; `-45 dBm` unbonded BLE and `-49` to `-56 dBm` FLRC RSSI).
  - `_sku-template/` for contributing additional hardware SKUs.
- **Zephyr Firmware (`firmware/zephyr-nrf54/`):**
  - Clean `open_logger` Zephyr application sources for `xiao_nrf54lm20a/nrf54lm20a/cpuapp` (`standard` and `vision` profiles).
  - Parameterized PowerShell build/environment helpers (`build-firmware.ps1`, `zephyr-env.ps1`) and architecture/protocol/rebuild/hardware docs.
- **Host SDK (`sdk/`):**
  - Wire-compatible OLP v1 libraries in JavaScript (`olp.js`, `client.js`) and Python (`olp.py`).
  - JSON Schema Draft 2020-12 definitions (`sdk/schemas/v1/event-manifest.schema.json`, `device-metadata.schema.json`) aligned with `Seeed-Solution/Open-Datalogger-For-Interspecies`.
  - Web Bluetooth field companion (`sdk/web-ble-app/en.html` and `index.html`).
  - Modular LR2021/FLRC sync CLIs (`sdk/flrc-sync/fast_sync.mjs`, `wireless_ble_sync.mjs`) with zero hardcoded COM ports.
  - Pure-Python atomic observation event store (`sdk/event-store/event_store.py`).
- **Examples, Testing & Governance:**
  - Standardized `examples/_template/` (`README.md`, `hardware.md`, `dataset.md`, `results.md`).
  - Offline unit tests (`tests/`) and GitHub Actions CI workflow (`.github/workflows/ci.yml`).
  - Bilingual root README (`README.md`, `README.zh-CN.md`), `docs/compatibility.md`, `LICENSE` (Apache-2.0), `CONTRIBUTING.md`, `CITATION.cff`, and `ROADMAP.md`.
