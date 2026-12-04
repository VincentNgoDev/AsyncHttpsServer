# ReliableSSE

`GET /events` publishes one state event; the browser posts its stream/epoch/sequence token to `POST /ack`. The example validates the active token and returns conflict for an unaccepted ACK.

Connect to the local test access point named by the sketch, then browse to the printed HTTPS address. The disposable certificate is self-signed and causes a browser warning. It is not suitable for production.

Requirements: Arduino-ESP32 Core 3.3.3, an ESP32 target with PSRAM enabled, the paired AsyncHttpsServer library, and the ESP-IDF http_parser.h header included before the library header as described in the Core README. Build only; no upload or filesystem write is performed.

