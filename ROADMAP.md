# Open Datalogger Roadmap

## Phase 1 — Core Platform Foundation (Current)
- [x] Multi-SKU repository layout (`hardware/`, `firmware/`, `sdk/`, `examples/`, `tests/`)
- [x] `nrf54-lr2021` `rev-1.0` schematics, bench verification report, and common hardware guides
- [x] Zephyr firmware (`0.12.x`) with OLP v1, microSD storage, BLE, and LR2021/FLRC incremental mirror
- [x] Host SDK: JS + Python OLP v1, v1 JSON schemas, Web BLE companion (`en.html` + `index.html`), FLRC sync CLIs, atomic `HostEventStore`

## Phase 2 — Power, Field Soak & Enclosure Release
- [ ] Full current-draw profiling across idle, sensing, Grove inference, SD flush, BLE, and FLRC TX states
- [ ] CN3165 + XIAO nPM1300 charger coexistence validation across USB, solar, and 803040 LiPo transitions
- [ ] Brownout / sudden power-loss stress testing on FAT32 outbox & manifest atomicity
- [ ] Publish printable/machinable enclosure CAD (`STEP`/`STL`) under `hardware/skus/nrf54-lr2021/rev-1.0/enclosure/`

## Phase 3 — Ecosystem Examples & Multi-SKU Expansion
- [ ] Link and publish domain examples (bioacoustics, phenology, camera-trap) in companion repositories and `examples/`
- [ ] Maximum FLRC throughput benchmark (`>= 1.5 Mbps` target) and obstructed outdoor range characterization
- [ ] Live LR2021 event-alert packets and per-device radio authentication
- [ ] Additional hardware SKUs contributed via `hardware/skus/_sku-template/`
