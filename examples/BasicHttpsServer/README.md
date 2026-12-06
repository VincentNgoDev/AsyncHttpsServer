# BasicHttpsServer

The server exposes `GET /` and responds with `remote=<peer IP> local=<server IP>` in plain text. Address strings follow the address family exposed by the target SDK; an IPv4 connection may be formatted as dotted decimal or IPv4-mapped IPv6 (for example, `192.168.1.26` or `::FFFF:192.168.1.26`). Applications should not use string equality alone to test IP equivalence.

Connect to the local test access point named by the sketch, then browse to the printed HTTPS address. The disposable certificate is self-signed and causes a browser warning. It is not suitable for production.

Requirements: Arduino-ESP32 Core 3.3.3, an ESP32 target with PSRAM enabled, the paired AsyncHttpsServer library, and the ESP-IDF http_parser.h header included before the library header as described in the Core README. Build only; no upload or filesystem write is performed.

