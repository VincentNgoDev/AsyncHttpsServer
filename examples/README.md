# Core examples

| Sketch | Demonstrates |
| --- | --- |
| [BasicHttpsServer](BasicHttpsServer/README.md) | Minimal HTTPS listener and one GET route |
| [AsyncRequests](AsyncRequests/README.md) | Bounded worker callbacks, deadlines and cancellation |
| [BodyStreaming](BodyStreaming/README.md) | Request body limits and per-chunk validation |
| [StaticFileServer](StaticFileServer/README.md) | LittleFS static files with bounded chunking |
| [BasicSSE](BasicSSE/README.md) | One best-effort server-sent event |
| [ReliableSSE](ReliableSSE/README.md) | Explicit application ACK and stream token validation |
| [DualCoreConfiguration](DualCoreConfiguration/README.md) | Worker core-affinity configuration |
| [Diagnostics](Diagnostics/README.md) | Extended memory, TLS, lifecycle, static-file and SSE qualification probes |

All sketches use a local test access point and disposable, self-signed credentials. They require initialized PSRAM and do not configure production credentials. Build the sketches for a supported FQBN before uploading; uploads and filesystem writes are outside these examples' build/test scripts.
