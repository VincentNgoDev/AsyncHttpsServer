# Board compatibility

Compatibility status is scoped to the exact board profile and Arduino-ESP32 version below. It is not a claim that every board in the same chip family works.

| MCU / profile | FQBN and platform | Status | Evidence boundary |
|---|---|---|---|
| LOLIN S2 Mini, ESP32-S2FNR2, PSRAM-enabled profile | `esp32:esp32:lolin_s2_mini`; Arduino-ESP32 Core 3.3.3 | **Maintainer-verified, limited** | Current-source P8 image build and focused HTTPS/JSON/static/SSE functional smoke. No broad capacity or long-duration test claim. |
| ESP32-S3 development board, 16 MB flash, OPI PSRAM | `esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=custom`; Arduino-ESP32 Core 3.3.3 | **Maintainer-verified, limited** | Current-source DC-01/DC-05 compile and focused HTTPS/SSE qualification, including stable-power DC-01 retest. No maximum-client or production security claim. |
| Other ESP32 variants | User-supplied FQBN/configuration | **Not tested** | Community reports are welcome; reports do not add official support automatically. |
| ESP32 without suitable PSRAM | Any | **Unsupported by this release architecture** | Library-owned allocations and the MbedTLS policy require PSRAM. |
| ESP8266 | Any | **Unsupported** | This release targets ESP32 and uses ESP-IDF HTTPS-server facilities. |

Both maintainer-verified profiles used Arduino-ESP32 Core 3.3.3 and disposable test credentials. Production certificate trust/security qualification is not complete. There is no declared maximum connection count. ESP-NOW + HTTPS coexistence remains unqualified as a system workload.

## Community testing

If you test another eligible ESP32 board, submit the [Board Compatibility Report](BOARD_COMPATIBILITY_REPORT_TEMPLATE.md). Include the exact FQBN, Core version, PSRAM configuration, example, compile/runtime outcome and sanitized logs. Redact passwords, private keys, public IPs, MAC addresses, serial numbers and other identifying details. Do not change security settings or flash unknown firmware as part of a report.

Reports are labeled `COMMUNITY-REPORTED PASS` or `COMMUNITY-REPORTED FAIL` until a maintainer independently verifies the exact profile. A report does not imply universal board-family support.