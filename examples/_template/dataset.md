# Dataset & Model Provenance

*If this example does not use a machine learning model, state `Not applicable` and document calibration references instead.*

## Datasets

| Source | License | Clip / Sample Count | Usage (Train / Val / Test) | Notes |
| --- | --- | ---: | --- | --- |
| `<dataset-name>` | `<CC-BY-4.0 / CC0 / ...>` | `0` | `Train` | Include attribution URL; never commit large raw media to git |

## Model & Preprocessing

- **Model version:** `<version>`
- **Target processor:** `<e.g., Grove Vision AI V2 / Ethos-U55 or host CPU>`
- **Preprocessing version:** `<e.g., hpf-1khz-q8>`
- **Quantization / compiler:** `<e.g., INT8 TFLite / Vela>`
- **Schema compatibility:** Confirm `species_predictions` and `model_version` fields match [`sdk/schemas/v1/event-manifest.schema.json`](../../sdk/schemas/v1/event-manifest.schema.json).
