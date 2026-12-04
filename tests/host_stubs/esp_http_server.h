#pragma once
#include "esp_err.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <unordered_map>
enum httpd_method_t { HTTP_GET = 0, HTTP_POST = 1, HTTP_HEAD = 2 };
struct httpd_req_t {
    int socket = 1;
    std::string lastEventId;
    std::string contentType;
    std::string responseBody;
    std::string responseStatus;
    std::string responseType;
    std::unordered_map<std::string, std::string> responseHeaders;
    std::unordered_map<std::string, std::string> requestHeaders;
    std::mutex mutex;
    std::condition_variable changed;
    bool holdNextEventSend = false;
    bool eventSendEntered = false;
    bool releaseHeldSend = false;
    bool failEventSends = false;
    bool failResponseChunks = false;
    esp_err_t eventSendError = ESP_FAIL;
    esp_err_t responseChunkError = ESP_FAIL;
    esp_err_t terminalChunkError = ESP_OK;
    esp_err_t asyncCompleteError = ESP_OK;
    void (*afterResponseChunk)(httpd_req_t*, void*) = nullptr;
    void* afterResponseChunkContext = nullptr;
    std::string query;
    std::atomic<unsigned> headerReads{0};
    std::atomic<unsigned> queryReads{0};
    std::atomic<unsigned> responseCalls{0};
    std::atomic<unsigned> asyncCompletions{0};
    std::atomic<unsigned> eventChunks{0};
};
static const int HTTPD_RESP_USE_STRLEN = -1;
size_t httpd_req_get_hdr_value_len(httpd_req_t* request, const char* name);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t* request, const char* name, char* output, size_t outputBytes);
size_t httpd_req_get_url_query_len(httpd_req_t* request);
esp_err_t httpd_req_get_url_query_str(httpd_req_t* request, char* output, size_t outputBytes);
esp_err_t httpd_query_key_value(const char* query, const char* key, char* output, size_t outputBytes);
esp_err_t httpd_resp_set_status(httpd_req_t* request, const char* status);
esp_err_t httpd_resp_set_type(httpd_req_t* request, const char* contentType);
esp_err_t httpd_resp_set_hdr(httpd_req_t* request, const char* name, const char* value);
esp_err_t httpd_resp_send(httpd_req_t* request, const char* data, ssize_t bytes);
esp_err_t httpd_resp_send_chunk(httpd_req_t* request, const char* data, ssize_t bytes);
esp_err_t httpd_req_async_handler_complete(httpd_req_t* request);
int httpd_req_to_sockfd(httpd_req_t* request);
