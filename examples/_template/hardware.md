# Hardware Configuration

## Bill of Materials

| Item | Model / SKU | Revision / Notes |
| --- | --- | --- |
| Logger carrier | `nrf54-lr2021` | `rev-1.0` |
| Firmware profile | `standard` or `vision` | Note 3.3 V vs 5 V Grove rail requirement |
| External sensor(s) | `<model>` | Port (`J4` / `J5`), I²C address |
| Antennas | 2.4 GHz IPEX1 (`ANT1`) + 2.4 GHz MHF4 (XIAO BLE) | Confirm ports before power-on |
| Battery / Power | `803040` 1S protected LiPo (3.7 V, 1200 mAh) | Verified `J3` JST ZH 3-pin polarity |

## Wiring & Safety Checks

- [ ] Confirm `J4` is empty or isolated if running `J5` at 5 V.
- [ ] Confirm `ANT1` (left) and XIAO `MHF4` antennas are attached.
- [ ] Confirm microSD card is FAT32-formatted and mounted.
