# Known limitations

## HTTP request headers

The v0.1.0 `ServerConfig::maxHeaderBytes` default and supported maximum are 1024 bytes. A positive lower value may be configured. Validation remains tied to `CONFIG_HTTPD_MAX_REQ_HDR_LEN`; ESP-IDF HTTPD handles HTTP 431. Larger limits are outside this release. Header compression, HTTP/2, and a replacement parser are not provided.

## Platform and qualification

- No maximum supported connection count is established.
- Production certificate trust/security qualification is incomplete; the examples use a disposable self-signed certificate.
- HTTPS and ESP-NOW coexistence has not been qualified as a system workload.
- Targets other than the specific S2/S3 configurations in the compatibility page are not maintainer-qualified. ESP8266 and boards without suitable PSRAM are unsupported by this release architecture.
- Exact RAM headroom, stack high-water, fragmentation, TLS coexistence, maximum client capacity, and broad long-duration workload limits remain unqualified.
- ArduinoJson 7.4.3 is the Adapter's qualified version; other versions are not qualified.