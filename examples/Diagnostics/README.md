# Diagnostics example

This is the extended qualification sketch for PSRAM-equipped ESP32 boards. It starts a local WPA2 access point named `AsyncHttpsDiagnostics` (password: `async-https-test`) and serves HTTPS on port 443. The included certificate and key are disposable test credentials; browsers will warn, and neither credential is suitable for a real deployment.

The sketch exposes generic routes for `/`, `/health`, `/quick`, `/delayed`, `/echo`, `/query`, chunked JSON at `/json/stream`, static content below `/assets/`, and SSE with application ACK at `/sse/stream` and `/sse/ack`. `/api/...` deliberately returns a JSON 404. Detailed memory failure-injection routes exist only in builds compiled with `ASYNC_HTTPS_ENABLE_DIAGNOSTICS`.

Generate the deterministic filesystem from the library root with `python tests/make_littlefs_fixtures.py`. The Diagnostics LittleFS staging folder is `examples/Diagnostics/data/`: `www/index.html` is the default page and `assets/` contains the static-file probes. Mount is attempted without formatting. If the filesystem is absent, the sketch reports that state and continues without formatting or erasing storage.

A 115200-baud serial monitor displays the AP address and diagnostics. Connect a client to the AP and use `tests/integration/https_sse_probe.py` with `examples/common/ExampleTlsCertificate.pem` to exercise the documented routes. The probe verifies TLS and never disables certificate checks. It is a bounded sequential lifecycle smoke, not a capacity test; release preparation did not run it against hardware.
