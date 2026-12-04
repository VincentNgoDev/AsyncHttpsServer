/**
 * This sketch starts a local test access point, installs the bounded HTTPS configuration, registers one GET route, and starts the server. The route checks content-type and response-send results; failures abort the response.
 */
#include <http_parser.h>
#include <AsyncHttpsServer.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;

/**
 * Handles the single GET route by sending a small plain-text body. Any response setup or write failure aborts the response.
 */
void rootRoute(const async_https::RequestView&, async_https::ResponseWriter& response, void*) {
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText("Hello from AsyncHttpsServer") != async_https::Status::Ok) {
        response.abort();
    }
}
}

/**
 * Starts serial diagnostics and the isolated test AP, configures HTTPS, registers GET /, and starts the listener. Each registration/start result is checked before continuing.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsBasic")) return;
    async_https::ServerConfig config;
    if (!configureExampleServer(server, config)) return;
    async_https::RouteConfig route;
    route.method = HTTP_GET;
    route.uri = "/";
    route.callback = rootRoute;
    async_https::Status status = server.addRoute(route);
    if (status != async_https::Status::Ok) { reportExampleStatus("Add GET /", status); return; }
    status = server.begin();
    if (status != async_https::Status::Ok) reportExampleStatus("Server begin", status);
}

void loop() {}