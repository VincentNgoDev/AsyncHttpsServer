/**
 * This sketch accepts a POST body up to the route limit. Each body chunk is validated before the final route callback reports the received byte count.
 */
#include <http_parser.h>
#include <AsyncHttpsServer.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;

/**
 * Validates each incoming body chunk before the route callback runs; empty or null chunks are rejected.
 */
async_https::Status validateChunk(const uint8_t* data, size_t bytes, size_t, bool, void*) {
    return data != nullptr && bytes != 0 ? async_https::Status::Ok : async_https::Status::InvalidArgument;
}

/**
 * Reports the bounded body length after all accepted chunks have arrived and aborts if the response cannot be sent.
 */
void bodyRoute(const async_https::RequestView& request, async_https::ResponseWriter& response, void*) {
    char result[64];
    snprintf(result, sizeof(result), "Received %u request-body bytes", static_cast<unsigned>(request.bodyBytes()));
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText(result) != async_https::Status::Ok) response.abort();
}
}

/**
 * Registers POST /body with a 1024-byte route limit and a per-chunk validator, then starts HTTPS only after setup succeeds.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsBody")) return;
    async_https::ServerConfig config;
    if (!configureExampleServer(server, config)) return;
    async_https::RouteConfig route;
    route.method = HTTP_POST; route.uri = "/body"; route.maxBodyBytes = 1024;
    route.bodyChunkCallback = validateChunk; route.callback = bodyRoute;
    async_https::Status status = server.addRoute(route);
    if (status != async_https::Status::Ok) { reportExampleStatus("Add POST /body", status); return; }
    status = server.begin();
    if (status != async_https::Status::Ok) reportExampleStatus("Server begin", status);
}

void loop() {}