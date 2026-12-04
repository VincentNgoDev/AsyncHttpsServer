# HTTPS/SSE integration probe

`https_sse_probe.py` uses only the Python standard library. Its default routes match the generic `Diagnostics` example. It checks the root document, JSON `/health`, a static asset's response content, chunked JSON at `/json/stream`, a JSON 404 for an unknown `/api/...` route, a malformed ACK returning HTTP 400, a bounded number of concurrent `/quick` requests, and two sequential SSE receive/close/ACK cycles. TLS certificate verification is always enabled.

The integration paths are configurable. Use `--help` to list overrides. The concurrency limit is 1?8 and the SSE lifecycle repeat is 1?4; this is a small smoke probe, not a stress/capacity test. The probe acknowledges each event while its SSE stream remains open. The Diagnostics route revokes/closes the stream after accepting the ACK; the next cycle opens a fresh connection to exercise cleanup/reconnect admission.

The Diagnostics example starts an AP at `192.168.4.1` and advertises `asynchttps.local` via mDNS. The bundled test certificate is valid for `asynchttps.local` and `localhost`; use the mDNS name when it resolves, or supply a URL whose host matches a certificate SAN.

Generate the checked-in deterministic LittleFS fixtures from the library root:

```powershell
python tests/make_littlefs_fixtures.py
```

Exact staging layouts:

- `examples/Diagnostics/data/www/index.html` is served at `/` and extensionless SPA paths.
- `examples/Diagnostics/data/assets/example.txt`, `example.css.gz`, and `large.bin` are served below `/assets/`.
- `examples/StaticFileServer/data/www/index.html` is served at `/`; `examples/StaticFileServer/data/assets/` is served below `/assets/`, matching the Diagnostics URL shape. It contains linked CSS/JS, an optional precompressed CSS sibling, text and large-file fixtures. `/settings/rooms` exercises the extensionless SPA fallback; assets use a one-hour cache policy while web documents use `no-cache`.

A LittleFS image is not built or uploaded by the host test runner. For a physical test, select the target board and its intended partition table, create the image from that example's `data/` folder with the LittleFS uploader matching the installed ESP32 Arduino Core, and use the uploader's filesystem-partition selection. Confirm the selected partition's offset and size before writing. This operation changes device filesystem contents and must be explicitly authorized; do not format on mount failure. No upload is performed by this probe or the release qualification.

Example command (after a matching Diagnostics LittleFS image has been uploaded by an authorized operator):

```powershell
python tests/integration/https_sse_probe.py --base-url https://asynchttps.local --ca-bundle examples/common/ExampleTlsCertificate.pem --concurrent-requests 2 --sse-cycles 2
```

Override route paths when testing another compatible server. The probe performs network requests only: it never resets, configures, flashes, erases, or writes a device. It has not been run against physical hardware during release preparation.
