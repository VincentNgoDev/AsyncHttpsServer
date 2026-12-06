# Public API Naming Convention

AsyncHttpsServer uses descriptive verb phrases so callers can distinguish registration, streaming, completion, and diagnostic operations by name.

- `register...` adds a route or client registration; it does not imply that an HTTP stream has been opened.
- `open...` begins a resource or stream lifecycle.
- `send...Response` identifies a complete response operation or response header operation.
- `broadcast` publishes an event to registered clients and reports aggregate admission results.
- `take...` names retrieval of one queued item; `complete...` reports the result of the corresponding operation.
- `validate...` checks input or continuity; it does not imply replay or recovery.
- `close...` requests client closure and follows the documented synchronous/asynchronous cleanup behavior.
- `get...` returns a snapshot or value without changing lifecycle state.
- `trace...` enables diagnostic tracing and does not alter allocator policy.
- `stream...` identifies bounded file streaming rather than an in-memory response copy.

The v0.1.0 API exposes the documented operation names directly; v0.1.1 adds `copyRemoteAddress` and `copyLocalAddress` to copy request socket addresses into caller buffers. Callers should use the names shown in the public headers.

For normal use, prefer Essential API operations. Advanced API operations support SSE and file streaming. `RequestView::bindRequest`, explicit ownership transfer, and `AsyncHttpsSse::formatEvent` are Low-level integration facilities for framework adapters/custom senders. `SseClientQueue` and private implementation symbols are internal and unsupported as application interfaces.
