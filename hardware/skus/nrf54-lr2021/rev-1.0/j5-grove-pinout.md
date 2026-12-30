# J5 Grove Pinout & Power Isolation Guide

This guide documents the Grove expansion ports (`J4` and `J5`) on the Open Datalogger carrier board, including level-shifter control, I²C addressing, and 5 V power-rail isolation requirements.

## Port Summary

| Port | Function | XIAO Pins / nRF54 GPIO | Level Shifter / Power Control | Notes |
| --- | --- | --- | --- | --- |
| `J4` | Primary I²C Grove (e.g., SHT4x env sensor) | `D4` (`P1.3` SDA0), `D5` (`P1.7` SCL0) | `Grove_IIC_Power` (`U16`) | Pull-ups tied to `Grove_IIC_Power` |
| `J5` | Secondary I²C Grove (e.g., Grove Vision AI V2) | `D13` (`P3.2` SDA), `D14` (`P3.3` SCL) via `U11` ch 3–4 | `D19` (`P0.0` `Grove_OE`), `D21` (`P0.2` `Grove_Power_Control`) | I²C `0x62` @ 400 kHz for SSCMA / Vision AI V2 |

## J5 Connector Pinout (Standard 4-Pin Grove)

| Pin | Signal | Direction / Level | Notes |
| --- | --- | --- | --- |
| 1 | `SCL` | Open-drain (3.3 V or 5 V via `U11`) | Connects `J5.1` – `U11.11` – `R66.1` (note: rev-1.0a schematic leaves the net label unnamed on sheet 07) |
| 2 | `SDA` | Open-drain (3.3 V or 5 V via `U11`) | Connects through `U11` channel 4 to `D13` (`P3.2`) |
| 3 | `VCC` | `Grove_IIC_Power` (3.3 V or 5.0 V) | Selected by `D21` (`P0.2` `PR1`): `1` = `Device_3V3` (3.3 V), `0` = `VDD_5V` (~5.078 V measured) |
| 4 | `GND` | Ground | Common carrier ground |

## Power-Up Sequence

Firmware enforces the following rail sequence before initializing Grove peripherals:

1. Assert `D12` (`P3.1` `Power_5V_EN`) → enables `MP3421GG` 5 V boost converter. Wait 10 ms.
2. Assert `D20` (`P0.1` `Device_PWR_EN`) → enables `Device_3V3` rail.
3. Configure `D21` (`P0.2` `Grove_Power_Control`) for target voltage (`1` for 3.3 V, `0` for 5 V). Wait 100 ms.
4. Assert `D19` (`P0.0` `Grove_OE`) → enables `U11` I²C level translator.

## Critical 5 V Isolation Warning

> **Important:** `J4` and `J5` share the `Grove_IIC_Power` rail. Do **not** switch `Grove_Power_Control` to 5 V (`PR1 = 0`) if a 3.3 V-only sensor or unisolated pull-up path is connected to `J4`.
>
> - Use the `standard` firmware profile (3.3 V Grove rail) when `J4` hosts a 3.3 V sensor such as SHT4x.
> - Use the `vision` firmware profile (5 V Grove rail for Grove Vision AI V2 on `J5`) only on a carrier board where `J4` is empty or electrically isolated from the 5 V rail.

## UART Expansion Note

`UART0` (`D6`/`D7`, `P1.8`/`P1.9`) routes through `TXB0302` (`D25`/`P3.9` `Uart_Grove_EN`) to test pads `TP30`/`TP31` (marked DNP on rev-1.0a). No soldered Grove UART header is populated by default on rev-1.0a.
