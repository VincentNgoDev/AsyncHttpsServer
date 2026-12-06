# AsyncHttpsServer v0.1.1

## Added

- `RequestView::copyRemoteAddress()` and `RequestView::copyLocalAddress()` copy port-free addresses into caller-owned buffers.
- IPv4 and IPv6 address handling follows the target SDK configuration.
- Request lifetime and ownership are validated before socket access; no dynamic or shared mutable buffer is used.
- API documentation and examples show buffer, status, and request-lifetime contracts.

## Fixed

- Corrected PEM certificate and private-key buffer lengths in shared example support, including each terminating NUL byte.

## Compatibility

- Arduino-ESP32 Core 3.3.3.
- Qualified ESP32-S2 and ESP32-S3 configurations.
- AsyncHttpsJsonAdapter v0.1.0 and ArduinoJson 7.4.3.

## Limitations

- HTTP request header limit remains 1024 bytes on the qualified SDK configuration.
- Maximum supported concurrent client capacity is not established.
- HTTPS and ESP-NOW system coexistence remains unqualified.
- Production certificate trust and security qualification remain incomplete.
- IPv4 connections may be represented as IPv4-mapped IPv6 addresses; the API does not normalize address strings.

The v0.1.1 evidence records only the configurations and focused checks completed for this release. It does not expand the historical v0.1.0 qualification claims. See [Release Qualification](docs/RELEASE_QUALIFICATION_v0.1.1.md) for tested and untested items.
