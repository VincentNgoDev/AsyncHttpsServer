/**
 * This sketch is an extended integration example for AsyncHttpsServer, not a production
 * application. It exercises HTTPS routes, request/response streaming, SSE,
 * LittleFS static files, bounded memory behavior, and optional diagnostics.
 */
#include <http_parser.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <ESPmDNS.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <atomic>
#include <string.h>
#include <AsyncHttpsServer.h>
#include <AsyncHttpsDiagnostics.h>
#include <AsyncHttpsStaticFile.h>
#include <AsyncHttpsMemory.h>
#include <AsyncHttpsSse.h>

using namespace async_https;

namespace {

/**
 * One record describing a failed heap-capability allocation. The fixed ring
 * below lets allocator callbacks report failures without allocating memory.
 */
struct HeapFailureRecord {
    size_t requestedBytes;
    uint32_t capabilities;
    char functionName[48];
};

static portMUX_TYPE heapFailureMux = portMUX_INITIALIZER_UNLOCKED;
static HeapFailureRecord heapFailureRecords[8] = {};
static uint32_t heapFailureSequence = 0;

/**
 * Called by the allocator failure hook. Copies a bounded function name and
 * appends the failure to the ring while holding only the short critical section.
 */
void heapAllocationFailed(size_t requestedBytes, uint32_t capabilities,
                          const char* functionName) {
    portENTER_CRITICAL(&heapFailureMux);
    const uint32_t sequence = heapFailureSequence;
    HeapFailureRecord& record = heapFailureRecords[sequence % 8];
    record.requestedBytes = requestedBytes;
    record.capabilities = capabilities;
    size_t index = 0;
    if (functionName != nullptr) {
        while (index + 1 < sizeof(record.functionName) && functionName[index] != '\0') {
            record.functionName[index] = functionName[index];
            ++index;
        }
    }
    record.functionName[index] = '\0';
    heapFailureSequence = sequence + 1;
    portEXIT_CRITICAL(&heapFailureMux);
}

/**
 * Reads the next unseen ring entry, accounting for entries overwritten when
 * the fixed-size ring wraps. Returns false when there is nothing new to report.
 */
bool readNextHeapFailure(uint32_t& reportedSequence, HeapFailureRecord& record,
                         uint32_t& sequence) {
    bool found = false;
    portENTER_CRITICAL(&heapFailureMux);
    const uint32_t latestSequence = heapFailureSequence;
    const uint32_t firstAvailable = latestSequence > 8 ? latestSequence - 8 : 0;
    if (reportedSequence < firstAvailable) reportedSequence = firstAvailable;
    if (reportedSequence < latestSequence) {
        sequence = reportedSequence;
        record = heapFailureRecords[sequence % 8];
        ++reportedSequence;
        found = true;
    }
    portEXIT_CRITICAL(&heapFailureMux);
    return found;
}

/**
 * Drains allocation failures to Serial from the main loop, keeping logging out
 * of the allocator callback and making diagnostics non-recursive.
 */
void reportHeapAllocationFailures() {
    static uint32_t reportedSequence = 0;
    HeapFailureRecord record{};
    uint32_t sequence = 0;
    while (readNextHeapFailure(reportedSequence, record, sequence)) {
        const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        const uint32_t dmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
        const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        Serial.printf("ASYNC_HTTPS_ALLOC_FAIL t_ms=%lu seq=%lu requested_bytes=%u caps=0x%08lx function=%s "
                      "free_req_caps=%u largest_req_caps=%u free_int=%u largest_int=%u free_dma=%u largest_dma=%u "
                      "free_psram=%u largest_psram=%u\n",
                      static_cast<unsigned long>(millis()),
                      static_cast<unsigned long>(sequence + 1),
                      static_cast<unsigned>(record.requestedBytes),
                      static_cast<unsigned long>(record.capabilities), record.functionName,
                      static_cast<unsigned>(heap_caps_get_free_size(record.capabilities)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(record.capabilities)),
                      static_cast<unsigned>(heap_caps_get_free_size(internalCaps)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(internalCaps)),
                      static_cast<unsigned>(heap_caps_get_free_size(dmaCaps)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(dmaCaps)),
                      static_cast<unsigned>(heap_caps_get_free_size(psramCaps)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(psramCaps)));
    }
}

/**
 * Prints heap and TLS-stage context so a failed handshake can be correlated
 * with internal RAM, DMA-capable RAM, PSRAM, socket, and allocator events.
 */
void logTlsMemory(const char* stage, int socket = -1, int code = 0) {
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t dmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    uint32_t failureSequence = 0;
    portENTER_CRITICAL(&heapFailureMux);
    failureSequence = heapFailureSequence;
    portEXIT_CRITICAL(&heapFailureMux);
    Serial.printf("ASYNC_HTTPS_MEM t_ms=%lu stage=%s fd=%d code=%d fail_seq=%lu free_int=%u min_int=%u "
                  "largest_int=%u free_dma=%u largest_dma=%u free_psram=%u largest_psram=%u\n",
                  static_cast<unsigned long>(millis()), stage, socket, code,
                  static_cast<unsigned long>(failureSequence),
                  static_cast<unsigned>(heap_caps_get_free_size(internalCaps)),
                  static_cast<unsigned>(heap_caps_get_minimum_free_size(internalCaps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(internalCaps)),
                  static_cast<unsigned>(heap_caps_get_free_size(dmaCaps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(dmaCaps)),
                  static_cast<unsigned>(heap_caps_get_free_size(psramCaps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(psramCaps)));
}

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
void logLifecycleHeap(const char* stage) {
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t dmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    Serial.printf("ASYNC_HTTPS_LIFECYCLE_HEAP stage=%s free_internal=%u largest_internal=%u free_dma=%u largest_dma=%u free_psram=%u largest_psram=%u tasks=%u\n",
                  stage,
                  static_cast<unsigned>(heap_caps_get_free_size(internalCaps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(internalCaps)),
                  static_cast<unsigned>(heap_caps_get_free_size(dmaCaps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(dmaCaps)),
                  static_cast<unsigned>(heap_caps_get_free_size(psramCaps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(psramCaps)),
                  static_cast<unsigned>(uxTaskGetNumberOfTasks()));
}
#endif

#include "../common/ExampleTlsCredentials.h"

AsyncHttpsServer server;
AsyncHttpsSse sseManager;
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
constexpr uint16_t kExampleRouteCapacity = 26;
#else
constexpr uint16_t kExampleRouteCapacity = 17;
#endif
/**
 * Shared state read by route callbacks. Callbacks may run concurrently, so
 * cross-task flags use atomics; filesystemReady is set before routes serve.
 */
bool filesystemReady = false;
std::atomic<Status> serverStartStatus{Status::InvalidState};
std::atomic<bool> partialRestartTestRequested{false};
std::atomic<bool> sseStopTestRequested{false};
std::atomic<bool> coreStopSseTestRequested{false};
std::atomic<bool> sseBeginFailureTestRequested{false};
std::atomic<bool> sseStopReentryTestRequested{false};
std::atomic<bool> sseReentryProbeEnabled{false};
std::atomic<bool> sseReentryProbePassed{false};
std::atomic<bool> sseReentryTestComplete{false};
StaticFileOptions webStaticOptions;
StaticFileOptions assetStaticOptions;
/**
 * The SSE example has one client slot. This token binds its ACKs to the
 * exact stream and epoch returned by openStream().
 */
SseClientToken exampleSseToken{};
uint32_t exampleSnapshotRevision = 1;
SseConfig exampleSseConfig{};

bool admitExampleSseClient(const SseClientInfo&, void*) { return true; }
/**
 * Demonstrates a bounded revocation callback. The optional re-entry probe
 * asks the manager for queue stats from inside the callback to detect lock bugs.
 */
void revokeExampleSseClient(const SseClientInfo& client, const char* reason, void*) {
    if (sseReentryProbeEnabled.exchange(false, std::memory_order_acq_rel)) {
        SseQueueStats stats{};
        const SseManagerStatus status = sseManager.getClientStats(client.token, &stats);
        const bool passed = status == SseManagerStatus::NotFound;
        sseReentryProbePassed.store(passed, std::memory_order_release);
        Serial.printf("ASYNC_HTTPS_TARGET_REENTRY callback_stats=%s status=%u\n",
                      passed ? "PASS" : "FAIL", static_cast<unsigned>(status));
    }
    Serial.printf("ASYNC_HTTPS_SSE example_client_revoked reason=%s\n", reason == nullptr ? "unknown" : reason);
}

/**
 * Serves a tiny browser benchmark page. Its JavaScript issues sequential GETs
 * to /quick and reports status, body, and elapsed browser time for each.
 */
void benchmarkRoute(const RequestView&, ResponseWriter& response, void*) {
    static const char page[] = R"example(
<!doctype html><meta name="viewport" content="width=device-width">
<title>AsyncHttpsServer Diagnostics</title><h1>AsyncHttpsServer Diagnostics</h1>
<p>HTTPS request timing on the connected client.</p>
<button id="run">Measure concurrent routes and 20 quick requests</button>
<pre id="result">Ready</pre>
<p><a href="/">Example home</a> | <a href="/health">Health and memory</a></p>
<script>
const out=document.querySelector('#result');
const request=async(path)=>{const t=performance.now();const r=await fetch(path,{cache:'no-store'});const body=await r.text();return {ms:performance.now()-t,status:r.status,body};};
document.querySelector('#run').onclick=async()=>{
  out.textContent='Measuring...';
  const pair=await Promise.all([request('/delayed'),request('/quick')]);
  const values=[];
  for(let i=0;i<20;i++){const r=await request('/quick?n='+i);values.push(r.ms);}
  values.sort((a,b)=>a-b);
  const median=values[Math.floor(values.length/2)];
  const p95=values[Math.ceil(values.length*0.95)-1];
  out.textContent='Concurrent delayed: '+pair[0].ms.toFixed(1)+' ms (HTTP '+pair[0].status+')\n'+
    'Concurrent quick: '+pair[1].ms.toFixed(1)+' ms (HTTP '+pair[1].status+')\n'+
    '20 sequential quick requests: min '+values[0].toFixed(1)+' ms, median '+median.toFixed(1)+' ms, p95 '+p95.toFixed(1)+' ms, max '+values[values.length-1].toFixed(1)+' ms';
};
</script>
)example";
    response.setContentType("text/html; charset=utf-8");
    response.sendText(page);
}

/**
 * Serves the LittleFS default document through the library's static-file API.
 * Returns an explicit error when mount failed rather than masking it as 404.
 */
void rootRoute(const RequestView& request, ResponseWriter& response, void*) {
    if (!filesystemReady) {
        response.setStatus("503 Service Unavailable");
        response.sendText("LittleFS is not mounted");
        return;
    }
    serveStaticFile(request, response, LittleFS, webStaticOptions);
}

// Small deterministic GET endpoint used to measure request dispatch overhead.
void quickRoute(const RequestView&, ResponseWriter& response, void*) {
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("quick route completed");
}

/**
 * Deliberately blocks a worker for 1.2 seconds to exercise timeout/cancellation
 * behavior and demonstrate why application callbacks should normally be short.
 */
void delayedRoute(const RequestView&, ResponseWriter& response, void*) {
    delay(1200);
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("delayed route completed");
}

// Minimal route used to confirm that the HTTPS listener and route table answer.
void probeRoute(const RequestView&, ResponseWriter& response, void*) {
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("AsyncHttpsServer HTTPS route is responding");
}

// Rejects empty/null chunks; otherwise accepts each streamed request-body chunk.
Status validateBodyChunk(const uint8_t* data, size_t bytes, size_t, bool, void*) {
    return data != nullptr && bytes != 0 ? Status::Ok : Status::InvalidArgument;
}

/**
 * Echoes the bounded request body back as text to demonstrate body ownership
 * and a normal finalized response.
 */
void echoRoute(const RequestView& request, ResponseWriter& response, void*) {
    response.setContentType("application/octet-stream");
    response.send(request.body(), request.bodyBytes());
}

/**
 * Copies one query parameter into a fixed-size stack buffer and returns it,
 * demonstrating bounded query parsing without dynamic allocation.
 */
void queryRoute(const RequestView& request, ResponseWriter& response, void*) {
    char value[64] = {};
    const Status status = request.copyQueryParameter("q", value, sizeof(value));
    response.setContentType("text/plain; charset=utf-8");
    response.sendText(status == Status::Ok ? value : "missing or oversized q parameter");
}

/**
 * Sends a JSON representation in several chunks. Each send result is checked;
 * the callback stops immediately after a failed/terminal chunk write.
 */
void streamedJsonRoute(const RequestView&, ResponseWriter& response, void*) {
    response.setContentType("application/json; charset=utf-8");
    response.setHeader("Cache-Control", "no-store");
    const char* chunks[] = {"{\"snapshot_revision\":1,\"items\":[",
                            "{\"item_id\":\"demo-01\",\"state\":\"OFF\"},",
                            "{\"item_id\":\"demo-02\",\"state\":\"ON\"}", "]}"};
    for (const char* chunk : chunks) {
        if (response.sendChunk(chunk, strlen(chunk)) != Status::Ok) return;
    }
    response.finishChunks();
}

/**
 * Serves a browser page that opens EventSource, waits for one named event, and
 * posts its stream/epoch/sequence ACK back to /sse/ack.
 */
void sseDemoPageRoute(const RequestView&, ResponseWriter& response, void*) {
    static const char page[] = R"example(<!doctype html><meta name="viewport" content="width=device-width">
<title>AsyncHttpsServer SSE example</title><h1>SSE diagnostics example</h1>
<p>Transport receipt and State Store application are shown separately. The server keeps one bounded SSE client and uses a shared sender task.</p>
<button id="run">Connect, apply event, ACK</button><pre id="out">Ready</pre>
<script>
const out=document.querySelector('#out');
document.querySelector('#run').onclick=async()=>{
  out.textContent='Connecting...';
  try {
    const source=new EventSource('/sse/stream');
    source.onopen=()=>{out.textContent='SSE transport connected. Waiting for event...';};
    source.onerror=()=>{out.textContent+='\nSSE transport reconnect/error';};
    const applyEvent=async ev=>{
      source.close();
      out.textContent='Transport received: '+ev.lastEventId+'\n'+ev.data+'\nApplying to in-memory State Store...';
      const store=JSON.parse(ev.data); window.exampleState=store;
      out.textContent+='\nState Store applied revision '+store.revision+' ('+store.state+')';
      const [streamId,epoch,sequence]=ev.lastEventId.split('-');
      const ack=await fetch('/sse/ack',{method:'POST',headers:{'Content-Type':'text/plain'},
        body=[streamId,epoch,sequence].join(',')});
      out.textContent+='\nApplication ACK: HTTP '+ack.status+' '+await ack.text();
    };
    source.addEventListener('state-update',applyEvent,{once:true});
    source.addEventListener('snapshot-required',applyEvent,{once:true});
  } catch(e) { out.textContent='Failed: '+e; }
};
</script>)example";
    response.setContentType("text/html; charset=utf-8");
    response.sendText(page);
}

/**
 * Transfers the request to the SSE manager, opens a bounded client stream,
 * publishes one snapshot notice, and leaves stream lifetime to the manager.
 */
void sseStreamRoute(const RequestView& request, ResponseWriter& response, void*) {
    SseHooks hooks{admitExampleSseClient, revokeExampleSseClient, nullptr};
    SseResumeResult resume = SseResumeResult::NewStream;
    const SseManagerStatus opened = sseManager.openStream(
        request, response, &exampleSnapshotRevision, hooks, &exampleSseToken, &resume);
    if (opened != SseManagerStatus::Ok) {
        response.setStatus("503 Service Unavailable");
        response.sendText("SSE stream unavailable");
        return;
    }
    char payload[96];
    const int payloadBytes = snprintf(payload, sizeof(payload),
                                      "{\"revision\":%lu,\"state\":\"ON\"}",
                                      static_cast<unsigned long>(exampleSnapshotRevision));
    const char snapshotNotice[] = "{\"revision\":1,\"state\":\"ON\",\"resync\":true}";
    const SseEventSpec event = resume == SseResumeResult::ResyncRequired
        ? SseEventSpec{"snapshot-required", snapshotNotice, sizeof(snapshotNotice) - 1,
                       SsePriority::Critical, SseDropPolicy::NonDroppable, nullptr, nullptr, true}
        : SseEventSpec{"state-update", payload, payloadBytes > 0 ? static_cast<size_t>(payloadBytes) : 0,
                       SsePriority::Normal, SseDropPolicy::NonDroppable, nullptr, nullptr, true};
    const SsePublishResult queued = sseManager.publish(exampleSseToken, event);
    if (queued != SsePublishResult::Queued) {
        sseManager.closeClient(exampleSseToken, "example-publish-failed");
        return;
    }
}

/**
 * Parses a fixed-size ACK tuple and validates it against the active token
 * before asking the SSE manager to acknowledge the received sequence.
 */
void sseAckRoute(const RequestView& request, ResponseWriter& response, void*) {
    char value[64] = {};
    const size_t bytes = request.bodyBytes();
    if (bytes == 0 || bytes >= sizeof(value)) {
        response.setStatus("400 Bad Request"); response.sendText("expected client,stream,epoch,sequence"); return;
    }
    memcpy(value, request.body(), bytes);
    unsigned long stream = 0, epoch = 0, sequence = 0;
    char extra = '\0';
    if (sscanf(value, "%lu,%lu,%lu%c", &stream, &epoch, &sequence, &extra) != 3 ||
        exampleSseToken.clientId == 0 || stream != exampleSseToken.streamId || epoch != exampleSseToken.epoch) {
        response.setStatus("400 Bad Request"); response.sendText("invalid or stale example stream id"); return;
    }
    const SseAckResult ack = sseManager.acknowledge(exampleSseToken, static_cast<uint32_t>(sequence),
                                                    &exampleSnapshotRevision);
    if (ack != SseAckResult::Accepted) {
        response.setStatus("409 Conflict"); response.sendText("application ACK rejected"); return;
    }
    ++exampleSnapshotRevision;
    sseManager.closeClient(exampleSseToken, "example-ack-complete");
    exampleSseToken = SseClientToken{};
    response.setContentType("application/json");
    response.sendText("{\"transport_sent\":true,\"state_store_applied\":true,\"acknowledged\":true}");
}

/**
 * Returns runtime, heap, filesystem, and server state. Diagnostic-only query
 * options can trigger allocation tracing when that build flag is enabled.
 */
void healthRoute(const RequestView& request, ResponseWriter& response, void*) {
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    char allocationQuery[2] = {};
    if (request.copyQueryParameter("alloc", allocationQuery, sizeof(allocationQuery)) == Status::Ok &&
        allocationQuery[0] == '1') {
        server.traceMemoryAllocations();
        sseManager.traceMemoryAllocations();
    }
#endif
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t dmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    char body[320];
    snprintf(body, sizeof(body),
             "{\"uptime_ms\":%lu,\"free_internal_heap\":%u,\"minimum_internal_heap\":%u,"
             "\"largest_internal_block\":%u,\"free_dma_heap\":%u,\"largest_dma_block\":%u,"
             "\"free_psram\":%u,\"largest_psram_block\":%u}",
             static_cast<unsigned long>(millis()),
             static_cast<unsigned>(heap_caps_get_free_size(internalCaps)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(internalCaps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(internalCaps)),
             static_cast<unsigned>(heap_caps_get_free_size(dmaCaps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(dmaCaps)),
             static_cast<unsigned>(heap_caps_get_free_size(psramCaps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(psramCaps)));
    response.setContentType("application/json");
    response.sendText(body);
}

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
void httpServerEventHandler(void*, esp_event_base_t base, int32_t eventId, void* eventData) {
    if (base != ESP_HTTP_SERVER_EVENT) return;
    if (eventId == HTTP_SERVER_EVENT_ON_CONNECTED ||
        eventId == HTTP_SERVER_EVENT_DISCONNECTED ||
        eventId == HTTP_SERVER_EVENT_ON_HEADER) {
        const int socket = eventData == nullptr ? -1 : *static_cast<int*>(eventData);
        const char* stage = eventId == HTTP_SERVER_EVENT_ON_CONNECTED
                                ? "HTTPD_SESSION_CONNECTED_AFTER_TLS"
                                : eventId == HTTP_SERVER_EVENT_DISCONNECTED
                                      ? "HTTPD_SESSION_DISCONNECTED" : "HTTP_HEADERS_COMPLETE";
        diagnostics::trace(stage, socket);
        if (eventId == HTTP_SERVER_EVENT_ON_CONNECTED) {
            logTlsMemory("HTTPD_SESSION_CONNECTED_AFTER_TLS", socket);
        }
    } else if (eventId == HTTP_SERVER_EVENT_ERROR) {
        diagnostics::trace("HTTP_SERVER_ERROR_EVENT", -1, eventId);
        logTlsMemory("HTTP_SERVER_ERROR_EVENT", -1, eventId);
    }
}

void httpsServerEventHandler(void*, esp_event_base_t base, int32_t eventId, void* eventData) {
    if (base != ESP_HTTPS_SERVER_EVENT) return;
    if (eventId == HTTPS_SERVER_EVENT_ERROR && eventData != nullptr) {
        const esp_https_server_last_error_t* error =
            static_cast<const esp_https_server_last_error_t*>(eventData);
        char detail[96];
        snprintf(detail, sizeof(detail), "esp_tls_error_code=%d flags=0x%x (%s)",
                 error->esp_tls_error_code, error->esp_tls_flags,
                 esp_err_to_name(error->last_error));
        diagnostics::trace("HTTPS_TLS_ERROR_FD_UNKNOWN", -1, error->last_error,
                           0, static_cast<uint32_t>(error->esp_tls_flags), detail);
        logTlsMemory("HTTPS_TLS_ERROR_FD_UNKNOWN", -1, error->last_error);
    } else if (eventId == HTTPS_SERVER_EVENT_ON_CONNECTED) {
        /**
         * The HTTPS event carries no socket fd. The following HTTPD connected
         * event includes it and is emitted only after TLS session creation succeeds.
         */
        diagnostics::trace("TLS_HANDSHAKE_SUCCESS_FD_UNKNOWN", -1);
        logTlsMemory("TLS_HANDSHAKE_SUCCESS_FD_UNKNOWN");
    } else if (eventId == HTTPS_SERVER_EVENT_DISCONNECTED) {
        diagnostics::trace("HTTPS_DISCONNECTED_FD_UNKNOWN", -1);
    }
}

void registerDiagnosticEvents() {
    const esp_err_t httpResult = esp_event_handler_register(
        ESP_HTTP_SERVER_EVENT, ESP_EVENT_ANY_ID, httpServerEventHandler, nullptr);
    const esp_err_t httpsResult = esp_event_handler_register(
        ESP_HTTPS_SERVER_EVENT, ESP_EVENT_ANY_ID, httpsServerEventHandler, nullptr);
    Serial.printf("ASYNC_HTTPS_DIAG event_registration http=%s https=%s\n",
                  esp_err_to_name(httpResult), esp_err_to_name(httpsResult));
#if defined(CONFIG_LOG_MAXIMUM_LEVEL) && CONFIG_LOG_MAXIMUM_LEVEL < 4
    Serial.printf("ASYNC_HTTPS_DIAG core_debug_trace=unavailable compiled_log_max=%d "
                  "reason=TCP_accept_and_TLS_begin_have_no_public_pre_handshake_event\n",
                  CONFIG_LOG_MAXIMUM_LEVEL);
#endif
}
#endif
/**
 * Serves files below /assets from LittleFS using bounded streaming and MIME
 * detection; the handler does not load the whole file into RAM.
 */
void staticAssetRoute(const RequestView& request, ResponseWriter& response, void*) {
    if (!filesystemReady) {
        response.setStatus("503 Service Unavailable");
        response.sendText("LittleFS is not mounted");
        return;
    }
    serveStaticFile(request, response, LittleFS, assetStaticOptions);
}

/**
 * Optional SPA navigation fallback. Unknown extensionless routes receive the
 * index document, while asset paths continue to use the explicit 404 route.
 */
void spaFallbackRoute(const RequestView& request, ResponseWriter& response, void*) {
    if (!filesystemReady) {
        response.setStatus("503 Service Unavailable");
        response.sendText("LittleFS is not mounted");
        return;
    }
    serveStaticFile(request, response, LittleFS, webStaticOptions);
}

// Explicitly reports that the demonstration has no application-specific API.
void missingApiRoute(const RequestView&, ResponseWriter& response, void*) {
    response.setStatus("404 Not Found");
    response.setContentType("application/json; charset=utf-8");
    response.setHeader("Cache-Control", "no-store");
    response.sendText("{\"error\":\"demonstration has no application-specific API\"}");
}

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
void memoryAllocatorFailureRoute(const RequestView& request, ResponseWriter& response, void*) {
    char queryValue[16] = {};
    memory::failNextPsramAllocation();
    const Status queryStatus = request.copyQueryParameter("probe", queryValue, sizeof(queryValue));
    memory::failNextPsramAllocation();
    void* psram = memory::allocatePsram(64);
    void* internal = memory::allocateInternal(64);
    memory::overridePsramAvailableForTest(false);
    void* unavailablePsram = memory::allocatePsram(64);
    memory::clearPsramAvailableOverrideForTest();
    const bool passed = queryStatus == Status::NoMemory && psram == nullptr &&
                        unavailablePsram == nullptr && internal != nullptr;
    memory::releasePsram(psram);
    memory::releasePsram(unavailablePsram);
    memory::releaseInternal(internal);
    response.setStatus(passed ? "200 OK" : "500 Internal Server Error");
    response.setContentType("application/json");
    response.sendText(passed ? "{\"psram_failure\":\"NoMemory\",\"psram_unavailable\":\"NoMemory\",\"internal_fallback\":false,\"query_failure\":\"NoMemory\"}"
                             : "{\"psram_failure_test\":\"FAIL\"}");
}

void armRequestContextFailureRoute(const RequestView&, ResponseWriter& response, void*) {
    memory::failNextRequestContextAllocation();
    response.setContentType("text/plain");
    response.sendText("next RequestContext PSRAM allocation will fail");
}

void partialRestartFailureRoute(const RequestView&, ResponseWriter& response, void*) {
    partialRestartTestRequested.store(true, std::memory_order_release);
    response.setStatus("202 Accepted");
    response.setContentType("text/plain");
    response.sendText("partial worker-start failure test scheduled");
}

void sseStopTestRoute(const RequestView&, ResponseWriter& response, void*) {
    sseStopTestRequested.store(true, std::memory_order_release);
    response.setStatus("202 Accepted");
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("SSE manager stop scheduled for stack and cleanup diagnostics");
}

void sseStopReentryTestRoute(const RequestView&, ResponseWriter& response, void*) {
    sseReentryProbePassed.store(false, std::memory_order_release);
    sseReentryTestComplete.store(false, std::memory_order_release);
    sseReentryProbeEnabled.store(true, std::memory_order_release);
    sseStopReentryTestRequested.store(true, std::memory_order_release);
    response.setStatus("202 Accepted");
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("SSE stop/revoke callback re-entry and restart scheduled");
}

void sseReentryStatusRoute(const RequestView&, ResponseWriter& response, void*) {
    const bool complete = sseReentryTestComplete.load(std::memory_order_acquire);
    const bool passed = sseReentryProbePassed.load(std::memory_order_acquire);
    if (!complete) response.setStatus("202 Accepted");
    else if (!passed || !server.isRunning()) response.setStatus("500 Internal Server Error");
    response.setContentType("application/json; charset=utf-8");
    response.sendText(complete && passed && server.isRunning()
        ? "{\"callback_reentry\":\"PASS\",\"core_running\":true,\"sse_restarted\":true}"
        : (complete ? "{\"callback_reentry\":\"FAIL\"}" : "{\"callback_reentry\":\"PENDING\"}"));
}

void sseBeginFailureTestRoute(const RequestView&, ResponseWriter& response, void*) {
    sseBeginFailureTestRequested.store(true, std::memory_order_release);
    response.setStatus("202 Accepted");
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("SSE initialization failure test scheduled");
}

void coreStopWithSseTestRoute(const RequestView&, ResponseWriter& response, void*) {
    coreStopSseTestRequested.store(true, std::memory_order_release);
    response.setStatus("202 Accepted");
    response.setContentType("text/plain; charset=utf-8");
    response.sendText("Core stop/SSE lease test scheduled");
}

void directFileMemoryTestRoute(const RequestView&, ResponseWriter& response, void*) {
    if (!filesystemReady) {
        response.setStatus("503 Service Unavailable");
        response.sendText("LittleFS is not mounted");
        return;
    }
    streamFile(response, LittleFS, "/www/index.html",
                   "text/html; charset=utf-8", 1024);
}


#endif

}  // namespace

/**
 * Startup is ordered deliberately: diagnostics/TLS allocator first, then Wi-Fi,
 * filesystem, mDNS, SSE manager, HTTPS configuration, routes, and server begin.
 */
void setup() {
    Serial.begin(115200);
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    Serial.printf("ASYNC_HTTPS_SSE_OBJECT object_bytes=%u config_bytes=%u lifecycle_mutex_storage_bytes=%u\n",
                  static_cast<unsigned>(sizeof(sseManager)),
                  static_cast<unsigned>(sizeof(exampleSseConfig)),
                  static_cast<unsigned>(sizeof(StaticSemaphore_t)));
    logLifecycleHeap("sse_object_constructed_not_begun");
#endif
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
        Serial.println("PSRAM is required by this example; server remains stopped");
        return;
    }
    const Status tlsAllocatorStatus = AsyncHttpsServer::installMbedTlsPsramAllocator();
    if (tlsAllocatorStatus != Status::Ok) {
        Serial.printf("ASYNC_HTTPS_TLS_ALLOCATOR init=failed status=%u; server remains stopped\n",
                      static_cast<unsigned>(tlsAllocatorStatus));
        return;
    }
    Serial.println("ASYNC_HTTPS_TLS_ALLOCATOR mode=psram-only fallback=disabled");
    const esp_err_t heapHookResult = heap_caps_register_failed_alloc_callback(heapAllocationFailed);
    Serial.printf("ASYNC_HTTPS_DIAG alloc_failure_hook=%s\n", esp_err_to_name(heapHookResult));
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    Serial.println("ASYNC_HTTPS_DIAG diagnostics=enabled");
#endif
    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP("AsyncHttpsDiagnostics", "async-https-test")) {
        Serial.println("Test access point failed; server remains stopped");
        return;
    }
    Serial.printf("Test access point ready, IP=%s\n", WiFi.softAPIP().toString().c_str());
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    registerDiagnosticEvents();
#endif
    if (MDNS.begin("asynchttps")) {
        MDNS.addService("https", "tcp", 443);
        Serial.println("mDNS ready: https://asynchttps.local/");
    } else {
        Serial.println("mDNS start failed; use the IP printed above");
    }
    filesystemReady = LittleFS.begin(false);

    /**
     * Example-specific bounds. Production capacities remain a target-measurement and
     * No supported maximum-client claim is made; callers must provide every capacity explicitly.
     */
    exampleSseConfig.maxClients = 1;
    exampleSseConfig.maxEventsPerClient = 8;
    exampleSseConfig.maxQueuedBytesPerClient = 4096;
    exampleSseConfig.maxEventBytes = 512;
    exampleSseConfig.applicationAckEnabled = true;
    exampleSseConfig.acknowledgementTimeoutMs = 5000;
    exampleSseConfig.resyncGraceMs = 2000;
    exampleSseConfig.heartbeatIntervalMs = 1000;
    exampleSseConfig.servicePollMs = 10;
    exampleSseConfig.workerStackBytes = 4096;
    exampleSseConfig.workerPriority = 4;
    exampleSseConfig.workerCore = tskNO_AFFINITY;
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    logLifecycleHeap("before_sse_begin");
#endif
    const SseManagerStatus sseStatus = sseManager.begin(exampleSseConfig);
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    logLifecycleHeap("after_sse_begin_before_core_start");
#endif
    Serial.printf("ASYNC_HTTPS_SSE manager_begin=%u example_client_capacity=%u\n",
                  static_cast<unsigned>(sseStatus), static_cast<unsigned>(exampleSseConfig.maxClients));
    if (sseStatus != SseManagerStatus::Ok) return;

    webStaticOptions.urlPrefix = "/";
    webStaticOptions.filesystemRoot = "/www";
    webStaticOptions.defaultDocument = "index.html";
    webStaticOptions.cacheControl = "no-cache";
    webStaticOptions.chunkBytes = 2048;
    webStaticOptions.servePrecompressedGzip = true;
    webStaticOptions.spaFallback = true;
    webStaticOptions.validator = StaticFileValidator::FileMetadata;

    assetStaticOptions = webStaticOptions;
    assetStaticOptions.urlPrefix = "/assets";
    assetStaticOptions.filesystemRoot = "/assets";
    assetStaticOptions.defaultDocument = nullptr;
    assetStaticOptions.cacheControl = "public, max-age=3600";
    assetStaticOptions.spaFallback = false;

    ServerConfig config;
    config.certificatePem = kTestCertificate;
    config.certificatePemBytes = sizeof(kTestCertificate);
    config.privateKeyPem = kTestPrivateKey;
    config.privateKeyPemBytes = sizeof(kTestPrivateKey);
    config.port = 443;
    /**
     * max_open_sockets counts client sessions; HTTPD needs three additional
     * LWIP sockets. This test setting uses 11 of CONFIG_LWIP_MAX_SOCKETS=16
     * before sockets used by other modules, and TLS RAM still needs measurement.
     */
    config.maxOpenSockets = 8;
    config.workerCount = 2;
    config.queueDepth = 4;
    config.maxRoutes = kExampleRouteCapacity;
    config.workerStackBytes = 6144;
    config.maxRequestBodyBytes = 1024;
    config.maxResponseBytes = 131072;

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    memory::failPsramAllocationAfter(1);
    serverStartStatus = server.configure(config);
    Serial.printf("ASYNC_HTTPS_MEMORY_TEST configure_route_table_failure=%s status=%u\n",
                  serverStartStatus.load() == Status::NoMemory ? "PASS" : "FAIL",
                  static_cast<unsigned>(serverStartStatus.load()));
    if (serverStartStatus.load() != Status::NoMemory) return;
#endif
    serverStartStatus = server.configure(config);
    if (serverStartStatus.load() != Status::Ok) {
        Serial.printf("ASYNC_HTTPS configure failed status=%u\n", static_cast<unsigned>(serverStartStatus.load()));
        return;
    }

    const RouteConfig routes[] = {
        {HTTP_GET, "/", 0, nullptr, rootRoute, nullptr},
        {HTTP_GET, "/bench", 0, nullptr, benchmarkRoute, nullptr},
        {HTTP_GET, "/quick", 0, nullptr, quickRoute, nullptr},
        {HTTP_GET, "/delayed", 0, nullptr, delayedRoute, nullptr},
        {HTTP_GET, "/compile-probe", 0, nullptr, probeRoute, nullptr},
        {HTTP_POST, "/echo", 1024, validateBodyChunk, echoRoute, nullptr},
        {HTTP_GET, "/query", 0, nullptr, queryRoute, nullptr},
        {HTTP_GET, "/json/stream", 0, nullptr, streamedJsonRoute, nullptr},
        {HTTP_GET, "/sse-demo", 0, nullptr, sseDemoPageRoute, nullptr},
        {HTTP_GET, "/sse/stream", 0, nullptr, sseStreamRoute, nullptr},
        {HTTP_POST, "/sse/ack", 64, validateBodyChunk, sseAckRoute, nullptr},
        {HTTP_GET, "/assets/*", 0, nullptr, staticAssetRoute, nullptr},
        {HTTP_HEAD, "/assets/*", 0, nullptr, staticAssetRoute, nullptr},
        {HTTP_GET, "/health", 0, nullptr, healthRoute, nullptr},
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
        {HTTP_GET, "/memory-test/allocator", 0, nullptr, memoryAllocatorFailureRoute, nullptr},
        {HTTP_GET, "/memory-test/arm-context-fail", 0, nullptr, armRequestContextFailureRoute, nullptr},
        {HTTP_GET, "/memory-test/partial-worker-restart", 0, nullptr, partialRestartFailureRoute, nullptr},
        {HTTP_GET, "/memory-test/sse-stop", 0, nullptr, sseStopTestRoute, nullptr},
        {HTTP_GET, "/memory-test/sse-stop-reentry", 0, nullptr, sseStopReentryTestRoute, nullptr},
        {HTTP_GET, "/memory-test/sse-reentry-status", 0, nullptr, sseReentryStatusRoute, nullptr},
        {HTTP_GET, "/memory-test/sse-begin-failure", 0, nullptr, sseBeginFailureTestRoute, nullptr},
        {HTTP_GET, "/memory-test/core-stop-with-sse", 0, nullptr, coreStopWithSseTestRoute, nullptr},
        {HTTP_GET, "/memory-test/file-direct", 0, nullptr, directFileMemoryTestRoute, nullptr},
#endif
        {HTTP_GET, "/api/*", 0, nullptr, missingApiRoute, nullptr},
        {HTTP_GET, "/*", 0, nullptr, spaFallbackRoute, nullptr},
        {HTTP_HEAD, "/*", 0, nullptr, spaFallbackRoute, nullptr},
    };
    static_assert(sizeof(routes) / sizeof(routes[0]) == kExampleRouteCapacity,
                  "Update kExampleRouteCapacity when the example route table changes.");
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
        if (i == 0) {
            memory::failNextPsramAllocation();
            const Status injected = server.addRoute(routes[i]);
            Serial.printf("ASYNC_HTTPS_MEMORY_TEST route_uri_failure=%s status=%u\n",
                          injected == Status::NoMemory ? "PASS" : "FAIL",
                          static_cast<unsigned>(injected));
            if (injected != Status::NoMemory) return;
        }
#endif
        serverStartStatus = server.addRoute(routes[i]);
        if (serverStartStatus.load() != Status::Ok) {
            Serial.printf("ASYNC_HTTPS route registration failed index=%u status=%u\n",
                          static_cast<unsigned>(i), static_cast<unsigned>(serverStartStatus.load()));
            return;
        }
    }
    serverStartStatus = server.begin();
    Serial.printf("AsyncHttpsServer begin status=%u URL=https://asynchttps.local/\n",
                  static_cast<unsigned>(serverStartStatus.load()));
    logTlsMemory("SERVER_READY");
}

/**
 * The Arduino loop drives optional failure/re-entry probes and periodically
 * snapshots diagnostics. Network work itself runs on the library workers.
 */
void loop() {
    reportHeapAllocationFailures();
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    if (partialRestartTestRequested.exchange(false, std::memory_order_acq_rel)) {
        const Status stopped = server.stop(5000);
        memory::failInternalAllocationAfter(2);
        const Status injectedStart = stopped == Status::Ok ? server.begin() : stopped;
        memory::failInternalAllocationAfter(-1);
        const Status restarted = injectedStart == Status::NoMemory ? server.begin() : injectedStart;
        Serial.printf("ASYNC_HTTPS_MEMORY_TEST partial_start_failure=%s stop=%u injected=%u restart=%u running=%u\n",
                      stopped == Status::Ok && injectedStart == Status::NoMemory &&
                              restarted == Status::Ok ? "PASS" : "FAIL",
                      static_cast<unsigned>(stopped), static_cast<unsigned>(injectedStart),
                      static_cast<unsigned>(restarted), server.isRunning() ? 1U : 0U);
    }
    if (sseStopTestRequested.exchange(false, std::memory_order_acq_rel)) {
        const SseManagerStatus stopped = sseManager.stop();
        Serial.printf("ASYNC_HTTPS_MEMORY_TEST sse_manager_stop=%s status=%u\n",
                      stopped == SseManagerStatus::Ok ? "PASS" : "FAIL",
                      static_cast<unsigned>(stopped));
    }
    if (sseStopReentryTestRequested.exchange(false, std::memory_order_acq_rel)) {
        const SseManagerStatus stopped = sseManager.stop();
        const bool callbackPassed = sseReentryProbePassed.load(std::memory_order_acquire);
        const SseManagerStatus restarted = stopped == SseManagerStatus::Ok
            ? sseManager.begin(exampleSseConfig) : SseManagerStatus::InvalidState;
        const bool passed = stopped == SseManagerStatus::Ok && callbackPassed &&
                            restarted == SseManagerStatus::Ok && server.isRunning();
        Serial.printf("ASYNC_HTTPS_TARGET_REENTRY lifecycle=%s stop=%u callback=%u restart=%u core_running=%u\n",
                      passed ? "PASS" : "FAIL", static_cast<unsigned>(stopped),
                      callbackPassed ? 1U : 0U, static_cast<unsigned>(restarted),
                      server.isRunning() ? 1U : 0U);
        sseReentryTestComplete.store(true, std::memory_order_release);
    }
    if (sseBeginFailureTestRequested.exchange(false, std::memory_order_acq_rel)) {
        const SseManagerStatus stopped = sseManager.stop();
        memory::failNextPsramAllocation();
        const SseManagerStatus injected = stopped == SseManagerStatus::Ok
            ? sseManager.begin(exampleSseConfig) : stopped;
        memory::failPsramAllocationAfter(-1);
        const SseManagerStatus restarted = injected == SseManagerStatus::NoMemory
            ? sseManager.begin(exampleSseConfig) : SseManagerStatus::InvalidState;
        Serial.printf("ASYNC_HTTPS_MODULAR sse_init_failure=%s stop=%u injected=%u restart=%u core_running=%u\n",
                      stopped == SseManagerStatus::Ok && injected == SseManagerStatus::NoMemory &&
                              restarted == SseManagerStatus::Ok && server.isRunning() ? "PASS" : "FAIL",
                      static_cast<unsigned>(stopped), static_cast<unsigned>(injected),
                      static_cast<unsigned>(restarted), server.isRunning() ? 1U : 0U);
    }
    if (coreStopSseTestRequested.exchange(false, std::memory_order_acq_rel)) {
        logLifecycleHeap("before_core_stop_with_active_sse");
        const Status activeCoreStop = server.stop(5000);
        logLifecycleHeap("after_core_stop_rejected_active_lease");
        const SseManagerStatus sseStopped = sseManager.stop();
        logLifecycleHeap("after_sse_stop_core_still_running");
        const Status coreStopped = server.stop(5000);
        logLifecycleHeap("after_core_stop_sse_already_stopped");
        const Status coreRestarted = coreStopped == Status::Ok ? server.begin() : coreStopped;
        logLifecycleHeap("after_core_restart_before_sse_restart");
        const SseManagerStatus sseRestarted = coreRestarted == Status::Ok
            ? sseManager.begin(exampleSseConfig) : SseManagerStatus::InvalidState;
        logLifecycleHeap("after_sse_restart");
        const bool passed = activeCoreStop == Status::InvalidState &&
                            sseStopped == SseManagerStatus::Ok && coreStopped == Status::Ok &&
                            coreRestarted == Status::Ok && sseRestarted == SseManagerStatus::Ok;
        serverStartStatus.store(coreRestarted, std::memory_order_release);
        Serial.printf("ASYNC_HTTPS_LIFECYCLE core_stop_with_sse=%s active_stop=%u sse_stop=%u core_stop=%u core_restart=%u sse_restart=%u\n",
                      passed ? "PASS" : "FAIL", static_cast<unsigned>(activeCoreStop),
                      static_cast<unsigned>(sseStopped), static_cast<unsigned>(coreStopped),
                      static_cast<unsigned>(coreRestarted), static_cast<unsigned>(sseRestarted));
    }
#endif
    static uint32_t lastDiagnosticMs = 0;
    const uint32_t now = millis();
    if (static_cast<uint32_t>(now - lastDiagnosticMs) >= 5000 || lastDiagnosticMs == 0) {
        lastDiagnosticMs = now;
        const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        const uint32_t dmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
        const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        Serial.printf("ASYNC_HTTPS_RUNTIME uptime_ms=%lu wifi=%d ip=%s fs=%d server=%d begin=%u error=%u "
                      "free_int=%u min_int=%u largest_int=%u free_dma=%u largest_dma=%u "
                      "free_psram=%u largest_psram=%u\n",
                      static_cast<unsigned long>(now), static_cast<int>(WiFi.status()),
                      WiFi.localIP().toString().c_str(), filesystemReady ? 1 : 0,
                      server.isRunning() ? 1 : 0, static_cast<unsigned>(serverStartStatus.load()),
                      static_cast<unsigned>(server.lastError()),
                      static_cast<unsigned>(heap_caps_get_free_size(internalCaps)),
                      static_cast<unsigned>(heap_caps_get_minimum_free_size(internalCaps)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(internalCaps)),
                      static_cast<unsigned>(heap_caps_get_free_size(dmaCaps)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(dmaCaps)),
                      static_cast<unsigned>(heap_caps_get_free_size(psramCaps)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(psramCaps)));
    }
    delay(50);
}
