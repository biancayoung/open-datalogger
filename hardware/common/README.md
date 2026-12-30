# Common Cross-SKU Hardware Conventions

Guidelines that apply across all Open Datalogger hardware SKUs regardless of MCU, radio, or battery chemistry.

## 1. Grove & External Sensor Expansion
- Clearly document every expansion port's I²C/UART/GPIO voltage domain (`3.3 V` vs `5.0 V`) and pull-up rail in the SKU's `rev-x.y/README.md`.
- Whenever two expansion ports share a selectable power rail, explicitly warn against mixing `3.3 V`-only sensors with `5.0 V` peripherals.

## 2. RF & Antenna Safety
- Label every RF connector's frequency band and connector type (`IPEX1/U.FL`, `MHF4/IPEX4`, `SMA`, etc.) clearly in both silkscreen and documentation.
- Never key a radio transmitter without a matched antenna or 50 Ω load attached.
- Route battery harnesses and high-current switching lines away from RF feedlines and radiating elements.

## 3. Power & Weatherproof Enclosure Guidelines
- Never connect primary (non-rechargeable) cells to any carrier board equipped with an onboard charger.
- Require pack-level protection (PCM/BMS) unless the carrier board integrates dedicated battery protection.
- Document the usable internal mechanical envelope (`L × W × H`) and IP/weatherproofing targets inside each SKU's `enclosure/README.md`.
