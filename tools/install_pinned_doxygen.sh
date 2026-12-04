#!/usr/bin/env bash
set -euo pipefail
DOXYGEN_VERSION=1.18.0
DOXYGEN_SHA256=14fa81bdc34171edb5f1f02b1d60e74802f0439b77fa44e592565d517d72df90
ARCHIVE="$RUNNER_TEMP/doxygen-${DOXYGEN_VERSION}.tar.gz"
DEST="$RUNNER_TEMP/doxygen-${DOXYGEN_VERSION}"
curl --fail --location --silent --show-error \
  "https://www.doxygen.nl/files/doxygen-${DOXYGEN_VERSION}.linux.bin.tar.gz" \
  --output "$ARCHIVE"
printf '%s  %s\n' "$DOXYGEN_SHA256" "$ARCHIVE" | sha256sum --check --status
mkdir -p "$DEST"
tar -xzf "$ARCHIVE" -C "$DEST" --strip-components=1
printf '%s\n' "$DEST/bin" >> "$GITHUB_PATH"
