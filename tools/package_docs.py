#!/usr/bin/env python3
"""Create a portable ZIP of generated Doxygen HTML using POSIX entry paths."""
from __future__ import annotations

import argparse
from pathlib import Path, PurePosixPath
import sys
import zipfile


def package_docs(source: Path, destination: Path) -> int:
    source = source.resolve()
    destination = destination.resolve()
    if not source.is_dir() or not (source / "index.html").is_file():
        raise ValueError(f"Doxygen HTML root with index.html not found: {source}")
    files = sorted(path for path in source.rglob("*") if path.is_file())
    if not files:
        raise ValueError(f"No generated files found under: {source}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(destination, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for path in files:
            entry = path.relative_to(source).as_posix()
            posix = PurePosixPath(entry)
            if "\\" in entry or posix.is_absolute() or ".." in posix.parts:
                raise ValueError(f"Unsafe or non-portable ZIP entry: {entry!r}")
            archive.write(path, entry)
    with zipfile.ZipFile(destination) as archive:
        bad = archive.testzip()
        names = archive.namelist()
        if bad is not None:
            raise ValueError(f"Corrupt ZIP entry: {bad}")
        if "index.html" not in names:
            raise ValueError("ZIP does not contain index.html at its root")
        if any("\\" in name for name in names):
            raise ValueError("ZIP entry contains a Windows backslash")
        if (source / "search").exists() and not any(name.startswith("search/") for name in names):
            raise ValueError("Doxygen search assets exist but are absent from ZIP")
    return len(files)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("html_root", type=Path)
    parser.add_argument("zip_path", type=Path)
    args = parser.parse_args()
    try:
        count = package_docs(args.html_root, args.zip_path)
    except (OSError, ValueError, zipfile.BadZipFile) as exc:
        print(f"documentation ZIP failed: {exc}", file=sys.stderr)
        return 2
    print(f"documentation ZIP PASS: {count} files -> {args.zip_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
