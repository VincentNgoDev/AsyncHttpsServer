# Architecture and ownership

AsyncHttpsServer adapts ESP-IDF `esp_https_server` / `esp_http_server` request processing to a bounded worker queue. It does not implement a separate HTTP parser, replace ESP-IDF TLS, or promise a maximum client count.

![Core server and request type relationships extracted from the public declarations](diagrams/core-api-relationships.svg)

![SSE header dependencies generated from source includes](diagrams/core-header-dependencies.svg)

The public Core types do not inherit from one another; the generated Doxygen hierarchy has no inheritance edges.

## Ownership

- The application owns `AsyncHttpsServer`, `AsyncHttpsSse`, route callback context, certificate/key buffers, and the process-wide MbedTLS allocator decision.
- Core copies route URI bytes but does not own callback code or `userContext`.
- Request data and response writers are callback-scoped. Successful SSE ownership transfer revokes the original worker's access and gives the manager a bounded request lease.
- Stop long-lived request owners such as SSE before stopping Core. Stop and verify from a control/owner task before releasing dependent state.

## Worker and memory layout

Worker tasks use static task/stack allocation with RTOS-required Internal memory. Library-managed request state, route copies, body/response buffers and eligible SSE storage use explicit PSRAM allocations. Allocation capability failures do not silently fall back to Internal RAM. ESP-IDF, lwIP, Wi-Fi, filesystem, TLS internals and application allocations remain outside full placement control; see [API and Resource Guide](API_AND_RESOURCE_GUIDE.md).

## Request header contract

The v0.1.0 default and supported maximum remain 1024 bytes in v0.1.1. Smaller positive values may be configured. SDK configuration remains authoritative for validation and HTTP 431 behavior.

The library does not declare a maximum supported client count. Socket, worker, queue, TLS, memory and application workload limits interact and require target-specific qualification.
