# AsyncHttpsServer v0.1.1

AsyncHttpsServer provides bounded asynchronous request dispatch, request cancellation and deadlines, streamed request/response bodies, Server-Sent Events (SSE), and bounded static-file streaming on ESP32.

## Qualified configuration

- Arduino-ESP32 Core 3.3.3.
- Maintainer-tested boards: LOLIN S2 Mini (ESP32-S2) and an ESP32-S3 development board, with PSRAM enabled. See [Board Compatibility](docs/BOARD_COMPATIBILITY.md) for the evidence scope and unqualified targets.
- PSRAM is required by the library's PSRAM-backed allocation policy. Worker task stacks and required RTOS structures use Internal memory.
- The default request-header limit is 1024 bytes. The v0.1.1 supported maximum remains 1024 bytes; lower positive limits are configurable. SDK validation remains tied to `CONFIG_HTTPD_MAX_REQ_HDR_LEN`; ESP-IDF HTTPD owns HTTP 431 handling.

## Install

To install a release ZIP in Arduino IDE, choose **Sketch > Include Library > Add .ZIP Library...** and select the AsyncHttpsServer ZIP. For a source checkout, copy the `AsyncHttpsServer` library folder into your sketchbook's `libraries` directory and restart the IDE. The Core has no ArduinoJson dependency and never depends on the optional [AsyncHttpsJsonAdapter](https://github.com/VincentNgoDev/AsyncHttpsJsonAdapter). The Adapter has its own version and compatibility policy; see its [compatibility table](https://github.com/VincentNgoDev/AsyncHttpsJsonAdapter/blob/main/docs/COMPATIBILITY.md).

## ESP-IDF HTTP method declarations

With Arduino-ESP32 Core 3.3.3, the public ESP-IDF `esp_http_server.h` header forward-declares `http_method`; sketches using `HTTP_GET` or other method constants should include `<http_parser.h>` before `<AsyncHttpsServer.h>`. The examples demonstrate this include order. This SDK declaration dependency is documented as a compatibility limitation; the library does not include the SDK parser header on behalf of sketches.

## Minimal setup sequence

1. Enable and initialize board PSRAM using the board's Arduino configuration.
2. Before starting Wi-Fi or other TLS users, call `AsyncHttpsServer::installMbedTlsPsramAllocator()` and check its `Status`.
3. Start networking, fill `ServerConfig` with live certificate/key buffers and explicit capacities, then call and check `configure()`. PEM byte counts passed to ESP-IDF include the terminating NUL; for static NUL-terminated arrays, use `sizeof(array)`.
4. Register routes before `begin()`. Check every returned status.
5. Stop SSE owners before stopping Core. Call `stop()` from an owner/control task and verify its result before releasing callback context or PEM storage.

The examples use a private demonstration AP and a disposable self-signed certificate. They are for local evaluation only. Browsers will warn because the certificate is not trusted. Never use the example private key or disable certificate checks in a production client.

## Examples

- `examples/BasicHttpsServer`: one HTTPS route.
- `examples/AsyncRequests`: worker dispatch, cancellation checks, and a bounded delay.
- `examples/BodyStreaming`: bounded request body and chunk validation.
- `examples/StaticFileServer`: LittleFS files and explicit `/www` staging.
- `examples/BasicSSE`: one event on a persistent SSE stream.
- `examples/ReliableSSE`: application ACK and resume/resync flow.
- `examples/Diagnostics`: detailed heap, TLS, filesystem, lifecycle, and SSE probes.
- `examples/DualCoreConfiguration`: request HTTP worker affinity to core 0; the example does not measure runtime affinity.

`RequestView::copyRemoteAddress()` and `copyLocalAddress()` copy the peer and server IP address into a caller-owned buffer during the route callback. They support IPv4 and IPv6 when available in the target SDK and return `BufferTooSmall` if the buffer cannot hold the address and NUL terminator. On failure, a non-null buffer with positive capacity is empty. The textual form follows the address family returned by the target socket: one IPv4 address may appear as `192.168.1.26` or `::FFFF:192.168.1.26`. Do not use string equality alone to decide IP equivalence; the API does not normalize addresses. Do not call these methods after request ownership transfers to an asynchronous owner such as SSE.

Read the [Developer Guide](docs/DEVELOPER_GUIDE.md), [API Reference](docs/API_REFERENCE.md), [API and Resource Guide](docs/API_AND_RESOURCE_GUIDE.md), [Static Files](docs/STATIC_FILES.md), [SSE](docs/SSE.md), and [Known Limitations](docs/KNOWN_LIMITATIONS.md). Release and compatibility versions are managed independently; see [Release Management](docs/RELEASE_MANAGEMENT.md).

## Validation

Run standalone host regressions with `powershell -NoProfile -ExecutionPolicy Bypass -File tests/run_host_tests.ps1` on Windows or `bash tests/run_host_tests.sh` on Linux/macOS. These use a host C++ compiler and Python 3; they do not emulate hardware TLS or Wi-Fi. No test runner performs a flash or device write.

## Quick start

The following route-registration pattern is taken from `examples/BasicHttpsServer/BasicHttpsServer.ino`; fill every security-sensitive field with application-owned values and check each returned status:

```cpp
#include <http_parser.h>
#include <AsyncHttpsServer.h>

void healthRoute(const async_https::RequestView&, async_https::ResponseWriter& response, void*) {
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText("ok") != async_https::Status::Ok) {
        response.abort();
    }
}

async_https::AsyncHttpsServer server;
async_https::ServerConfig config{};
// Populate certificate/key pointers and capacities, then check configure().
async_https::RouteConfig route{};
route.method = HTTP_GET;
route.uri = "/health";
route.callback = healthRoute;
if (server.configure(config) != async_https::Status::Ok) { /* handle error */ }
if (server.addRoute(route) != async_https::Status::Ok) { /* handle error */ }
if (server.begin() != async_https::Status::Ok) { /* handle error */ }
```

This example is only a setup sketch: initialize PSRAM and install the library's PSRAM-only MbedTLS allocator before networking, configure all capacities explicitly, and use valid certificate/key buffers that remain alive until `stop()` completes. See the lifecycle and ownership guide before adapting it.

## Release qualification

The v0.1.0 board results remain historical evidence. Current v0.1.1 build and runtime evidence, including its scope and untested items, is recorded in [Release Qualification](docs/RELEASE_QUALIFICATION_v0.1.1.md) and [Board Compatibility](docs/BOARD_COMPATIBILITY.md).
