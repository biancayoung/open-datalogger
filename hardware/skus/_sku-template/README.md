# SKU Template (`<sku-id>`)

Use this template when contributing a new Open Datalogger hardware SKU (e.g., a new MCU, radio, or sensor carrier board).

## Required Directory Layout

```text
hardware/skus/<sku-id>/rev-<major>.<minor>/
├── README.md          # Overview, pinout summary, assembly & bring-up checklist
├── bench-report.md    # Power rail stability, RF RSSI, storage, and transfer verification
├── <Schematic>.pdf    # Exported schematic PDF
├── kicad/             # Editable KiCad project & schematics (no .kicad_prl/.lck/backups)
└── enclosure/
    └── README.md      # Mechanical envelope notes and CAD files (STEP/STL)
```

## Required Documentation Sections

1. **Block & Subsystem Summary:** MCU, radio(s), storage bus, expansion headers, power path, and host transport.
2. **Pinout & Power Warnings:** Explicitly call out shared power rails, voltage-level restrictions, and antenna port mappings.
3. **Firmware Compatibility:** Link to the matching firmware target in `firmware/` and update `docs/compatibility.md`.
4. **Bench Verification:** Record measured rail voltages under load, RF RSSI, and byte-level data integrity results (never hardcode machine-specific serial ports or private radio keys).
