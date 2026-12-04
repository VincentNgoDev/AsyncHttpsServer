# Memory architecture

AsyncHttpsServer requires initialized PSRAM. Allocation helpers request explicit ESP-IDF capabilities and verify that the returned pointer belongs to the requested region. Allocation failure is returned to the caller; the library does not silently retry eligible PSRAM allocations from Internal SRAM.

## Library-owned allocations

- The Core implementation object, route table/URI copies, request contexts and request bodies, worker registries/start contexts, static-file streaming buffers, and SSE client/event/queue/frame metadata request PSRAM.
- HTTP worker stacks, static task-control blocks, selected RTOS synchronization storage, and SSE sender stack/control storage request Internal memory because FreeRTOS task stacks/control and some synchronization/DMA-relevant operations require internal-capable memory.
- Request queue and counting semaphores are created through ESP-IDF/FreeRTOS capability-aware APIs with Internal-memory capability flags. Their precise allocator overhead is SDK-owned and target-dependent.
- The bounded diagnostics event ring is fixed-size static storage in the diagnostics module. The Diagnostics example's extra allocation-failure recorder is a separate fixed-size static ring and is not part of ordinary example configuration.

## TLS and system allocations

Applications call `AsyncHttpsServer::installMbedTlsPsramAllocator()` before starting Wi-Fi or another TLS user. When the selected SDK build exposes `MBEDTLS_PLATFORM_MEMORY`, the function installs MbedTLS calloc/free callbacks backed by PSRAM. If PSRAM is unavailable or the MbedTLS platform allocator hook is not built in, it returns an error; it does not switch to an Internal-memory fallback.

ESP-IDF HTTPS server, lwIP, Wi-Fi, FreeRTOS, Arduino Core and C/C++ runtime allocations outside the library's explicit allocation sites remain SDK/application controlled. Their exact region, block size, fragmentation and peak usage are not fully controlled by this library and require target-specific measurement.

## Qualification limits

This map documents requested regions and ownership, not exact allocator block sizes or a guaranteed connection count. Stack high-water marks, largest free blocks, concurrent TLS headroom, fragmentation, DMA requirements and workload-specific peak RAM are target- and configuration-dependent. Use the Diagnostics example for measurements; do not infer maximum supported clients from `maxOpenSockets` alone.
