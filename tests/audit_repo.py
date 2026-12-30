#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Repository security, binary, hardcoded-COM, personal-path, and Markdown link audit gate.
Runs offline in CI and before commits.
"""
import re
import sys
import urllib.parse
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

FORBIDDEN_EXTS = {
    ".key", ".pem", ".p12", ".pfx", ".jks", ".keystore", ".dpapi",
    ".hex", ".elf", ".bin", ".uf2", ".apk",
    ".wav", ".mp3", ".flac", ".ogg",
    ".kicad_prl", ".lck", ".pyc", ".pyo",
}
FORBIDDEN_NAMES = {".env", "lr24.key"}
FORBIDDEN_DIR_PREFIXES = (".local", "build-", "__pycache__")

TEXT_EXTS = {
    ".md", ".txt", ".py", ".js", ".mjs", ".cjs", ".ts", ".json", ".yml", ".yaml",
    ".ps1", ".sh", ".html", ".css", ".c", ".h", ".conf", ".overlay", ".cmake", ".cff",
}

FORBIDDEN_CONTENT_PATTERNS = [
    ("Hardcoded COM60/COM61", re.compile(r"\bCOM6[01]\b", re.IGNORECASE)),
    ("Personal Windows user path", re.compile(r"[A-Za-z]:\\Users\\bianc\b", re.IGNORECASE)),
    ("Personal build path", re.compile(r"C:\\openlogger-(?:build|tools)\b", re.IGNORECASE)),
    ("Personal D:\\zephyr path", re.compile(r"D:\\zephyr(?:project|-tools|-sdk)\b", re.IGNORECASE)),
]

LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)]+)\)")


def should_skip(path: Path) -> bool:
    return ".git" in path.parts


def audit() -> list[str]:
    errors: list[str] = []

    for p in sorted(REPO_ROOT.rglob("*")):
        if should_skip(p):
            continue
        rel = p.relative_to(REPO_ROOT)

        if p.is_dir():
            if any(p.name == pref or p.name.startswith(pref) for pref in FORBIDDEN_DIR_PREFIXES):
                errors.append(f"Forbidden directory present: {rel}")
            continue

        if p.name in FORBIDDEN_NAMES or p.name.startswith(".env."):
            errors.append(f"Forbidden secret/env file present: {rel}")
        if p.suffix.lower() in FORBIDDEN_EXTS:
            errors.append(f"Forbidden binary/key/media file present: {rel}")

        # Skip auditing this audit script itself for pattern literals
        if rel.as_posix() == "tests/audit_repo.py":
            continue

        if p.suffix.lower() in TEXT_EXTS or p.name in ("CMakeLists.txt", "Kconfig", "LICENSE"):
            try:
                text = p.read_text(encoding="utf-8")
            except UnicodeDecodeError:
                continue
            for label, pattern in FORBIDDEN_CONTENT_PATTERNS:
                for m in pattern.finditer(text):
                    line_no = text.count("\n", 0, m.start()) + 1
                    errors.append(f"{label} in {rel}:{line_no} -> {m.group(0)}")

            # Verify local relative markdown links in all first-party docs (skip upstream legacy Chinese handoff docs)
            if p.suffix.lower() == ".md" and not rel.as_posix().startswith("firmware/zephyr-nrf54/docs/"):
                for m in LINK_RE.finditer(text):
                    target = m.group(1).strip().strip("<>")
                    if not target or target.startswith(("#", "http://", "https://", "mailto:")):
                        continue
                    target_no_anchor = target.split("#", 1)[0]
                    if not target_no_anchor:
                        continue
                    decoded = urllib.parse.unquote(target_no_anchor)
                    resolved = (p.parent / decoded).resolve()
                    if not resolved.exists():
                        line_no = text.count("\n", 0, m.start()) + 1
                        errors.append(f"Broken relative markdown link in {rel}:{line_no} -> {target}")

    return errors


def main() -> int:
    errors = audit()
    if errors:
        print(f"AUDIT FAILED ({len(errors)} issue(s)):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1
    print("AUDIT PASSED: 0 forbidden files, 0 hardcoded COM60/COM61, 0 personal paths, 0 broken markdown links.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
