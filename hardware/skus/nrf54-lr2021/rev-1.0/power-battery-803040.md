# Battery & Power Specification (803040 LiPo & `J3`)

This document defines the electrical constraints, mechanical envelope, and recommended battery specification for Open Datalogger carrier boards (`rev-1.0`).

> **Scope Notice:** This is a hardware selection and bench-bring-up guide. Full multi-day solar/battery soak, charger coexistence validation, and brownout characterization remain active engineering tasks before unattended multi-week field deployment.

## Carrier Power Constraints

| Parameter | Specification | Notes |
| --- | --- | --- |
| Battery connector | `J3` — **JST ZH-3A-LT** (3-pin, 1.5 mm pitch) | Verify `BAT+`, `GND`, and NTC pin order against the rev-1.0a schematic with a multimeter before plugging in any pack. |
| Supported chemistry | **1S rechargeable LiPo / Li-ion only** (3.0–4.2 V) | **Never** connect primary (non-rechargeable) Li-SOCl₂ cells (e.g., ER14505/ER18505) or multi-cell (2S+) packs. |
| Onboard charger | `U3` CN3165 linear charger | Configured for **~0.99 A** charge current (`R9 = 1.2 kΩ`). No MPPT. |
| Pack protection | **Mandatory external PCM/BMS on the pack** | Must provide over-charge, over-discharge, over-current, and short-circuit protection. The carrier has no dedicated battery protection IC. |
| Voltage gauge | XIAO onboard `nPM1300` (I²C `0x6b`) via `Q4`/`R65` | Firmware polls every 5 s. Percentage curve requires calibration for the chosen cell. |
| Charge status GPIOs | `D26` (`P3.10` `CHRG_STA`), `D27` (`P3.11` `DONE`) | Open-drain active-low with 100 kΩ pull-ups. Note: `DONE` low also occurs when no battery is attached. |
| Peripheral 5 V rail | `U8` `MP3421GG` boost converter (`Power_5V_EN` = `D12`/`P3.1`) | Measured **5.078 V** idle and **5.078 V** (0 V droop) under active BLE + FLRC TX with Grove Vision AI V2 attached. |

## Enclosure Mechanical Envelope (T2000-Style Case)

Measured free battery-bay space with the Open Datalogger carrier PCB installed:

| Axis | Measured Free Space | Conservative Max Pack Size |
| --- | ---: | ---: |
| Length | `47.311 mm` | `<= 45 mm` |
| Width | `41.587 mm` | `<= 39 mm` |
| Height (thickness) | `20.999 mm` | `<= 19 mm` |

> **Do not order 18500 or 18650 cylindrical cells** (`~50 mm` / `~65 mm` length) — they physically do not fit the 47.311 mm bay length with the carrier PCB installed.

## Recommended Battery: 803040 Protected 1S LiPo Pouch

| Parameter | Target Value |
| --- | --- |
| Form factor | **803040** (`~8 × 30 × 40 mm` nominal cell) |
| Nominal voltage / max charge | `3.7 V` nominal / `4.2 V` max (1S) |
| Typical capacity | `1000–1200 mAh` |
| Protection circuit (PCM/BMS) | Built-in over-charge, over-discharge, over-current, short-circuit |
| Charge current rating | Must support `>= 1.0 A` continuous charge (to match CN3165 ~0.99 A) unless `R9` is changed |
| Charge temperature range | `0 °C` to `45 °C` (do not charge below freezing) |
| Termination | Custom verified **JST ZH 3-pin** harness (do not force-fit JST PH/XH/MX) |

Alternative candidates that fit the same envelope: `103040` (`~10 × 30 × 40 mm`, 1200 mAh) or protected `18350` cylindrical Li-ion (`~18.6 × 39 mm` bare; verify protected length + holder).

## Pre-Deployment Checklist

- [ ] Pack is 1S rechargeable LiPo/Li-ion (3.0–4.2 V) with integrated PCM/BMS.
- [ ] Pack dimensions (including PCM, tape, and wire bend radius) fit inside `45 × 39 × 19 mm` with zero lid pressure.
- [ ] `J3` polarity verified with a multimeter on the unplugged harness against the schematic.
- [ ] Cell datasheet permits `~0.99 A` charge current (or `R9` adjusted and documented).
- [ ] Bench-checked USB-only, battery-only, and solar+battery transitions for abnormal heating on `U3` (CN3165) and XIAO `nPM1300`.
- [ ] Battery leads routed away from `ANT1`/`ANT2`/XIAO `MHF4` RF areas and sharp fasteners.
