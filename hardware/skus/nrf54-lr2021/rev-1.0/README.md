# Open Datalogger SKU: `nrf54-lr2021` (`rev-1.0` / V1.0a)

Reference carrier board combining the **Seeed Studio XIAO nRF54LM20A** microcontroller with the **Wio-LR2021** dual-band (2.4 GHz + Sub-GHz) transceiver, microSD storage, dual Grove I²C expansion (`J4`/`J5`), and 1S LiPo/solar power path.

## Files in This Revision

- [`Open-Datalogger-V1.0a.pdf`](Open-Datalogger-V1.0a.pdf) — 8-page schematic PDF (block diagram, power block, power, XIAO, Wio-LR2021, peripherals).
- [`kicad/`](kicad/) — Editable KiCad project (`Open Datalogger.kicad_pro`, top-level schematic, and 7 hierarchical sheets).
- [`bom.md`](bom.md) — Module-level Bill of Materials for assembling a core node or dual-board sync kit.
- [`j5-grove-pinout.md`](j5-grove-pinout.md) — `J4`/`J5` Grove pinout, `U11` level shifter, and 5 V rail isolation warning.
- [`antenna-guide.md`](antenna-guide.md) — Carrier `ANT1`/`ANT2` (IPEX1) and XIAO `MHF4` BLE antenna port map.
- [`power-battery-803040.md`](power-battery-803040.md) — `J3` JST ZH 3-pin battery spec, CN3165 charger limits, and 803040 LiPo fit guide.
- [`bench-report.md`](bench-report.md) — Verified 5.078 V rail stability, BLE + FLRC RSSI, and byte-for-byte mirror verification results.
- [`enclosure/README.md`](enclosure/README.md) — Mechanical envelope and enclosure status.

## Key Hardware Specifications

| Subsystem | Implementation |
| --- | --- |
| Main MCU | Seeed Studio XIAO nRF54LM20A (`xiao_nrf54lm20a/nrf54lm20a/cpuapp`, BLE 5.x, onboard nPM1300 PMIC) |
| Long-Range / High-Speed Radio | Wio-LR2021 (`U13`) on dedicated `SPI23` (8 MHz); 2.4 GHz LoRa discovery + FLRC sync on left physical `ANT1` (`ANT3` in schematic) |
| Storage | microSD slot (`J6`) on dedicated `SPI24` (up to 8 MHz data clock), independent of LR2021 SPI |
| Expansion | `J4` primary 3.3 V Grove I²C (`D4`/`D5`), `J5` secondary Grove I²C (`D13`/`D14` via `U11` level shifter, selectable 3.3 V / 5 V) |
| Power | `J3` JST ZH 3-pin 1S LiPo (3.0–4.2 V), `U3` CN3165 ~0.99 A charger, `U8` MP3421GG 5 V boost |
| Host Interface | USB-C via SAMD11 USB-UART bridge (115200 8N1) + BLE 5.x OLP GATT service |

## Assembly & Bring-Up Checklist

1. **Antennas first:** Attach a 2.4 GHz IPEX1/U.FL antenna to **left `ANT1`** and a 2.4 GHz **MHF4** antenna to the XIAO nRF54LM20A module. See [Antenna Port Guide](antenna-guide.md).
2. **microSD card:** Insert a FAT32-formatted microSD card into `J6`. Firmware intentionally disables auto-formatting (`FS_MOUNT_FLAG_NO_FORMAT`) to protect field data.
3. **Grove voltage safety:** Confirm whether `J4` is populated before selecting a 5 V Grove profile (`vision.conf`). See [J5 Grove Pinout & Power Isolation](j5-grove-pinout.md).
4. **Battery polarity:** Confirm `J3` pinout with a multimeter before connecting any protected 1S LiPo pack. See [Battery & Power Specification](power-battery-803040.md).
5. **Firmware build & radio key:** Build `firmware/zephyr-nrf54/` so paired Station (Role A) and Collector (Role B) boards share the same private `.local/lr24.key`. Never commit `.local/lr24.key` or compiled `.hex`/`.bin`/`.elf` images.
