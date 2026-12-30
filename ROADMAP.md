# Open Datalogger Roadmap

## Platform & Multi-SKU Ecosystem

### Completed
- [x] Multi-SKU repository layout (`hardware/`, `firmware/`, `sdk/`, `examples/`, `tests/`)
- [x] Platform-wide SDK foundation: JS + Python OLP v1, `v1` JSON schemas aligned with Interspecies `observation.schema.json`, and atomic `HostEventStore`
- [x] Standardized `_sku-template/` and `examples/_template/` with offline CI and security/link audit gates

### Planned
- [ ] Link and publish independent domain examples (acoustic monitoring, camera-trap, and environmental / habitat sensing) in companion repositories and `examples/`
- [ ] Additional hardware SKUs contributed via `hardware/skus/_sku-template/` (e.g., ESP32, Linux, LoRaWAN, Wi-Fi, or cellular carriers)
- [ ] Per-device authentication and multi-transport SDK adapters as new SKUs are added

## `nrf54-lr2021` SKU Milestones

### Completed
- [x] `rev-1.0` (V1.0a) KiCad schematics, pinout/antenna/battery documentation, and bench verification report
- [x] `zephyr-nrf54` firmware (`0.12.x`) with OLP v1, microSD storage, unbonded BLE, and LR2021/FLRC incremental mirror
- [x] BLE Web Companion (`en.html` + `index.html`) and FLRC sync CLIs (`fast_sync.mjs`, `wireless_ble_sync.mjs`)

### Planned
- [ ] Full current-draw profiling across idle, sensing, Grove edge inference, SD flush, BLE, and FLRC TX states
- [ ] CN3165 + XIAO nPM1300 charger coexistence validation across USB, solar, and `803040` LiPo transitions
- [ ] Brownout / sudden power-loss stress testing on FAT32 outbox & manifest atomicity
- [ ] Publish printable/machinable enclosure CAD (`STEP`/`STL`) under `hardware/skus/nrf54-lr2021/rev-1.0/enclosure/`
- [ ] Maximum FLRC throughput benchmark (`>= 1.5 Mbps` target), obstructed outdoor range characterization, and live LR2021 event-alert packets
