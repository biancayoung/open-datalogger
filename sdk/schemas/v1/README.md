# Open Datalogger Schemas (`v1`)

JSON Schema Draft 2020-12 definitions for Open Datalogger observation events and device metadata:

- [`event-manifest.schema.json`](event-manifest.schema.json) — Schema for `schema_version = "1.0.0"` observation manifests written by firmware and verified by [`sdk/event-store/event_store.py`](../../event-store/event_store.py).
- [`device-metadata.schema.json`](device-metadata.schema.json) — Schema for node hardware SKU, firmware profile, antenna configuration, power setup, and deployment site metadata.

## Interspecies `observation.schema.json` Compatibility

`event-manifest.schema.json` is designed to map cleanly into `Seeed-Solution/Open-Datalogger-For-Interspecies` (`observation.schema.json`):

| Open Datalogger Manifest Field | Interspecies Observation Mapping |
| --- | --- |
| `event_id` | Globally unique observation identifier (`<DEVICE>-BOOT<NN>-<SEQ>`) |
| `utc_start` / `utc_end` + `clock_sync_quality` | Observation timestamp + time-confidence provenance |
| `device_id` + `site_id` + `firmware_version` | Sensor node & deployment provenance |
| `audio_filename` / `image_filename` + `*_crc32` | Content-addressed media attachments |
| `species_predictions[]` | Taxonomic / behavioral classification candidates |
| `interspecies_observation` | Optional embedded block (`modality`, `taxon`, `location`, `license`) |
