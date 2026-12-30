# Open Datalogger Hardware

Open Datalogger is a modular, multi-SKU open-source hardware platform for field wildlife, ecological, and environmental data collection.

## Supported Hardware SKUs

| SKU | MCU / Radio | Revision | Status | Documentation |
| --- | --- | --- | --- | --- |
| `nrf54-lr2021` | XIAO nRF54LM20A + Wio-LR2021 (2.4 GHz LoRa/FLRC + BLE 5.x) | `rev-1.0` (V1.0a) | Bench-verified | [rev-1.0 README](skus/nrf54-lr2021/rev-1.0/README.md) · [Bench Report](skus/nrf54-lr2021/rev-1.0/bench-report.md) |
| `_sku-template` | Template for new carrier/MCU SKUs | — | Template | [SKU Template](skus/_sku-template/README.md) |

## Cross-SKU Hardware Standards

- [Common Hardware Conventions](common/README.md) — Cross-SKU Grove voltage conventions, RF safety rules, and enclosure/power guidelines.

## Adding a New SKU

Copy [`skus/_sku-template/`](skus/_sku-template/README.md) into `hardware/skus/<sku-id>/<rev>/` and include:

1. Schematic PDF and editable CAD sources (KiCad project/schematics, excluding `.kicad_prl`, `.lck`, and backup directories).
2. Assembly, pinout, antenna, and power/battery documentation specific to that SKU.
3. Bench verification report (rail stability, radio RSSI, and storage/transfer verification).
4. Enclosure mechanical envelope notes or CAD models.
