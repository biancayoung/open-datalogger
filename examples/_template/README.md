# Example Title (`<example-slug>`)

One-paragraph summary of the ecological, environmental, or sensing problem solved by this Open Datalogger example.

## Architecture Overview

```text
Sensor / Edge Module -> Open Datalogger Station (Role A)
                            | LR2021 / FLRC or BLE
                            v
                        Collector (Role B) -> sdk/event-store -> Verified CSV/JSON
```

## Documentation Index

- [`hardware.md`](hardware.md) — Exact SKU, revision, Grove/sensor wiring, antenna ports, and power setup
- [`dataset.md`](dataset.md) — Training/evaluation datasets, attribution, licenses, and model provenance (if applicable)
- [`results.md`](results.md) — Measured bench/field metrics, CRC verification logs, and known limitations

## Quick Start

1. Flash Station and Collector from `firmware/` using a shared private `lr24.key`.
2. Configure sensors according to [`hardware.md`](hardware.md).
3. Sync and verify events using `sdk/flrc-sync/` and `sdk/event-store/`.
