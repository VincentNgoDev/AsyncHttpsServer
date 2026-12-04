#include <AsyncHttpsStaticFile.h>
#include <esp_http_server.h>
#include <freertos/semphr.h>

#include <cassert>
#include <cstring>
#include <iostream>

int main() {
    fs::FS filesystem;
    filesystem.addFile("/www/app.js.gz", "compressed bytes", true);

    httpd_req_t raw;
    raw.requestHeaders["Accept-Encoding"] = "gzip";
    async_https::RequestView request;
    request.bindRequest(&raw, 64, nullptr, nullptr, nullptr, nullptr,
                        "/app.js", nullptr, 0);
    async_https::ResponseWriter response(&raw, 4096, 1024);
    async_https::StaticFileOptions options;
    options.urlPrefix = "/";
    options.filesystemRoot = "/www";
    options.defaultDocument = nullptr;
    options.chunkBytes = 512;
    options.validator = async_https::StaticFileValidator::Disabled;
    options.servePrecompressedGzip = true;

    const async_https::Status result =
        async_https::serveStaticFile(request, response, filesystem, options);
    assert(result == async_https::Status::IdFError);
    assert(raw.responseStatus == "500 Internal Server Error");
    assert(raw.responseType == "text/plain; charset=utf-8");
    assert(raw.responseHeaders.find("Content-Encoding") == raw.responseHeaders.end());
    assert(raw.responseBody == "Static file read failed");
    assert(response.isFinalized() && !response.isFailed());
    std::cout << "Static-file first-read failure sends plain error without gzip encoding: PASS\n";

    httpd_req_t queryRaw;
    queryRaw.query = "q=before%20transfer";
    async_https::RequestView queryRequest;
    queryRequest.bindRequest(&queryRaw, 64, nullptr, nullptr, nullptr, nullptr,
                             "/query", nullptr, 0);
    char queryValue[32] = {};
    assert(queryRequest.copyQueryParameter("q", queryValue, sizeof(queryValue)) == async_https::Status::Ok);
    assert(std::strcmp(queryValue, "before%20transfer") == 0);
    assert(hostActiveSemaphoreCount() == 0);
    std::cout << "Query parameter preserves ESP-IDF percent-encoded value: PASS\n";
}
