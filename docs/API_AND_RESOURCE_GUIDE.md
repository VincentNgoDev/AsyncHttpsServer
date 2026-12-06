# AsyncHttpsServer v0.1.1 API, Ownership and Resource Guide

This guide describes the current v0.1.1 API. It is not a production security qualification or a supported-capacity guarantee.

## Lifecycle and caller-owned data

- Call `installMbedTlsPsramAllocator()` after PSRAM initialization and before Wi-Fi/TLS/network services. This changes process-wide MbedTLS allocator policy. It is idempotent after success and does not fall back to Internal SRAM.
- `configure()` stores `ServerConfig` values, including borrowed certificate and private-key pointers. Keep both PEM buffers alive and unchanged until `stop()` succeeds. `certificatePemBytes` and `privateKeyPemBytes` must include each PEM buffer's terminating NUL byte, as required by ESP-IDF; for static NUL-terminated arrays, use `sizeof(array)` rather than `sizeof(array) - 1`.
- `addRoute()` copies the route URI, but retains callback function pointers and `userContext`; keep callback code and all referenced context alive until the server has stopped and drained.
- Register routes before `begin()`. `configure`, `addRoute`, `begin` and `stop` are serialized by the server lifecycle mutex. Lifecycle operations from a route callback are rejected; a callback must not call `stop()` on its own server.
- Call `stop()` from an owner/control task. It stops admission and waits up to its timeout for active routes/request owners. A timed-out stop leaves cleanup pending for a later retry. Stop long-lived modules such as `AsyncHttpsSse` before Core because SSE owns Core request leases.
- The destructor makes a bounded stop attempt. If application code remains inside a callback past that bound, Core intentionally retains its implementation storage to avoid use-after-free. Applications must call and verify explicit `stop()` before destroying callback context, PEM buffers, or the server object.

## Callback execution, synchronization and blocking

- `RouteCallback` and `BodyChunkCallback` run on the bounded Core worker pool. Different requests may enter callbacks concurrently; application state and `userContext` must be synchronized by the application.
- Request body reception is ordered and bounded by both the route and server limits. `BodyChunkCallback` runs once per received chunk before the final route callback; returning anything other than `Status::Ok` rejects the body and prevents the route callback.
- `RequestView::copyRemoteAddress()` and `copyLocalAddress()` use the active callback-scoped HTTPD socket to copy a port-free IPv4 or IPv6 address into caller storage. Capacity includes the terminating NUL. A non-null buffer with positive capacity is cleared before validation and remains empty on failure. Status precedence is revoked ownership, missing request, invalid output arguments, cancellation, socket validity/address lookup, then destination capacity; the first applicable condition wins. Thus a revoked/missing request beats null/zero output, and cancellation beats an invalid socket. Invalid socket descriptors return `InvalidState`; syscall or address-conversion failures return `IdFError`. IPv6 support follows the SDK's `LWIP_IPV6` setting. Returned text follows the address family exposed by the target socket/SDK. An IPv4 address can therefore appear as either `192.168.1.26` or `::FFFF:192.168.1.26`; these may be equivalent even though the strings differ. The API does not normalize or compare addresses, so applications must not rely on string equality alone for IP equivalence. The methods allocate no memory and must not be called after SSE or another async owner takes the request.
- `RequestView`, `ResponseWriter`, URI/body storage and request data are callback-scoped capabilities. Do not retain them or their borrowed pointers. SSE ownership transfer revokes the old worker's request/response access.
- Socket receive/send operations and filesystem reads are synchronous on the calling worker/sender task and can block up to configured IDF receive/send timeouts. Route code must remain short, check `isCancelled()` and `deadlineReached()`, and return promptly. Handler deadline is cooperative; arbitrary application code is not preempted.
- SSE admission hooks run synchronously in the caller of `registerClient()`/`openStream()`. Revocation hooks can run in the sender task or the caller processing client closure, timeout, or stop. Hooks run without the manager data mutex held, must be thread-safe and must not block. A sender-task revoke hook cannot synchronously stop the same SSE manager.
- `AsyncHttpsSse::stop()` is a blocking owner operation that waits for the sender task to exit. Network writes have the Core send timeout, but user hooks must return promptly; never call stop from the sender task or from a hook running on it.
- `AsyncHttpsJsonAdapter::JsonRoute` stores its own address in the Core route. Keep the route object, allocator and user context alive until the server is stopped. Its `JsonDocument` and parsed values live only during the callback. Use a thread-safe allocator if routes can run concurrently.

