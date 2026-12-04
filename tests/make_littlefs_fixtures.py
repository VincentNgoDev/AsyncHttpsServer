#!/usr/bin/env python3
"""Create deterministic LittleFS fixtures for the Core static-file examples."""
from pathlib import Path
import gzip

ROOT = Path(__file__).resolve().parents[1]
DATA_ROOTS = {
    ROOT / "examples/Diagnostics/data": "assets",
    ROOT / "examples/StaticFileServer/data": "assets",
}

for data, asset_directory in DATA_ROOTS.items():
    web_root = data / "www"
    asset_root = data / asset_directory
    web_root.mkdir(parents=True, exist_ok=True)
    asset_root.mkdir(parents=True, exist_ok=True)
    (web_root / "index.html").write_text(
        "<!doctype html><meta charset=utf-8><title>AsyncHttpsServer</title>"
        "<link rel=stylesheet href=/assets/example.css>"
        "<h1>Static file response</h1><p id=fixture>LittleFS example fixture.</p>"
        "<script src=/assets/example.js></script>\n",
        encoding="utf-8", newline="\n")
    (asset_root / "example.txt").write_text(
        "AsyncHttpsServer static asset fixture.\n", encoding="utf-8", newline="\n")
    css = b"body{font-family:sans-serif}\n"
    (asset_root / "example.css").write_bytes(css)
    with (asset_root / "example.css.gz").open("wb") as target:
        with gzip.GzipFile(filename="", mode="wb", fileobj=target, mtime=0) as stream:
            stream.write(css)
    (asset_root / "example.js").write_text(
        "document.documentElement.dataset.fixture = 'ready';\n",
        encoding="utf-8", newline="\n")
    (asset_root / "large.bin").write_bytes(bytes(range(256)) * 128)
    print(f"Fixtures created under {data}")
