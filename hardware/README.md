# Open Datalogger Hardware

Open Datalogger is a modular, multi-SKU open-source hardware platform for field environmental, bioacoustic, and ecological sensing.

## Supported Hardware SKUs

| SKU | MCU / Radio | Revision | Status | Documentation |
| --- | --- | --- | --- | --- |
| `nrf54-lr2021` | XIAO nRF54LM20A + Wio-LR2021 (2.4 GHz LoRa/FLRC + Sub-GHz) | `rev-1.0` (V1.0a) | Bench-verified | [rev-1.0 README](skus/nrf54-lr2021/rev-1.0/README.md) |
| `_sku-template` | Template for new carrier/MCU SKUs | — | Template | [SKU Template](skus/_sku-template/README.md) |

## Common Hardware Reference

Shared electrical, RF, and power design guides that apply across Open Datalogger carrier revisions:

- [J5 Grove Pinout & Power Isolation](common/j5-grove-pinout.md)
- [Antenna Port Guide (`ANT1`, `ANT2`, and XIAO `MHF4`)](common/antenna-guide.md)
- [Battery & Power Specification (803040 LiPo & `J3`)](common/power-battery-803040.md)

## Adding a New SKU

Copy [`skus/_sku-template/`](skus/_sku-template/README.md) into `hardware/skus/<sku-id>/<rev>/` and include:

1. Schematic PDF and editable CAD sources (KiCad project/schematics, excluding `.kicad_prl`, `.lck`, and backup directories).
2. Assembly, pinout, and power-rail verification notes.
3. Bench verification report (rail stability, radio RSSI, and storage/transfer verification).
4. Enclosure mechanical envelope notes or CAD models.
