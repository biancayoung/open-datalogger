## Summary
Describe the changes in this pull request and link any related issues.

## Checklist
- [ ] Uses **example** (never "demo") in any new repo/folder/doc naming
- [ ] Contains zero `.env`, `lr24.key`, `.local/`, `build-*/`, `.hex`/`.elf`/`.bin`, raw audio, or personal paths
- [ ] Contains zero hardcoded COM ports
- [ ] Updated `docs/compatibility.md` if hardware, firmware, or schema compatibility changed
- [ ] Offline unit tests pass (`node tests/protocol.test.mjs` and `python -m unittest discover -s tests -p "test_*.py" -v`)
- [ ] Repository audit passes (`python tests/audit_repo.py`)
