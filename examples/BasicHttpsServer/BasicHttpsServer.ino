/**
 * This sketch starts a local test access point, installs the bounded HTTPS configuration, registers one GET route, and starts the server. The route checks content-type and response-send results; failures abort the response.
 */
#include <http_parser.h>
#include <AsyncHttpsServer.h>
#include <stdio.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;

/**
 * Handles the single GET route by sending a small plain-text body. Any response setup or write failure aborts the response.
 */
void rootRoute(const async_https::RequestView& request, async_https::ResponseWriter& response, void*) {
    char remoteAddress[46] = {};
    char localAddress[46] = {};
    char body[112] = {};
    if (request.copyRemoteAddress(remoteAddress, sizeof(remoteAddress)) != async_https::Status::Ok ||
        request.copyLocalAddress(localAddress, sizeof(localAddress)) != async_https::Status::Ok) {
        response.abort();
        return;
    }
    snprintf(body, sizeof(body), "remote=%s local=%s", remoteAddress, localAddress);
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText(body) != async_https::Status::Ok) {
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
