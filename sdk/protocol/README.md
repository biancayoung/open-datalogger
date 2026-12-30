# OLP v1 Protocol Libraries (`sdk/protocol/`)

Wire-compatible JavaScript (ESM) and Python implementations of the **Open Logger Link Protocol (OLP v1)** used across USB serial (`115200 8N1`) and BLE GATT (`4f4c0001-0001-4f4c-0001-4f4c00000001`).

## Files

- `olp.js` — Binary frame encoder/decoder, CRC16/KERMIT, config, sample, telemetry, control, storage, diagnostic, and file transfer codecs.
- `client.js` — `OlpClient` request/response correlator with timeout handling, fragmented frame assembly, and chunked file download.
- `features.js` / `style.css` — Shared UI feature bindings and stylesheet for `sdk/web-ble-app/`.
- `olp.py` — Pure-Python (standard library) OLP v1 codec matching `olp.js` and `firmware/zephyr-nrf54/open_logger/src/olp.c`.

## Wire Specification

See [`firmware/zephyr-nrf54/docs/protocol.md`](../../firmware/zephyr-nrf54/docs/protocol.md) for the complete binary wire specification.
