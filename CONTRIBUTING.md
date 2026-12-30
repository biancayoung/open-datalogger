# Contributing to Open Datalogger

Thank you for contributing to the Open Datalogger hardware, firmware, and SDK platform!

## Repository Conventions

1. **Terminology:** Use **example** (never "demo") in repository, directory, and documentation names.
2. **License:** All contributions are licensed under the [Apache License 2.0](LICENSE).
3. **No Secrets or Binaries:** Never commit `.env`, `*.key` (`lr24.key`), `.local/`, `build-*/`, compiled `.hex`/`.elf`/`.bin`/`.uf2` firmware images, raw media datasets, or personal absolute paths.
4. **No Hardcoded Serial Ports:** Always accept serial ports as CLI arguments or environment variables; never hardcode machine-specific ports.

## Adding a Hardware SKU

1. Copy [`hardware/skus/_sku-template/`](hardware/skus/_sku-template/README.md) to `hardware/skus/<sku-id>/rev-<major>.<minor>/`.
2. Include exported schematic PDF, editable CAD files (excluding `.kicad_prl`, `.lck`, and backup folders), assembly README, and a bench verification report.
3. Update [`hardware/README.md`](hardware/README.md) and [`docs/compatibility.md`](docs/compatibility.md).

## Adding an Example

1. Copy [`examples/_template/`](examples/_template/README.md) to `examples/<example-slug>/`.
2. Complete `README.md`, `hardware.md`, `dataset.md`, and `results.md`.

## Running Tests Locally

```bash
# JavaScript OLP protocol unit tests
node tests/protocol.test.mjs

# Python OLP, event-store, and schema unit tests
python -m unittest discover -s tests -p "test_*.py" -v
```

All tests run completely offline without live hardware or COM ports.
