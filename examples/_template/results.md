# Bench & Field Results

## Verification Summary

| Metric | Measured Result | Conditions |
| --- | --- | --- |
| Power rail stability | `<e.g., 5.078 V, 0 V droop>` | `<idle vs active TX>` |
| BLE / FLRC RSSI | `<e.g., -45 dBm BLE / -56 dBm FLRC>` | `<distance / environment>` |
| Byte-for-byte CRC32 match | `<N / N files>` | `<rateCap>` |
| False trigger rate | `<events / hr>` | `<ambient duration>` |
| Event store ingest & export | `<N verified events>` | `sdk/event-store/event_store.py` |

## Known Limitations

- Document unverified operating regimes (e.g., multi-day solar soak, extreme temperature, obstructed RF range).
