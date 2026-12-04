/**
 * This sketch pins HTTP workers to core 0 and serves a route confirming the requested setting. The response deliberately explains that configuration alone does not measure runtime task affinity.
 */
#include <http_parser.h>
#include <AsyncHttpsServer.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;
/**
 * Reports the requested worker core setting without claiming that the task was observed on that core.
 */
void affinityRoute(const async_https::RequestView&, async_https::ResponseWriter& response, void*) {
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText("HTTP worker affinity was configured for core 0") != async_https::Status::Ok) response.abort();
}
}

/**
 * Pins HTTP workers to core 0, registers the confirmation route, and starts the server after checking configuration results.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsCore0")) return;
    async_https::ServerConfig config;
    config.workerCore = 0;
    if (!configureExampleServer(server, config)) return;
    async_https::RouteConfig route;
    route.method = HTTP_GET; route.uri = "/affinity"; route.callback = affinityRoute;
    if (server.addRoute(route) != async_https::Status::Ok) { Serial.println("Route registration failed"); return; }
    const async_https::Status status = server.begin();
    if (status != async_https::Status::Ok) reportExampleStatus("Server begin", status);
    else Serial.println("Requested HTTP worker affinity: core 0. This does not measure runtime affinity.");
}

void loop() {}