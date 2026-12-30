# Bill of Materials (Module-Level) — `nrf54-lr2021` (`rev-1.0`)

Module-level hardware Bill of Materials for assembling a bench-verified Open Datalogger `nrf54-lr2021` (`rev-1.0` / V1.0a) node. For component-level SMT parts (resistors, capacitors, ICs, connectors), export the BOM directly from [`kicad/Open Datalogger.kicad_sch`](kicad/Open%20Datalogger.kicad_sch).

## Core Node Modules (Required)

| Qty | Item | Specification / Part | Notes / Reference |
| ---: | --- | --- | --- |
| 1 | Open Datalogger Carrier PCB | `nrf54-lr2021` `rev-1.0` (V1.0a) | Schematics in [`kicad/`](kicad/) & [`Open-Datalogger-V1.0a.pdf`](Open-Datalogger-V1.0a.pdf) |
| 1 | Main MCU Module | **Seeed Studio XIAO nRF54LM20A** | Mounted on `U10`; includes onboard `nPM1300` PMIC & `MHF4` BLE RF port ([Seeed Studio](https://www.seeedstudio.com/)) |
| 1 | Radio Transceiver Module | **Seeed Studio Wio-LR2021** | Mounted on `U13` (`SPI23`); 2.4 GHz LoRa/FLRC + Sub-GHz |
| 1 | 2.4 GHz LR2021 Antenna | 2.4 GHz whip/FPC antenna, **IPEX1 / U.FL** | Connect to **left carrier `ANT1`** (schematic `ANT3`). See [`antenna-guide.md`](antenna-guide.md) |
| 1 | 2.4 GHz BLE Antenna | 2.4 GHz FPC/chip antenna, **MHF4 / IPEX4** | Connect to **XIAO nRF54LM20A** onboard port. Do not force IPEX1 plugs |
| 1 | microSD Storage Card | 32 GB Class-10 / A1 microSD, **FAT32** | Inserted in `J6` (`SPI24`). Pre-format FAT32 (firmware disables auto-format) |
| 1 | Rechargeable 1S LiPo Battery | **803040** protected 1S LiPo (`3.7 V`, `1000–1200 mAh`, `>= 1 A` charge rating) | Integrated PCM/BMS required; custom verified **JST ZH 3-pin** harness for `J3`. See [`power-battery-803040.md`](power-battery-803040.md) |

## Optional Expansion Modules (Application-Dependent)

| Qty | Item | Port & Voltage Profile | Notes |
| ---: | --- | --- | --- |
| 1 | Grove Temperature & Humidity Sensor (SHT4x I²C) | `J4` (`3.3 V`, `standard` profile) | Do not substitute single-wire DHT11/DHT22 |
| 1 | **Grove Vision AI V2** (Himax HX6538 + Ethos-U55) | `J5` (`5.0 V`, `vision` profile, I²C `0x62` @ 400 kHz) | **`J4` must be empty or isolated** when running 5 V on `J5`. See [`j5-grove-pinout.md`](j5-grove-pinout.md) |
| 1 | Solar Panel (5.5 V nominal) | Carrier solar input → `U3` CN3165 | Bench-verify USB/solar/battery coexistence before unattended deployment |
| 1 | Weather-Resistant Enclosure | T2000-style housing (`47.311 × 41.587 × 20.999 mm` battery bay) | See [`enclosure/README.md`](enclosure/README.md) |

## Dual-Board Field Sync Kit

For wireless Station → Collector mirroring, assemble **2×** core nodes (one Station / Role A, one Collector / Role B) built with the same private 16-byte `lr24.key`.
