"""Create a per-checkout AES-128 key for both LR2021 endpoints, never log it."""
import os
from pathlib import Path
import secrets
import sys

key_file, header = map(Path, sys.argv[1:])
key_file.parent.mkdir(parents=True, exist_ok=True)
if not key_file.exists():
    # Atomic publication for concurrent profile builds. Do not overwrite a key.
    temporary = key_file.with_suffix("." + secrets.token_hex(8) + ".tmp")
    with os.fdopen(os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as stream:
        stream.write(secrets.token_bytes(16))
    try:
        os.link(temporary, key_file)
    except FileExistsError:
        pass
    finally:
        temporary.unlink()
key = key_file.read_bytes()
if len(key) != 16:
    raise SystemExit("Invalid LR24 deployment key length")
content = "#define LR24_KEY_BYTES {" + ",".join(f"0x{b:02x}" for b in key) + "}\n"
if not header.exists() or header.read_text(encoding="ascii") != content:
    header.write_text(content, encoding="ascii")
