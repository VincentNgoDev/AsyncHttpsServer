#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "$0")/.." && pwd)"
command -v doxygen >/dev/null || { echo "doxygen is required" >&2; exit 2; }
command -v dot >/dev/null || { echo "Graphviz dot is required" >&2; exit 2; }
cd "$ROOT"
doxygen --version
dot -V
doxygen Doxyfile
python3 tools/normalize_diagram_line_endings.py
python3 tools/fix_doxygen_index_anchors.py build/doxygen/html
python3 tools/validate_docs.py build/doxygen/html
