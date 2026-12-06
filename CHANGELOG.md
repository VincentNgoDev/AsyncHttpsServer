# Changelog

## 0.1.1 — Request address API

- Added callback-scoped `RequestView::copyRemoteAddress()` and `copyLocalAddress()` for IPv4/IPv6 IP strings without ports.
- Address copies use caller-owned buffers, perform no dynamic allocation, leave a nonzero-capacity output buffer empty on failure, and reject access after async ownership transfer.
- Added host coverage for local/peer IPv4 and IPv6 address formatting, exact and undersized buffers, invalid arguments/sockets, cancellation, concurrent request isolation, and SSE ownership revocation.
- Address text follows the family exposed by the target SDK. IPv4 may appear as dotted decimal or IPv4-mapped IPv6; callers should not compare strings alone to test address equivalence. No normalization API was added.
- Fixed the example TLS helper to include each PEM buffer's terminating NUL in the byte length passed to ESP-IDF.
- v0.1.0 hardware qualification remains historical evidence. Current v0.1.1 build and focused runtime evidence, plus untested limits, are recorded in `docs/RELEASE_QUALIFICATION_v0.1.1.md`.

## 0.1.0 — Initial release

This project follows independent Semantic Versioning. AsyncHttpsJsonAdapter has its own release lifecycle and is not versioned in lockstep. See `docs/RELEASE_MANAGEMENT.md`.

- Bounded worker-based asynchronous request dispatch and lifecycle handling.
- Request body streaming and bounded response writes.
- Server-Sent Events with optional application ACK, resume validation, and resynchronization.
- Bounded LittleFS static-file streaming with MIME mapping, validators, and precompressed gzip support.
- PSRAM-backed library allocations and explicit process-wide MbedTLS PSRAM allocator setup.
- Default and supported maximum request-header size: 1024 bytes.

This is an early-stage API. No maximum supported connection count or production certificate/security qualification is claimed.
