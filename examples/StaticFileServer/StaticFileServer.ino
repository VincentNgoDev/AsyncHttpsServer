/**
 * Mounts LittleFS without formatting and serves the checked-in web and asset
 * roots through separate bounded handlers, preserving filesystem contents on failure.
 */
#include <http_parser.h>
#include <LittleFS.h>
#include <AsyncHttpsStaticFile.h>
#include "../common/ExampleSupport.h"

namespace {
async_https::AsyncHttpsServer server;
async_https::StaticFileOptions webFiles;
async_https::StaticFileOptions assetFiles;

/**
 * Serves browser documents from /www and stops the response if file handling
 * fails before the response helper has already finalized it.
 */
void webRoute(const async_https::RequestView& request,
              async_https::ResponseWriter& response, void*) {
    const async_https::Status status = async_https::serveStaticFile(request, response, LittleFS, webFiles);
    if (status != async_https::Status::Ok && !response.isFinalized()) response.abort();
}

/**
 * Serves only /assets files from their dedicated LittleFS root, preventing the
 * web-document handler from exposing unrelated filesystem paths.
 */
void assetRoute(const async_https::RequestView& request,
                async_https::ResponseWriter& response, void*) {
    const async_https::Status status = async_https::serveStaticFile(request, response, LittleFS, assetFiles);
    if (status != async_https::Status::Ok && !response.isFinalized()) response.abort();
}
}

/**
 * Mounts without formatting, maps / to /www/index.html and /assets/* to /assets,
 * registers GET/HEAD handlers, and starts HTTPS only after every step succeeds.
 */
void setup() {
    Serial.begin(115200);
    if (!initializeExampleNetwork("AsyncHttpsStatic")) return;
    if (!LittleFS.begin(false)) { Serial.println("LittleFS mount failed; server remains stopped"); return; }

    async_https::ServerConfig config;
    if (!configureExampleServer(server, config)) return;

    webFiles.urlPrefix = "/";
    webFiles.filesystemRoot = "/www";
    webFiles.defaultDocument = "index.html";
    webFiles.cacheControl = "no-cache";
    webFiles.chunkBytes = 1024;
    webFiles.spaFallback = true;

    assetFiles.urlPrefix = "/assets";
    assetFiles.filesystemRoot = "/assets";
    assetFiles.defaultDocument = nullptr;
    assetFiles.cacheControl = "public, max-age=3600";
    assetFiles.chunkBytes = 1024;
    assetFiles.spaFallback = false;

    async_https::RouteConfig assetGet;
    assetGet.method = HTTP_GET; assetGet.uri = "/assets/*"; assetGet.callback = assetRoute;
    async_https::RouteConfig assetHead;
    assetHead.method = HTTP_HEAD; assetHead.uri = "/assets/*"; assetHead.callback = assetRoute;
    async_https::RouteConfig webGet;
    webGet.method = HTTP_GET; webGet.uri = "/*"; webGet.callback = webRoute;
    async_https::RouteConfig webHead;
    webHead.method = HTTP_HEAD; webHead.uri = "/*"; webHead.callback = webRoute;

    if (server.addRoute(assetGet) != async_https::Status::Ok ||
        server.addRoute(assetHead) != async_https::Status::Ok ||
        server.addRoute(webGet) != async_https::Status::Ok ||
        server.addRoute(webHead) != async_https::Status::Ok) {
        Serial.println("Static route registration failed; server remains stopped"); return;
    }
    const async_https::Status status = server.begin();
    if (status != async_https::Status::Ok) reportExampleStatus("Server begin", status);
}

void loop() {}