## Request inspection

`RequestView::copyQueryParameter()` copies one value into caller-owned storage and enforces the request query-buffer bound. The underlying ESP-IDF helper does not URL-decode percent-encoded query values; decode only in application code when the route contract requires it. For example, `q=before%20transfer` is returned as `before%20transfer`.

## Timeouts, completion and errors

- Core request deadlines bound the time window but do not kill callbacks. If a callback returns without finalizing, Core closes the response with an internal error; transport failures cancel/close the socket. Body-limit violations return 413; receive/send and handler timeouts close the session when a valid HTTP response can no longer be guaranteed.
- `ResponseWriter` response methods return `Status`; check them. A failed chunk send is terminal and `abort()` cannot make the response successful again. A successful `deferCompletion()` transfers exactly-once terminal ownership; the previous writer becomes read-only and all later mutations return `InvalidState`.
- `stop()` can return `Timeout`, `InvalidState`, or `IdFError`; callers must check the return value before releasing callback storage. `lastError()` reports the most recent Core initialization/HTTPD error, not a per-request status.
- SSE queue admission results distinguish queued/coalesced, dropped, partial, busy, closed, invalid and allocation failure. `Queued` means queue admission only, not network delivery. ACK calls return `Disabled` unless opted in; enabled mode rejects wrong stream/context, backward, beyond-sent and unresolved-gap acknowledgements.
- Static-file errors map to bounded HTTP results where transport is available (bad path, missing file, too large, or storage error). A TLS/socket failure may occur before any HTTP status can be sent.

## Memory and resource bounds

- Core admission allows at most `workerCount + queueDepth` requests in the internal request-slot semaphore. The HTTPD socket limit is separate and includes SDK/system socket use; observed test capacity is not a supported connection limit.
- Core request contexts, route registry/URI copies, request bodies, and response chunk buffers use explicit PSRAM allocation. Worker stack/TCB and RTOS queue/semaphore storage use Internal memory where task/RTOS requirements apply. ESP-IDF HTTPS/HTTPD, lwIP, Wi-Fi, filesystem, and application allocations are outside the library's placement control.
- Static-file streaming holds one bounded chunk buffer per active route worker, not the whole file. `maxResponseBytes` bounds the representation; `chunkBytes` bounds transient streaming memory.
- SSE storage grows with configured client count, event-pointer capacity, event records/payloads and one bounded shared frame buffer. Client/event/payload/frame allocations use PSRAM; sender stack/TCB and required synchronization objects use Internal memory. Set all capacities explicitly and budget the separate HTTPS socket budget.
- The JSON adapter bounds request bytes, nesting depth, serialized response bytes and chunk size. The application supplies the ArduinoJson allocator. The example allocator requests `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT` and fails without Internal fallback; this has compile/host evidence only, not hardware PSRAM runtime qualification.
- Exact RAM, stack high-water, TLS coexistence, fragmentation, maximum client capacity and dual-core race behavior remain workload/target qualification items. See [Memory Architecture](MEMORY_ARCHITECTURE.md) for allocation responsibilities and release limitations.

## Request header limit

In v0.1.1, `ServerConfig::maxHeaderBytes` defaults to 1024 bytes, which is also this release's maximum on the supported SDK configuration. Applications may choose any positive lower limit. `configure()` rejects zero and values greater than the SDK's `CONFIG_HTTPD_MAX_REQ_HDR_LEN`; there is no independent library ceiling. The configured value is passed to ESP-IDF HTTPD as `max_req_hdr_len`. ESP-IDF retains responsibility for rejecting over-limit request headers with HTTP 431. Larger limits are outside this release and require the evidence listed in `KNOWN_LIMITATIONS.md`. The library does not add a separate parser or replace the SDK response path.
