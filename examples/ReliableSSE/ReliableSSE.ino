/**
 * This sketch demonstrates an application-owned SSE ACK flow. It checks the active stream token, reports stale/invalid ACKs, acknowledges one event, and closes the stream after success.
 */
#include <http_parser.h>
#include <AsyncHttpsSse.h>
#include <string.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;
async_https::AsyncHttpsSse sse;
async_https::SseClientToken activeToken{};
uint32_t snapshotRevision = 1;

bool admitClient(const async_https::SseClientInfo&, void*) { return true; }
void revokeClient(const async_https::SseClientInfo&, const char* reason, void*) {
    Serial.printf("SSE client revoked: %s\n", reason == nullptr ? "unspecified" : reason);
}

/**
 * Waits for one named SSE event, applies its payload in the browser, and posts the stream token and sequence as an application ACK.
 */
void pageRoute(const async_https::RequestView&, async_https::ResponseWriter& response, void*) {
    static const char page[] = R"PAGE(<!doctype html><meta charset="utf-8"><title>Reliable SSE</title>
<h1>Reliable SSE</h1><button id="connect">Connect and apply one event</button><pre id="out">Idle</pre>
<script>
const out=document.querySelector('#out');
document.querySelector('#connect').onclick=()=>{
  const stream=new EventSource('/events');
  const apply=async event=>{
    out.textContent='Received: '+event.data;
    const [streamId,epoch,sequence]=event.lastEventId.split('-');
    const ack=await fetch('/ack',{method:'POST',headers:{'Content-Type':'text/plain'},body=[streamId,epoch,sequence].join(',')});
    out.textContent+='\nApplication ACK: HTTP '+ack.status+' '+await ack.text();
    stream.close();
  };
  stream.addEventListener('state-update',apply,{once:true});
  stream.addEventListener('snapshot-required',apply,{once:true});
  stream.onerror=()=>{out.textContent='Stream closed or reconnecting';};
};
</script>)PAGE";
    if (response.setContentType("text/html; charset=utf-8") != async_https::Status::Ok ||
        response.sendText(page) != async_https::Status::Ok) response.abort();
}

/**
 * Opens a stream, chooses an event or resynchronization snapshot, and revokes the token if queue admission fails.
 */
void eventsRoute(const async_https::RequestView& request, async_https::ResponseWriter& response, void*) {
    async_https::SseHooks hooks{admitClient, revokeClient, nullptr};
    async_https::SseResumeResult resume = async_https::SseResumeResult::NewStream;
    const auto opened = sse.openStream(request, response, &snapshotRevision, hooks, &activeToken, &resume);
    if (opened != async_https::SseManagerStatus::Ok) {
        response.setStatus("503 Service Unavailable"); response.sendText("SSE stream unavailable"); return;
    }
    char payload[80];
    const int length = snprintf(payload, sizeof(payload), "{\"revision\":%lu,\"state\":\"ready\"}",
                                static_cast<unsigned long>(snapshotRevision));
    static const char snapshot[] = "{\"revision\":1,\"state\":\"resync-required\"}";
    const bool resync = resume == async_https::SseResumeResult::ResyncRequired;
    const char* body = resync ? snapshot : payload;
    const size_t bytes = resync ? sizeof(snapshot) - 1 : (length > 0 ? static_cast<size_t>(length) : 0);
    const async_https::SseEventSpec event{resync ? "snapshot-required" : "state-update", body, bytes,
        async_https::SsePriority::Normal, async_https::SseDropPolicy::NonDroppable,
        nullptr, nullptr, true};
    const auto queued = sse.publish(activeToken, event);
    if (queued != async_https::SsePublishResult::Queued) sse.closeClient(activeToken, "publish-failed");
}

/**
 * Validates the active client/stream/epoch tuple, accepts only the acknowledged sequence, and closes the stream after success.
 */
void ackRoute(const async_https::RequestView& request, async_https::ResponseWriter& response, void*) {
    char value[64]{};
    const size_t bytes = request.bodyBytes();
    if (bytes == 0 || bytes >= sizeof(value)) {
        response.setStatus("400 Bad Request"); response.sendText("Expected stream,epoch,sequence"); return;
    }
    memcpy(value, request.body(), bytes);
    unsigned long stream = 0, epoch = 0, sequence = 0; char extra = '\0';
    if (sscanf(value, "%lu,%lu,%lu%c", &stream, &epoch, &sequence, &extra) != 3 ||
        activeToken.clientId == 0 || stream != activeToken.streamId || epoch != activeToken.epoch) {
        response.setStatus("400 Bad Request"); response.sendText("Invalid or stale stream token"); return;
    }
    const auto ack = sse.acknowledge(activeToken, static_cast<uint32_t>(sequence), &snapshotRevision);
    if (ack != async_https::SseAckResult::Accepted) {
        response.setStatus("409 Conflict"); response.sendText("Application ACK rejected"); return;
    }
    ++snapshotRevision;
    sse.closeClient(activeToken, "acknowledged");
    activeToken = {};
    response.setContentType("application/json");
    response.sendText("{\"transport_received\":true,\"application_acknowledged\":true}");
}
}

/**
 * Configures the required queue and ACK bounds, registers all routes, and stops the SSE manager if route or server startup fails.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsReliableSSE")) return;
    async_https::ServerConfig serverConfig;
    if (!configureExampleServer(server, serverConfig)) return;
    async_https::SseConfig sseConfig;
    sseConfig.maxClients = 1; sseConfig.maxEventsPerClient = 8;
    sseConfig.maxQueuedBytesPerClient = 4096; sseConfig.maxEventBytes = 512;
    sseConfig.applicationAckEnabled = true; sseConfig.acknowledgementTimeoutMs = 5000;
    sseConfig.resyncGraceMs = 2000; sseConfig.heartbeatIntervalMs = 15000;
    sseConfig.servicePollMs = 10; sseConfig.workerStackBytes = 4096;
    sseConfig.workerPriority = 4; sseConfig.workerCore = tskNO_AFFINITY;
    if (sse.begin(sseConfig) != async_https::SseManagerStatus::Ok) return;
    async_https::RouteConfig page; page.method = HTTP_GET; page.uri = "/"; page.callback = pageRoute;
    async_https::RouteConfig events; events.method = HTTP_GET; events.uri = "/events"; events.callback = eventsRoute;
    async_https::RouteConfig ack; ack.method = HTTP_POST; ack.uri = "/ack"; ack.maxBodyBytes = 63; ack.callback = ackRoute;
    if (server.addRoute(page) != async_https::Status::Ok ||
        server.addRoute(events) != async_https::Status::Ok ||
        server.addRoute(ack) != async_https::Status::Ok) {
        sse.stop(); Serial.println("Route registration failed; server remains stopped"); return;
    }
    const auto status = server.begin();
    if (status != async_https::Status::Ok) { sse.stop(); reportExampleStatus("Server begin", status); }
}

void loop() {}