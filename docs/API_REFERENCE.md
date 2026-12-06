# AsyncHttpsServer API Reference

The API reference is generated from the public headers with Doxygen. From the library root, run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/generate_docs.ps1
```

The generated HTML is written under the ignored `build/doxygen/html/` directory. The source declarations and comments in `src/` are authoritative.

## Public API relationships

![Core public class and type relationships](diagrams/core-api-relationships.svg)

![Core public header dependencies](diagrams/core-header-dependencies.svg)

![Request ownership transfer call graph](diagrams/core-request-call-graph.svg)

![Callers of SSE client closure](diagrams/core-sse-close-client-callers.svg)

## Public API levels

| Level | Intended use | Public surface |
| --- | --- | --- |
| Essential | Normal server use | `AsyncHttpsServer::begin/stop`, route registration, `RequestView`, and `ResponseWriter` response methods. |
| Advanced | Applications that need long-lived streams or bounded static assets | `AsyncHttpsSse::openStream`, `registerClient`, `broadcast`, acknowledgement and client-management methods; `streamFile`. |
| Low-level integration | Framework adapters that bind an ESP-IDF request or explicitly transfer its ownership | `RequestView::bindRequest`, request ownership lease operations, and `AsyncHttpsSse::formatEvent` for a custom sender. |
| Internal implementation | `SseClientQueue`, private server state, worker internals, and test hooks | Some implementation types are visible in headers for implementation/test reuse; they are not supported application APIs. |

## API areas

- [`AsyncHttpsServer.h`](_async_https_server_8h_source.html): configuration, request view, response writer, routes, and server lifecycle.
- [`AsyncHttpsSse.h`](_async_https_sse_8h_source.html): bounded SSE streams, publication, acknowledgement, reconnect validation, and shutdown.
- [`AsyncHttpsStaticFile.h`](_async_https_static_file_8h_source.html): URL mapping and bounded static-file streaming.

## Request address representation

`RequestView::copyRemoteAddress()` and `copyLocalAddress()` return the address family representation provided by the active target socket. An IPv4 address may be formatted as `192.168.1.26` or `::FFFF:192.168.1.26`. Those strings may represent the same IPv4 address. The API preserves the SDK representation and provides no normalization or comparison operation; application code must not infer IP equivalence from string equality alone. See the public declarations in [`AsyncHttpsServer.h`](_async_https_server_8h_source.html).
