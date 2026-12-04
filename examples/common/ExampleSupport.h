#pragma once
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <AsyncHttpsServer.h>
#include <AsyncHttpsSse.h>
#include "ExampleTlsCredentials.h"

inline void reportExampleStatus(const char* operation, async_https::Status status) {
    Serial.printf("%s: status=%u\n", operation, static_cast<unsigned>(status));
}

/**
 * Requires initialized PSRAM, installs the library TLS allocator before Wi-Fi, and starts a local WPA2 test AP.
 */
inline bool initializeExampleNetwork(const char* accessPointName) {
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
        Serial.println("This example requires initialized PSRAM.");
        return false;
    }
    const async_https::Status allocatorStatus =
        async_https::AsyncHttpsServer::installMbedTlsPsramAllocator();
    if (allocatorStatus != async_https::Status::Ok) {
        reportExampleStatus("MbedTLS PSRAM allocator", allocatorStatus);
        return false;
    }
    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP(accessPointName, "async-https-demo")) {
        Serial.println("Test access point startup failed.");
        return false;
    }
    Serial.printf("Test AP ready; browse to https://%s/\n", WiFi.softAPIP().toString().c_str());
    Serial.println("The bundled certificate is disposable test material; expect a browser warning.");
    return true;
}

/**
 * Applies a bounded HTTPS server configuration using the disposable test certificate and checks the configuration result.
 */
inline bool configureExampleServer(async_https::AsyncHttpsServer& server,
                                   async_https::ServerConfig& config) {
    config.certificatePem = kTestCertificate;
    config.certificatePemBytes = sizeof(kTestCertificate) - 1;
    config.privateKeyPem = kTestPrivateKey;
    config.privateKeyPemBytes = sizeof(kTestPrivateKey) - 1;
    config.port = 443;
    config.maxOpenSockets = 4;
    config.workerCount = 2;
    config.queueDepth = 4;
    config.maxRoutes = 4;
    config.workerStackBytes = 6144;
    config.handlerTimeoutMs = 10000;
    config.maxRequestBodyBytes = 2048;
    config.maxResponseBytes = 8192;
    config.responseChunkBytes = 1024;
    const async_https::Status status = server.configure(config);
    if (status != async_https::Status::Ok) reportExampleStatus("Server configuration", status);
    return status == async_https::Status::Ok;
}

/**
 * Starts the SSE sender with explicit client, event, queue, heartbeat, stack, priority and affinity bounds.
 */
inline bool beginExampleSse(async_https::AsyncHttpsSse& sse,
                            BaseType_t workerCore = tskNO_AFFINITY) {
    async_https::SseConfig config;
    config.maxClients = 1;
    config.maxEventsPerClient = 8;
    config.maxQueuedBytesPerClient = 2048;
    config.maxEventBytes = 512;
    config.heartbeatIntervalMs = 15000;
    config.servicePollMs = 10;
    config.workerStackBytes = 4096;
    config.workerPriority = 4;
    config.workerCore = workerCore;
    const async_https::SseManagerStatus status = sse.begin(config);
    if (status != async_https::SseManagerStatus::Ok) {
        Serial.printf("SSE manager startup: status=%u\n", static_cast<unsigned>(status));
        return false;
    }
    return true;
}