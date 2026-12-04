#!/usr/bin/env python3
"""Source-contract regression for SDK-bounded request headers."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "src/AsyncHttpsServer.h"
CORE = ROOT / "src/AsyncHttpsServer.cpp"
EXAMPLES = ROOT / "examples"

header = HEADER.read_text(encoding="utf-8-sig")
core = CORE.read_text(encoding="utf-8-sig")
assert re.search(r"size_t\s+maxHeaderBytes\s*=\s*1024\s*;", header), "ServerConfig default must be 1024 bytes"
assert "config.maxHeaderBytes > CONFIG_HTTPD_MAX_REQ_HDR_LEN" in core, "configure() must retain SDK maximum validation"
assert "config.maxHeaderBytes == 0" in core, "zero header limit must remain invalid"
assert "ssl.httpd.max_req_hdr_len = config.maxHeaderBytes" in core, "configured value must reach ESP-IDF HTTPD"
assert "HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE" not in core, "ESP-IDF HTTPD owns the 431 response path"
examples = sorted(EXAMPLES.rglob("*.ino"))
assert examples, "expected public Core examples"
for sample in examples:
    source = sample.read_text(encoding="utf-8-sig")
    assert not re.search(r"config\.maxHeaderBytes\s*=", source), f"{sample.relative_to(ROOT)} must use the default header limit"
print("SDK-bounded header default/lower-limit contract: PASS")