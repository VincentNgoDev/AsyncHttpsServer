# v0.1.1 Release Qualification Record

This record is limited to the v0.1.1 Request Address API closeout. It does not replace or alter the historical v0.1.0 evidence.

## Verification matrix

| Area | Result | Evidence |
|---|---|---|
| Core host regressions | PASS | Host lifecycle, API precedence, output-buffer boundaries, IPv4/IPv6 and IPv4-only behavior, ownership revocation, and cancellation cases passed. |
| Sanitizers | PASS | The Core host suite passed under Ubuntu/WSL as root with ASan, UBSan, and leak detection. |
| ArduinoJson compatibility | PASS | AsyncHttpsServer v0.1.1 working-tree source with AsyncHttpsJsonAdapter v0.1.0 and ArduinoJson 7.4.3 passed the bounded Adapter host suite, six compile profiles, and FINAL-05 target builds of the official JsonRestApi example on S2 and S3. See [FINAL-05](FINAL-05_ADAPTER_TARGET_BUILDS.md). |
| FINAL-05 Adapter target build gate | PASS | Official Adapter v0.1.0 JsonRestApi example compiled with Core v0.1.1, Adapter v0.1.0, ArduinoJson 7.4.3, and Arduino-ESP32 3.3.3 for LOLIN S2 Mini and ESP32-S3 N16R8. Both logs resolve the Core to this workspace. |
| S2 target build | PASS | LOLIN S2 Mini AP and current AP_STA/controlled-disconnect sketches compiled with Arduino-ESP32 Core 3.3.3. The final AP_STA/slow-route image used 991,338 bytes flash (75%) and 61,932 bytes RAM (18%). |
| S2 AP runtime | PASS | S2FNR2 identified. AP test firmware upload hash verified. HTTPS `/address` returned HTTP 200 with `remote=::FFFF:192.168.4.2`, `local=::FFFF:192.168.4.1`. |
| S2 AP_STA runtime | PASS | Firmware uploaded from COM4; esptool switched to COM5 for the S2 ROM bootloader and verified hashes. AP returned remote `::FFFF:192.168.4.2`, local `::FFFF:192.168.4.1`; STA returned remote `::FFFF:192.168.1.27`, local `::FFFF:192.168.1.134`. Both returned HTTP 200. |
| S3 target build | PASS | Current STA test sketch compiled with Core 3.3.3: 978,895 bytes flash (74%); 43,856 bytes RAM (13%), 283,824 bytes remaining. |
| S3 STA runtime | PASS | Previously accepted HTTPS `/address` result: HTTP 200 from a host on Ethernet; sixteen concurrent responses matched host `::FFFF:192.168.1.27` and S3 `::FFFF:192.168.1.26`. Later sketch additions only add slow-route test instrumentation; the address route and Core implementation were unchanged. |
| AP / STA / AP_STA runtime | PASS | AP and AP_STA were exercised on the S2; STA was exercised on S2 and S3. Client/server address pairs matched semantically, accepting IPv4-mapped IPv6. |
| Disconnect/recovery runtime | PASS (focused) | The test waited until the slow handler was active, sent a client TCP RST, confirmed the handler remained active after reset and later left active state, then received HTTP 200 with correct addresses on a new request. This is a focused single-client recovery check, not a leak, capacity, or long-duration qualification. |
| Documentation and diagrams | PASS | Doxygen 1.18.0 with Graphviz 16.1.0 generated 67 HTML pages and 194 SVGs with zero warnings; local-link validation and both documentation ZIP tests passed after the closeout edits. |

## Hardware and release notes

S2 port mapping proved dynamic: on the tested connection Arduino CLI started on COM4, esptool used COM5 for ROM bootloader access, verified each written image hash, and reported COM4 as the application port afterward. A direct upload started from COM5 also worked once while it was already in bootloader mode. No backup or filesystem image was performed. The AP-only profile required a temporary laptop Wi-Fi connection to the disposable test AP; that profile and its temporary XML were deleted after testing. Ethernet remained connected for the STA checks.

No flash backup was made. No SmartHome integration, address-normalization API, or unrelated subsystem change was performed. No tag, release, publication, or deployment was created.
