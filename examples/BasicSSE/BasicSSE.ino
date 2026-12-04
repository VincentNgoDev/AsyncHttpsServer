/**
 * This sketch starts one bounded SSE client slot and serves a page that receives a single greeting event. It handles stream admission, publication failures, and server startup failures.
 */
#include <http_parser.h>
#include <AsyncHttpsSse.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;
async_https::AsyncHttpsSse sse;
async_https::SseClientToken clientToken{};

bool admitClient(const async_https::SseClientInfo&, void*) { return true; }
void revokeClient(const async_https::SseClientInfo&, const char*, void*) {}

/**
 * Serves a small browser page that opens EventSource and displays the greeting event.
 */
void pageRoute(const async_https::RequestView&, async_https::ResponseWriter& response, void*) {
    static const char page[] = "<!doctype html><meta charset=utf-8><title>Basic SSE</title>"
        "<h1>Basic SSE</h1><button onclick=connect()>Connect</button><pre id=o>Idle</pre>"
        "<script>function connect(){const e=new EventSource('/events');"
        "e.addEventListener('greeting',x=>document.querySelector('#o').textContent=x.data);}</script>";
    if (response.setContentType("text/html; charset=utf-8") != async_https::Status::Ok ||
        response.sendText(page) != async_https::Status::Ok) response.abort();
}

/**
 * Transfers the request to the SSE manager, opens its bounded stream, and publishes one best-effort event; failure revokes the client.
 */
void eventRoute(const async_https::RequestView& request, async_https::ResponseWriter& response, void*) {
    async_https::SseHooks hooks{admitClient, revokeClient, nullptr};
    const auto opened = sse.openStream(request, response, nullptr, hooks, &clientToken);
    if (opened != async_https::SseManagerStatus::Ok) {
        response.setStatus("503 Service Unavailable"); response.sendText("SSE stream unavailable"); return;
    }
    static const char payload[] = "Hello from the BasicSSE example";
    const async_https::SseEventSpec event{"greeting", payload, sizeof(payload) - 1,
        async_https::SsePriority::Normal, async_https::SseDropPolicy::Droppable,
        nullptr, nullptr, false};
    const auto result = sse.publish(clientToken, event);
    if (result != async_https::SsePublishResult::Queued &&
        result != async_https::SsePublishResult::Coalesced) sse.closeClient(clientToken, "example-publish-failed");
}
}

/**
 * Starts the bounded SSE sender before registering the page and event routes. Failure stops SSE so no background task is leaked.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsBasicSSE")) return;
    async_https::ServerConfig config;
    if (!configureExampleServer(server, config)) return;
    if (!beginExampleSse(sse)) return;
    async_https::RouteConfig page;
    page.method = HTTP_GET; page.uri = "/"; page.callback = pageRoute;
    async_https::RouteConfig events;
    events.method = HTTP_GET; events.uri = "/events"; events.callback = eventRoute;
    if (server.addRoute(page) != async_https::Status::Ok ||
        server.addRoute(events) != async_https::Status::Ok) {
        sse.stop(); Serial.println("Route registration failed; server remains stopped"); return;
    }
    const auto status = server.begin();
    if (status != async_https::Status::Ok) { sse.stop(); reportExampleStatus("Server begin", status); }
}

void loop() {}