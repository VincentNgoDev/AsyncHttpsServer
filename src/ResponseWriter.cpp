#include "AsyncHttpsServer.h"
#include "AsyncHttpsDiagnostics.h"

#include <string.h>
#include <limits.h>

namespace async_https {

ResponseWriter::ResponseWriter(httpd_req_t* request,
                               size_t maxResponseBytes,
                               size_t maxChunkBytes,
                               CancellationPredicate cancellation,
                               void* cancellationContext)
    : request_(request),
      maxResponseBytes_(maxResponseBytes),
      maxChunkBytes_(maxChunkBytes),
      bytesSent_(0),
      headersSent_(false),
      finalized_(false),
      failed_(false),
      deferred_(false),
      firstSendLogged_(false),
      cancellation_(cancellation),
      cancellationContext_(cancellationContext) {}

Status ResponseWriter::setStatus(const char* status) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) return Status::Cancelled;
    if (request_ == nullptr || status == nullptr || headersSent_ || finalized_) {
        return Status::InvalidState;
    }
    failed_ = httpd_resp_set_status(request_, status) != ESP_OK;
    return failed_ ? Status::IdFError : Status::Ok;
}

Status ResponseWriter::setContentType(const char* contentType) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) return Status::Cancelled;
    if (request_ == nullptr || contentType == nullptr || headersSent_ || finalized_) {
        return Status::InvalidState;
    }
    failed_ = httpd_resp_set_type(request_, contentType) != ESP_OK;
    return failed_ ? Status::IdFError : Status::Ok;
}

Status ResponseWriter::setHeader(const char* name, const char* value) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) return Status::Cancelled;
    if (request_ == nullptr || name == nullptr || value == nullptr || headersSent_ || finalized_) {
        return Status::InvalidState;
    }
    failed_ = httpd_resp_set_hdr(request_, name, value) != ESP_OK;
    return failed_ ? Status::IdFError : Status::Ok;
}

Status ResponseWriter::send(const void* data, size_t bytes) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) { failed_ = true; return Status::Cancelled; }
    if (request_ == nullptr || finalized_ || headersSent_ || (data == nullptr && bytes != 0)) {
        return Status::InvalidState;
    }
    if (bytes > maxResponseBytes_ || bytes > static_cast<size_t>(INT_MAX)) {
        failed_ = true;
        return Status::InvalidArgument;
    }
    headersSent_ = true;
    const esp_err_t err = httpd_resp_send(request_, static_cast<const char*>(data), bytes);
    finalized_ = true;
    if (err != ESP_OK) {
        failed_ = true;
        diagnostics::trace("RESPONSE_SEND_FAIL", httpd_req_to_sockfd(request_), err, bytes);
        return Status::IdFError;
    }
    bytesSent_ = bytes;
    if (!firstSendLogged_) {
        firstSendLogged_ = true;
        diagnostics::trace("FIRST_RESPONSE_SEND_OK", httpd_req_to_sockfd(request_), 0, bytes);
    }
    diagnostics::trace("RESPONSE_COMPLETE", httpd_req_to_sockfd(request_), 0, bytesSent_);
    return Status::Ok;
}

Status ResponseWriter::sendHeadResponse(size_t representationBytes) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) { failed_ = true; return Status::Cancelled; }
    if (request_ == nullptr || finalized_ || headersSent_) {
        return Status::InvalidState;
    }
    if (representationBytes > maxResponseBytes_ ||
        representationBytes > static_cast<size_t>(INT_MAX)) {
        failed_ = true;
        return Status::InvalidArgument;
    }
    // ESP-IDF httpd_resp_send uses buf_len for Content-Length and skips the
    // body copy when buf is null. This preserves HEAD metadata without adding
    // a chunk terminator to a persistent connection.
    headersSent_ = true;
    const esp_err_t err = httpd_resp_send(request_, nullptr,
                                          static_cast<ssize_t>(representationBytes));
    finalized_ = true;
    if (err != ESP_OK) {
        failed_ = true;
        diagnostics::trace("RESPONSE_HEAD_FAIL", httpd_req_to_sockfd(request_), err, representationBytes);
        return Status::IdFError;
    }
    firstSendLogged_ = true;
    diagnostics::trace("FIRST_RESPONSE_HEADERS_OK", httpd_req_to_sockfd(request_), 0, representationBytes);
    diagnostics::trace("RESPONSE_COMPLETE", httpd_req_to_sockfd(request_), 0, 0);
    return Status::Ok;
}

Status ResponseWriter::sendText(const char* text) {
    if (deferred_) return Status::InvalidState;
    if (text == nullptr) {
        return Status::InvalidArgument;
    }
    return send(text, strlen(text));
}

Status ResponseWriter::sendChunk(const void* data, size_t bytes) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) { failed_ = true; finalized_ = true; return Status::Cancelled; }
    if (request_ == nullptr || finalized_ || bytes == 0 || data == nullptr) {
        return Status::InvalidState;
    }
    if (bytes > maxChunkBytes_ || bytesSent_ > maxResponseBytes_ ||
        bytes > maxResponseBytes_ - bytesSent_ ||
        bytes > static_cast<size_t>(INT_MAX)) {
        failed_ = true;
        return Status::InvalidArgument;
    }
    headersSent_ = true;
    if (httpd_resp_send_chunk(request_, static_cast<const char*>(data), bytes) != ESP_OK) {
        finalized_ = true;
        failed_ = true;
        diagnostics::trace("RESPONSE_CHUNK_FAIL", httpd_req_to_sockfd(request_),
                           static_cast<int>(Status::IdFError), bytes);
        return Status::IdFError;
    }
    bytesSent_ += bytes;
    if (!firstSendLogged_) {
        firstSendLogged_ = true;
        diagnostics::trace("FIRST_RESPONSE_SEND_OK", httpd_req_to_sockfd(request_), 0, bytes);
    }
    return Status::Ok;
}

Status ResponseWriter::finishChunks() {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) { failed_ = true; finalized_ = true; return Status::Cancelled; }
    if (request_ == nullptr || finalized_ || !headersSent_) {
        failed_ = true;
        return Status::InvalidState;
    }
    finalized_ = true;
    failed_ = httpd_resp_send_chunk(request_, nullptr, 0) != ESP_OK;
    diagnostics::trace(failed_ ? "RESPONSE_FINISH_FAIL" : "RESPONSE_COMPLETE",
                       httpd_req_to_sockfd(request_),
                       failed_ ? static_cast<int>(Status::IdFError) : 0, bytesSent_);
    return failed_ ? Status::IdFError : Status::Ok;
}

Status ResponseWriter::abort() {
    if (deferred_) return Status::InvalidState;
    failed_ = true;
    return Status::Ok;
}

Status ResponseWriter::deferCompletion(AsyncRequestLease& lease) {
    if (deferred_) return Status::InvalidState;
    if (isCancelled()) return Status::Cancelled;
    if (request_ == nullptr || !headersSent_ || finalized_ || failed_ || deferred_) {
        return Status::InvalidState;
    }
    if (!lease.commitTransfer()) return Status::Cancelled;
    deferred_ = true;
    return Status::Ok;
}

}  // namespace async_https

