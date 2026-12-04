# Changelog

## 0.1.0 — Initial release

This project follows independent Semantic Versioning. AsyncHttpsJsonAdapter has its own release lifecycle and is not versioned in lockstep. See `docs/RELEASE_MANAGEMENT.md`.

- Bounded worker-based asynchronous request dispatch and lifecycle handling.
- Request body streaming and bounded response writes.
- Server-Sent Events with optional application ACK, resume validation, and resynchronization.
- Bounded LittleFS static-file streaming with MIME mapping, validators, and precompressed gzip support.
- PSRAM-backed library allocations and explicit process-wide MbedTLS PSRAM allocator setup.
- Default and supported maximum request-header size: 1024 bytes.

This is an early-stage API. No maximum supported connection count or production certificate/security qualification is claimed.
