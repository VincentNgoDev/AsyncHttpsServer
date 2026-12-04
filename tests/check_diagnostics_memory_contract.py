#!/usr/bin/env python3
"""Source-contract checks for the public Diagnostics example's memory probes."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "examples/Diagnostics/Diagnostics.ino").read_text(encoding="utf-8-sig")
diagnostics = (ROOT / "src/AsyncHttpsDiagnostics.h").read_text(encoding="utf-8-sig")
checks = {
    "TLS PSRAM allocator is installed before Wi-Fi starts": source.index("installMbedTlsPsramAllocator()") < source.index("WiFi.softAP("),
    "diagnostic allocation ring is fixed-size": "HeapFailureRecord heapFailureRecords[8]" in source,
    "allocation callback only records bounded data": "record.functionName[sizeof(record.functionName) - 1]" not in source and "while (index + 1 < sizeof(record.functionName)" in source,
    "diagnostics expose capability-specific heap snapshots": all(token in source for token in ("free_dma", "largest_dma", "free_psram", "largest_psram")),
    "library diagnostic event ring has bounded fixed storage": "Event events[64]" in diagnostics,
    "detailed lifecycle probes are diagnostics-gated": "#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)" in source and "logLifecycleHeap(" in source,
    "LittleFS mount does not format on failure": "LittleFS.begin(false)" in source,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)
