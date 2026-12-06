/**
 * Focused board test for RequestView remote/local address APIs.
 * HTTPS test certificate and private key come from examples/common/ExampleSupport.h.
 */
#include <http_parser.h>
#include <AsyncHttpsServer.h>
#include <atomic>
#include <stdio.h>
#include <string.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include "../../../examples/common/ExampleSupport.h"

#ifndef HTTPS_ADDRESS_TEST_WIFI_MODE
#define HTTPS_ADDRESS_TEST_WIFI_MODE 0 // 0=AP, 1=STA, 2=AP+STA
#endif

#if HTTPS_ADDRESS_TEST_WIFI_MODE != 0
#include "wifi_secrets.h" // Local-only; never add this file to source control or QA archives.
#endif

namespace {
async_https::AsyncHttpsServer server;
std::atomic<uint32_t> slowRequestsStarted{0};
std::atomic<uint32_t> slowRequestsActive{0};

void addressRoute(const async_https::RequestView& request,
                  async_https::ResponseWriter& response,
                  void*) {
    char remote[46] = {};
    char local[46] = {};
    char body[128] = {};
    const async_https::Status remoteStatus = request.copyRemoteAddress(remote, sizeof(remote));
    const async_https::Status localStatus = request.copyLocalAddress(local, sizeof(local));
    if (remoteStatus != async_https::Status::Ok || localStatus != async_https::Status::Ok) {
        Serial.printf("address status remote=%u local=%u\n",
                      static_cast<unsigned>(remoteStatus), static_cast<unsigned>(localStatus));
        response.abort();
        return;
    }
    const int length = snprintf(body, sizeof(body), "{\"remote\":\"%s\",\"local\":\"%s\"}", remote, local);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(body) ||
        response.setContentType("application/json") != async_https::Status::Ok ||
        response.send(body, static_cast<size_t>(length)) != async_https::Status::Ok) {
        response.abort();
        return;
    }
    Serial.printf("request remote=%s local=%s\n", remote, local);
}

void slowAddressRoute(const async_https::RequestView& request,
                      async_https::ResponseWriter& response,
                      void*) {
    slowRequestsStarted.fetch_add(1, std::memory_order_relaxed);
    slowRequestsActive.fetch_add(1, std::memory_order_relaxed);
    Serial.println("slow route entered");
    const uint32_t started = millis();
    while (millis() - started < 2000) delay(10);

    char remote[46] = {};
    char local[46] = {};
    char body[128] = {};
    const async_https::Status remoteStatus = request.copyRemoteAddress(remote, sizeof(remote));
    const async_https::Status localStatus = request.copyLocalAddress(local, sizeof(local));
    if (remoteStatus != async_https::Status::Ok || localStatus != async_https::Status::Ok) {
        Serial.printf("slow address status remote=%u local=%u\n",
                      static_cast<unsigned>(remoteStatus), static_cast<unsigned>(localStatus));
        response.abort();
        slowRequestsActive.fetch_sub(1, std::memory_order_relaxed);
        return;
    }
    const int length = snprintf(body, sizeof(body), "{\"remote\":\"%s\",\"local\":\"%s\"}", remote, local);
    async_https::Status status = length > 0 && static_cast<size_t>(length) < sizeof(body)
        ? response.setContentType("application/json") : async_https::Status::InvalidArgument;
    if (status == async_https::Status::Ok) status = response.send(body, static_cast<size_t>(length));
    Serial.printf("slow response status=%u\n", static_cast<unsigned>(status));
    if (status != async_https::Status::Ok) response.abort();
    slowRequestsActive.fetch_sub(1, std::memory_order_relaxed);
}

void slowStatsRoute(const async_https::RequestView&,
                    async_https::ResponseWriter& response,
                    void*) {
    char body[96] = {};
    const int length = snprintf(body, sizeof(body),
        "{\"slowStarted\":%lu,\"slowActive\":%lu}",
        static_cast<unsigned long>(slowRequestsStarted.load(std::memory_order_relaxed)),
        static_cast<unsigned long>(slowRequestsActive.load(std::memory_order_relaxed)));
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(body) ||
        response.setContentType("application/json") != async_https::Status::Ok ||
        response.send(body, static_cast<size_t>(length)) != async_https::Status::Ok) {
        response.abort();
    }
}

bool startTestNetwork() {
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
        Serial.println("PSRAM is unavailable; test stopped.");
        return false;
    }
    const async_https::Status allocator = async_https::AsyncHttpsServer::installMbedTlsPsramAllocator();
    if (allocator != async_https::Status::Ok) {
        reportExampleStatus("MbedTLS PSRAM allocator", allocator);
        return false;
    }

#if HTTPS_ADDRESS_TEST_WIFI_MODE == 0
    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP("AsyncHttpsAddressQA", "async-https-demo")) return false;
    Serial.printf("AP IPv4: %s\n", WiFi.softAPIP().toString().c_str());
#elif HTTPS_ADDRESS_TEST_WIFI_MODE == 1
    WiFi.mode(WIFI_STA);
    WiFi.begin(QA_WIFI_SSID, QA_WIFI_PASSWORD);
    const uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 30000) delay(100);
    if (WiFi.status() != WL_CONNECTED) return false;
    Serial.printf("STA IPv4: %s\n", WiFi.localIP().toString().c_str());
#elif HTTPS_ADDRESS_TEST_WIFI_MODE == 2
    WiFi.mode(WIFI_AP_STA);
    if (!WiFi.softAP("AsyncHttpsAddressQA", "async-https-demo")) return false;
    WiFi.begin(QA_WIFI_SSID, QA_WIFI_PASSWORD);
    const uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 30000) delay(100);
    if (WiFi.status() != WL_CONNECTED) return false;
    Serial.printf("AP IPv4: %s\n", WiFi.softAPIP().toString().c_str());
    Serial.printf("STA IPv4: %s\n", WiFi.localIP().toString().c_str());
#else
#error "HTTPS_ADDRESS_TEST_WIFI_MODE must be 0 (AP), 1 (STA), or 2 (AP+STA)."
#endif
    return true;
}
}

void setup() {
    Serial.begin(115200);
    if (!startTestNetwork()) {
        Serial.println("Network/allocator setup failed; HTTPS server not started.");
        return;
    }
    async_https::ServerConfig config;
    if (!configureExampleServer(server, config)) return;
    async_https::RouteConfig route;
    route.method = HTTP_GET;
    route.uri = "/address";
    route.callback = addressRoute;
    async_https::Status status = server.addRoute(route);
    if (status != async_https::Status::Ok) {
        reportExampleStatus("Add GET /address", status);
        return;
    }
    route.uri = "/address/slow";
    route.callback = slowAddressRoute;
    status = server.addRoute(route);
    if (status != async_https::Status::Ok) {
        reportExampleStatus("Add GET /address/slow", status);
        return;
    }
    route.uri = "/address/slow/stats";
    route.callback = slowStatsRoute;
    status = server.addRoute(route);
    if (status != async_https::Status::Ok) {
        reportExampleStatus("Add GET /address/slow/stats", status);
        return;
    }
    status = server.begin();
    if (status != async_https::Status::Ok) reportExampleStatus("Server begin", status);
}

void loop() {}
