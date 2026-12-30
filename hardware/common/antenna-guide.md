# Antenna Port Guide (`ANT1`, `ANT2`, and XIAO `MHF4`)

Open Datalogger uses **three** distinct RF antenna connectors across the carrier board and XIAO module. Connecting an antenna to the wrong port severely degrades link range or prevents BLE/FLRC operation.

## Connector Map

| Physical Label / Location | Connector Type | Schematic Reference | RF Function | Frequency Band |
| --- | --- | --- | --- | --- |
| **Left carrier `ANT1`** | IPEX1 / U.FL | `ANT3` → `L2` → `U13` pin 13 (`2.4G_RF`) | **Wio-LR2021 2.4 GHz LoRa discovery & FLRC high-speed sync** | 2.4 GHz (2445 MHz) |
| **Right carrier `ANT2`** | IPEX1 / U.FL | `ANT2` → Sub-GHz RF path | Wio-LR2021 Sub-GHz LoRa (unused in 2.4 GHz FLRC profile) | Sub-GHz (868/915 MHz) |
| **XIAO nRF54LM20A onboard port** | **MHF4 / IPEX4** (miniature) | XIAO module BLE RF port | **BLE 5.x telemetry, Web BLE companion, wireless Role A trigger** | 2.4 GHz BLE |

## Critical Assembly Rules

1. **Always attach a 2.4 GHz IPEX1/U.FL antenna to left carrier `ANT1`** before starting LoRa discovery or FLRC synchronization. Never transmit on LR2021 without a matched load attached.
2. **Do not confuse `ANT1` (left) with `ANT2` (right).** On rev-1.0a silkscreen, left physical `ANT1` maps to schematic `ANT3` (2.4 GHz HF port). Right physical `ANT2` is Sub-GHz.
3. **Attach a 2.4 GHz MHF4 (IPEX4) antenna to the XIAO nRF54LM20A module** for reliable BLE connections inside an enclosure. IPEX1/U.FL plugs do **not** fit the XIAO MHF4 receptacle — do not force them.
4. **Keep battery leads and Grove harnesses routed away from all three RF connectors** and keep metal fasteners clear of the antenna radiating element.

## Verified Bench RSSI Reference (with Antennas Attached)

- **BLE (XIAO MHF4 2.4 GHz antenna):** `-45 dBm` unbonded connection (zero USB attached to station).
- **LR2021 LoRa discovery & FLRC sync (carrier `ANT1` 2.4 GHz antenna):** `-49` to `-56 dBm` at bench distance with `0` radio errors and `0` voltage droop on the 5 V Grove rail.
