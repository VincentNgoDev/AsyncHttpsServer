#include "AsyncHttpsServer.h"
#include "AsyncHttpsDiagnostics.h"
#include "AsyncHttpsMemory.h"

#include <lwip/inet.h>
#include <lwip/sockets.h>

#include <string.h>

namespace async_https {

namespace {

Status copyRequestAddress(const httpd_req_t* request,
                          bool remote,
                          char* buffer,
                          size_t capacity,
                          CancellationPredicate cancellation,
                          void* cancellationContext) {
    if (buffer != nullptr && capacity != 0) buffer[0] = '\0';
    if (request == nullptr) return Status::InvalidState;
    if (buffer == nullptr || capacity == 0) return Status::InvalidArgument;
    if (cancellation != nullptr && cancellation(cancellationContext)) return Status::Cancelled;

    const int fd = httpd_req_to_sockfd(const_cast<httpd_req_t*>(request));
    if (fd < 0) return Status::InvalidState;

    sockaddr_storage address{};
    socklen_t addressBytes = sizeof(address);
    const int result = remote
        ? getpeername(fd, reinterpret_cast<sockaddr*>(&address), &addressBytes)
        : getsockname(fd, reinterpret_cast<sockaddr*>(&address), &addressBytes);
    if (result != 0) return Status::IdFError;

    const void* source = nullptr;
    if (address.ss_family == AF_INET) {
        source = &reinterpret_cast<const sockaddr_in*>(&address)->sin_addr;
#if LWIP_IPV6
    } else if (address.ss_family == AF_INET6) {
        source = &reinterpret_cast<const sockaddr_in6*>(&address)->sin6_addr;
#endif
    } else {
        return Status::IdFError;
    }

#if LWIP_IPV6
    char formatted[INET6_ADDRSTRLEN];
#else
    char formatted[INET_ADDRSTRLEN];
#endif
    if (inet_ntop(address.ss_family, source, formatted, sizeof(formatted)) == nullptr)
        return Status::IdFError;
    const size_t required = strlen(formatted) + 1;
    if (capacity < required) return Status::BufferTooSmall;
    memcpy(buffer, formatted, required);
    return Status::Ok;
}

}  // namespace

Status RequestView::copyRemoteAddress(char* buffer, size_t capacity) const {
    if (buffer != nullptr && capacity != 0) buffer[0] = '\0';
    if (accessRevoked_) return Status::InvalidState;
    return copyRequestAddress(request_, true, buffer, capacity, cancellation_, cancellationContext_);
}

Status RequestView::copyLocalAddress(char* buffer, size_t capacity) const {
    if (buffer != nullptr && capacity != 0) buffer[0] = '\0';
    if (accessRevoked_) return Status::InvalidState;
    return copyRequestAddress(request_, false, buffer, capacity, cancellation_, cancellationContext_);
}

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
