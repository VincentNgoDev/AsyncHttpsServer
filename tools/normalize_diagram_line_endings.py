#!/usr/bin/env python3
"""Normalize checked-in Doxygen diagrams to the repository's LF text policy."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
diagrams = root / "docs" / "diagrams"
changed = 0
for path in sorted(diagrams.rglob("*.svg")):
    original = path.read_bytes()
    text = original.decode("utf-8-sig")
    normalized = text.replace("\r\n", "\n").replace("\r", "\n").encode("utf-8")
    if normalized != original:
        path.write_bytes(normalized)
        changed += 1
print(f"Doxygen diagram line endings: PASS ({changed} file(s) normalized)")