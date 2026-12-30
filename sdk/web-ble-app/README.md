# Web BLE Field Companion (`sdk/web-ble-app/`)

Browser-based Web Bluetooth companion app for Open Datalogger nodes.

- [`en.html`](en.html) — English unbonded BLE field companion (connect, Role A/B FLRC sync, live battery/Grove/SD status).
- [`index.html`](index.html) — Full bilingual/Chinese PWA field companion (`app.js`, `manifest.webmanifest`, `sw.js`).

## Local Usage

Serve the `sdk/` directory over `localhost` (Web Bluetooth requires `https://` or `http://localhost`):

```bash
python -m http.server 8080 --directory sdk
```

Then open in Chrome or Edge:

- English companion: `http://localhost:8080/web-ble-app/en.html`
- Full PWA companion: `http://localhost:8080/web-ble-app/index.html`

> **Tip:** Do **not** pair/bond the logger in OS Bluetooth settings before connecting via Web Bluetooth. Unbonded BLE avoids needing to press the physical `sw0` button inside a sealed field enclosure.
