# Open Datalogger Firmware

Multi-SKU firmware targets for Open Datalogger hardware platforms.

## Targets

| Target Directory | Supported Hardware SKU | RTOS / Toolchain | Status |
| --- | --- | --- | --- |
| [`zephyr-nrf54/`](zephyr-nrf54/docs/rebuild.md) | `nrf54-lr2021` (`rev-1.0`, XIAO nRF54LM20A + Wio-LR2021) | Zephyr RTOS (`west`, Zephyr SDK) | Bench-verified |

## Security Policy (All Firmware Targets)

- **Never commit** private radio/device keys (`*.key`, `*.pem`), `.env`, `.local/`, `build-*/`, or compiled `.hex`/`.bin`/`.elf`/`.uf2` firmware binaries.
- Compiled images may embed local deployment credentials or radio group keys and must always remain local or distributed through private release channels.

## `zephyr-nrf54` (`nrf54-lr2021`) Radio Key & Build Notes

- Paired `nrf54-lr2021` Station (Role A) and Collector (Role B) boards share a private **16-byte** AES-128-CCM LR2021/FLRC group key stored locally in `zephyr-nrf54/open_logger/.local/lr24.key` (gitignored) or supplied via `OPEN_LOGGER_LR24_KEY`.
- Both boards must be built with the same `lr24.key` to discover and synchronize over LR2021/FLRC.

```powershell
# 1. Configure your local Zephyr environment (or pass -UseCurrentEnvironment if already active)
. .\firmware\zephyr-nrf54\tools\zephyr-env.ps1

# 2. Build standard (3.3 V Grove) or vision (5 V J5 Grove) profile
.\firmware\zephyr-nrf54\tools\build-firmware.ps1 -Profile standard
.\firmware\zephyr-nrf54\tools\build-firmware.ps1 -Profile vision
```

See [`zephyr-nrf54/docs/rebuild.md`](zephyr-nrf54/docs/rebuild.md) for full toolchain setup, [`zephyr-nrf54/docs/protocol.md`](zephyr-nrf54/docs/protocol.md) for the OLP wire protocol, [`zephyr-nrf54/docs/integration.md`](zephyr-nrf54/docs/integration.md) for dual-board sync integration, and [`zephyr-nrf54/docs/hardware.md`](zephyr-nrf54/docs/hardware.md) for GPIO/bus mapping.
