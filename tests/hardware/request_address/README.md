# Request address hardware test

The example sketch at `examples/RequestAddressHardware/RequestAddressHardware.ino` exercises `RequestView::copyRemoteAddress()` and `copyLocalAddress()` on the qualified ESP32-S2 and ESP32-S3 profiles. It is separate from the production library implementation. It uses the disposable example TLS certificate and reports only the two IP strings for each request.

## Build profiles

Set `HTTPS_ADDRESS_TEST_WIFI_MODE` before building:

- `0`: AP only; default and requires no external Wi-Fi credentials.
- `1`: STA only; requires local `wifi_secrets.h` copied from `wifi_secrets.example.h` and filled with a dedicated test network.
- `2`: AP+STA; requires the same local credentials and starts both interfaces.

Do not store real network credentials in this repository or in the QA package. The `wifi_secrets.h` file is ignored by Git and must be excluded from all artifacts.

Use the already-installed Arduino-ESP32 Core 3.3.3 and the board profiles:

- LOLIN S2 Mini: `esp32:esp32:lolin_s2_mini`
- ESP32-S3 N16R8: `esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi`

Build only after the Arduino CLI can access the existing maintainer configuration. Build outputs must go to an isolated temporary directory.

## Hardware procedure after exact-board approval

1. Confirm the physical board model/revision and current COM port. Approval must name the board and permit flashing this test sketch. Do not flash a SmartHome board.
2. For AP, connect a laptop/test client to `AsyncHttpsAddressQA` (test password `async-https-demo`) and GET `https://<AP IPv4>/address` with certificate verification disabled for this disposable test certificate.
3. For STA, connect the board and client to the dedicated test network, then GET the reported STA IPv4 endpoint.
4. For AP+STA, issue requests through each interface from a client with a route to that interface. Compare the JSON `remote` to the client's actual interface address and `local` to the server address used for that connection.
5. Run `python verify_disconnect_recovery.py --base-url https://<interface IPv4> --expected-remote <client IPv4> --expected-local <server IPv4>`. It waits until `/address/slow` is observed active, sends a TCP RST before that callback's response, then verifies the slow callback exits and a fresh `/address` request succeeds. The script accepts IPv4-mapped IPv6 text as semantically equivalent to the matching IPv4 address.
6. Repeat requests from multiple clients concurrently and capture sanitized serial output for both interfaces when using AP+STA.
7. Capture board/build/FQBN/Core, Wi-Fi mode, client interface/address, endpoint, response, and sanitized serial output. Do not include SSID passwords, certificate private material, MACs, serial numbers, or unrelated traffic.

The test certificate causes normal browser trust warnings. This test does not qualify production TLS trust, long-duration behavior, or unsupported IPv6 network setups. Host tests cover deterministic boundary and failure cases; real IPv6 is reported only if the selected network and SDK expose it.
