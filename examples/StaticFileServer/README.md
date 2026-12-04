# StaticFileServer

The server mounts LittleFS using `LittleFS.begin(false)` and serves files below `/www`; `GET /` resolves to `/www/index.html`, while extensionless application paths such as `/settings/rooms` fall back to that same document. The fixture generator creates a small HTML page linked to CSS and JavaScript assets, a text file, a deterministic precompressed CSS file, and a 32 KiB binary fixture.

`/assets/*` is registered before the general web handlers and maps to the separate `/assets` filesystem root. Asset responses use `Cache-Control: public, max-age=3600`; web documents use `no-cache`. When a client advertises gzip, the static handler can select `example.css.gz` for `/assets/example.css`.

Regenerate deterministic fixtures from the library root with `python tests/make_littlefs_fixtures.py`. For a physical test, build a LittleFS image from `examples/StaticFileServer/data/` using the uploader matching the selected ESP32 Arduino Core and board partition table. Confirm the filesystem partition offset and size before any write. Host tests do not create or upload an image; no automatic flash or filesystem write is performed.

Connect to the local test access point named by the sketch, then browse to the printed HTTPS address. The disposable certificate is self-signed and causes a browser warning. It is not suitable for production.

Requirements: Arduino-ESP32 Core 3.3.3, an ESP32 target with PSRAM enabled, the paired AsyncHttpsServer library, and the ESP-IDF `http_parser.h` header included before the library header as described in the Core README.
