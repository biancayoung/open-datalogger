# Security Policy

## Scope & Threat Model

Open Datalogger is deployed in field wildlife and environmental research settings. Maintainers and deployers should understand the following security boundaries:

### 1. Radio Group Key (`lr24.key`) — `nrf54-lr2021` SKU
- The `zephyr-nrf54` firmware uses a shared **16-byte** AES-128-CCM group key (`open_logger/.local/lr24.key`) for LR2021/FLRC discovery and file mirroring.
- **Never commit** `.local/`, `*.key`, `.env`, or compiled `.hex`/`.bin`/`.elf` firmware images — compiled binaries embed the local group key.
- Generate a fresh `lr24.key` per deployment group and distribute it only through private, out-of-band channels.
- RSSI thresholds are a proximity/link-quality filter, **not** cryptographic authentication.

### 2. Unbonded BLE Control Scope
- By default, `zephyr-nrf54` permits unbonded BLE OLP connections so field operators can trigger Role A/B sync on sealed enclosures without pressing an internal hardware button.
- Treat unbonded BLE as physically-proximal field control; do not deploy unbonded BLE in adversarial environments where unauthorized nearby devices could connect.

### 3. Sensitive Location Data
- When publishing ecological observation manifests or device metadata (`sdk/schemas/v1/`), mask or omit precise GPS coordinates (`privacy_masked: true`) for endangered or poaching-sensitive species.

## Reporting a Vulnerability

Please **do not** open a public GitHub issue for security vulnerabilities. Instead:

1. Use **GitHub Security Advisories** ("Report a vulnerability" under the repository's **Security** tab) to submit a private report.
2. Include affected SKU/firmware/SDK versions, reproduction steps, and potential impact.

Maintainers will acknowledge reports and coordinate a fix before public disclosure.
