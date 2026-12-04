#include "AsyncHttpsServer.h"
#include "AsyncHttpsDiagnostics.h"
#include "AsyncHttpsMemory.h"

namespace async_https {

Status RequestView::copyHeaderValue(const char* name, char* output, size_t outputBytes) const {
    if (accessRevoked_) return Status::InvalidState;
    if (request_ == nullptr || name == nullptr || output == nullptr || outputBytes == 0) {
        return Status::InvalidArgument;
    }
    const size_t valueBytes = httpd_req_get_hdr_value_len(request_, name);
    if (valueBytes == 0) return Status::NotFound;
    if (valueBytes >= outputBytes) return Status::BufferTooSmall;
    const esp_err_t err = httpd_req_get_hdr_value_str(request_, name, output, outputBytes);
    if (err == ESP_ERR_NOT_FOUND) return Status::NotFound;
    if (err == ESP_ERR_HTTPD_RESULT_TRUNC) return Status::BufferTooSmall;
    return err == ESP_OK ? Status::Ok : Status::IdFError;
}

Status RequestView::copyQueryParameter(const char* name, char* output, size_t outputBytes) const {
    if (accessRevoked_) return Status::InvalidState;
    if (request_ == nullptr || name == nullptr || output == nullptr || outputBytes == 0) {
        return Status::InvalidArgument;
    }
    const size_t queryBytes = httpd_req_get_url_query_len(request_);
    if (queryBytes == 0) return Status::NotFound;
    if (queryBytes > maxQueryBytes_) return Status::BufferTooSmall;
    char* query = static_cast<char*>(memory::allocatePsram(queryBytes + 1));
    if (query == nullptr) return Status::NoMemory;
    diagnostics::traceAllocation("query_buffer", queryBytes + 1, query,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_err_t err = httpd_req_get_url_query_str(request_, query, queryBytes + 1);
    if (err == ESP_OK) err = httpd_query_key_value(query, name, output, outputBytes);
    memory::releasePsram(query);
    if (err == ESP_ERR_NOT_FOUND) return Status::NotFound;
    if (err == ESP_ERR_HTTPD_RESULT_TRUNC) return Status::BufferTooSmall;
    return err == ESP_OK ? Status::Ok : Status::IdFError;
}

}  // namespace async_https
