# Bench Verification Report — `nrf54-lr2021` (`rev-1.0`)

This report summarizes verified bench measurements for the Open Datalogger `nrf54-lr2021` (`rev-1.0` / V1.0a) carrier board running Zephyr firmware `0.12.x`.

## 1. Power Rail Stability (`J5` 5 V Boost Rail)

Measured with a Fluke 101+ digital multimeter across `J5` (`Grove_IIC_Power` set to `VDD_5V`, `PR1 = 0`) with a Grove Vision AI V2 attached:

| Operating State | Measured `J5` Rail Voltage | Voltage Droop | Result |
| --- | ---: | ---: | --- |
| Idle (Grove Vision AI V2 powered, SD mounted) | **5.078 V** | — | Pass |
| Active unbonded BLE + LR2021 FLRC TX burst | **5.078 V** | **0.000 V** | Pass |

## 2. Wireless BLE + LR2021 / FLRC Sync Verification

Two `nrf54-lr2021` rev-1.0 boards (Station = Role A, Collector = Role B) sharing a private `lr24.key`, equipped with 2.4 GHz IPEX1 antennas on carrier `ANT1` and 2.4 GHz MHF4 antennas on XIAO BLE:

| Verification Check | Measured Value | Result |
| --- | --- | --- |
| Restrictive LoRa discovery threshold gate | Denied transfer, 0 SD bytes sent | Pass |
| Station BLE RSSI (unbonded, zero USB on Station) | **-45 dBm** | Pass |
| LR2021 LoRa discovery & FLRC sync RSSI (bench) | **-49 to -56 dBm** | Pass |
| LR2021 FLRC sync RSSI (outdoor / balcony) | **-66 dBm** (25 files, 114,549 B in 2.14 s) | Pass |
| FLRC rate cap with Grove 5 V active | `rateCap = 1` (coded), **0 radio errors** | Pass |
| Incremental unchanged-file mirror pass | **0 bytes retransmitted** (100% reused) | Pass |
| Independent USB readback & CRC32 comparison | **100% byte-for-byte & CRC32 match** | Pass |
| Post-sync logging & peripheral state restoration | Restored cleanly | Pass |

## 3. Storage & Peripheral Bring-Up

| Subsystem | Result | Notes |
| --- | --- | --- |
| microSD (`SPI24`, 32 GB FAT32) | Pass | Mounts reliably, `FS_MOUNT_FLAG_NO_FORMAT` verified, paginated OLP listing verified across 300+ files |
| `J5` Grove I²C (`0x62`, 400 kHz) | Pass | Verified with Grove Vision AI V2 (SSCMA identity, live inference frames, JPEG capture & SD save) |
| `J4` Grove I²C (3.3 V profile) | Pass | Verified with SHT4x temperature/humidity sensor |
| `OLP_SET_TIME` UTC clock sync | Pass | Verified `clock_sync_quality = synced_high` |
| Persistent `boot_id` across resets | Pass | Increments monotonically; `.TMP` outbox files quarantined on boot |

## 4. Known Unverified Items (Open Engineering Scope)

- Maximum sustained FLRC throughput benchmark (target `>= 1.5 Mbps`).
- Long-range / obstructed RF path characterization.
- Multi-hour battery + solar soak and CN3165 / XIAO nPM1300 charger coexistence under all source transitions.
- Sudden power-loss / brownout resilience during active FAT32 writes.
