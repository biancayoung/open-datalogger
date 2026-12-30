# Open Datalogger Examples

Application examples built on top of the Open Datalogger hardware SKUs, firmware targets, and SDK.

> **Repository Naming Convention:** All application projects use the term **example** (not "demo") and follow a standardized documentation layout so hardware wiring, dataset/model provenance, and reproducible field results are easy to audit.

## Available Examples

Domain-specific examples (such as acoustic monitoring, wildlife camera-trap, and environmental / habitat sensing pipelines) are developed and published in dedicated companion repositories or contributed under `examples/<example-name>/` using the template below.

| Directory | Purpose |
| --- | --- |
| [`_template/`](_template/README.md) | Standard 4-file blueprint (`README.md`, `hardware.md`, `dataset.md`, `results.md`) for new Open Datalogger examples |

## Submitting an Example

1. Copy [`examples/_template/`](_template/README.md) to `examples/<your-example>/`.
2. Fill out `README.md`, `hardware.md`, `dataset.md`, and `results.md`.
3. Never commit raw audio/video archives, secrets, `lr24.key`, compiled `.hex`/`.bin`/`.elf` firmware binaries, or machine-specific COM ports.
4. Open a Pull Request or use the [Example Submission issue template](../.github/ISSUE_TEMPLATE/example_submission.md).
