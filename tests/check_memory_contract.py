from pathlib import Path

root = Path(__file__).resolve().parents[1]
server = (root / 'src/AsyncHttpsServer.cpp').read_text(encoding='utf-8-sig')
memory = (root / 'src/AsyncHttpsMemory.h').read_text(encoding='utf-8-sig')
static_file = (root / 'src/AsyncHttpsStaticFile.cpp').read_text(encoding='utf-8-sig')
proof = (root / 'examples/Diagnostics/Diagnostics.ino').read_text(encoding='utf-8-sig')
diagnostics = (root / 'src/AsyncHttpsDiagnostics.h').read_text(encoding='utf-8-sig')
checks = {
    'lazy PSRAM Impl allocation': 'AsyncHttpsServer::AsyncHttpsServer()' in server and 'impl_(nullptr)' in server and 'memory::allocatePsram(sizeof(Impl)' in server,
    'PSRAM capability and returned-region check': 'MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT' in memory and 'esp_ptr_external_ram(ptr)' in memory,
    'Internal capability and returned-region check': 'MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT' in memory and 'esp_ptr_internal(ptr)' in memory,
    'static pinned worker creation': 'xTaskCreateStaticPinnedToCore(' in server and 'xTaskCreatePinnedToCore(' not in server,
    'static worker exit handoff': 'vTaskSuspend(nullptr);' in server and 'while (eTaskGetState(workers[i]) != eSuspended)' in server and 'vTaskDelete(workers[i]);' in server,
    'explicit Internal queue and semaphore capabilities': 'xQueueCreateWithCaps(' in server and 'xSemaphoreCreateCountingWithCaps(' in server,
    'MbedTLS allocator installed before Wi-Fi starts': proof.index('installMbedTlsPsramAllocator()') < proof.index('WiFi.softAP('),
    'request handoff does not use context after successful send': 'if (xQueueSend(self->queue, &context, 0) != pdTRUE)' in server and 'else {' not in server[server.index('if (xQueueSend(self->queue, &context, 0) != pdTRUE)'):server.index('static void workerThunk')],
    'library avoids implicit String/vector allocation': 'std::vector' not in server and 'String ' not in server,
    'static file buffers request PSRAM': 'memory::allocatePsram(options.chunkBytes)' in static_file and 'memory::allocatePsram(chunkBytes)' in static_file,
    'failure injection limited to diagnostics build': '#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)' in memory and 'failInternalAllocationAfter' in memory,
    'request context failure is isolated from TLS allocator': 'shouldFailRequestContextAllocation()' in server and 'failNextRequestContextAllocation()' in proof,
    'request body failure is isolated from TLS allocator': 'shouldFailRequestBodyAllocation()' in server and 'failNextRequestBodyAllocation()' in memory,
    'bounded diagnostic ring has fixed storage and diagnostics guard': 'Event events[64]' in diagnostics and 'ASYNC_HTTPS_ENABLE_DIAGNOSTICS' in diagnostics,
    'DMA heap snapshots exposed by diagnostics example': 'MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT' in proof and 'largest_dma_block' in proof and 'largest_dma=%u' in proof,
}
for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit(1)