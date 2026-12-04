/**
 * This sketch demonstrates two callbacks on the bounded worker pool. The delayed route checks cancellation and its deadline during the wait, while both routes abort when response setup or sending fails.
 */
#include <http_parser.h>
#include <AsyncHttpsServer.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;

/**
 * Returns immediately from the short route so it can complete while another bounded worker handles slower work.
 */
void quickRoute(const async_https::RequestView&, async_https::ResponseWriter& response, void*) {
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText("Handled by a bounded AsyncHttpsServer worker") != async_https::Status::Ok) {
        response.abort();
    }
}

/**
 * Waits in short intervals while checking cancellation and the absolute handler deadline, then writes a response only if the request remains active.
 */
void delayRoute(const async_https::RequestView& request, async_https::ResponseWriter& response, void*) {
    for (unsigned step = 0; step < 10; ++step) {
        if (request.isCancelled() || request.deadlineReached()) return;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (response.setContentType("text/plain; charset=utf-8") != async_https::Status::Ok ||
        response.sendText("The delayed callback completed") != async_https::Status::Ok) {
        response.abort();
    }
}
}

/**
 * Creates two GET routes and starts the bounded worker pool. Route or server startup failure leaves the listener stopped.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsWorkers")) return;
    async_https::ServerConfig config;
    if (!configureExampleServer(server, config)) return;
    async_https::RouteConfig quick;
    quick.method = HTTP_GET; quick.uri = "/quick"; quick.callback = quickRoute;
    async_https::RouteConfig delayed;
    delayed.method = HTTP_GET; delayed.uri = "/delayed"; delayed.callback = delayRoute;
    if (server.addRoute(quick) != async_https::Status::Ok ||
        server.addRoute(delayed) != async_https::Status::Ok) {
        Serial.println("Route registration failed; server remains stopped"); return;
    }
    const async_https::Status status = server.begin();
    if (status != async_https::Status::Ok) reportExampleStatus("Server begin", status);
}

void loop() {}