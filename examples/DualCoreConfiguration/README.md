# DualCoreConfiguration

The HTTP worker affinity is configured for core 0 and `GET /affinity` returns the requested setting. This does not measure or claim actual runtime affinity.

Connect to the local test access point named by the sketch, then browse to the printed HTTPS address. The disposable certificate is self-signed and causes a browser warning. It is not suitable for production.

Requirements: Arduino-ESP32 Core 3.3.3, an ESP32 target with PSRAM enabled, the paired AsyncHttpsServer library, and the ESP-IDF http_parser.h header included before the library header as described in the Core README. Build only; no upload or filesystem write is performed.

