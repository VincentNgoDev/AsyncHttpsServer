/** @file AsyncHttpsServer.h
 * @brief Public HTTPS server, request-view, route, and response-writer API.
 */
#pragma once

#include <Arduino.h>
#include <esp_err.h>
#include <esp_http_server.h>
#include <esp_https_server.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <stddef.h>
#include <stdint.h>

namespace async_https {

/** @brief Outcome returned by Core configuration, lifecycle, and response operations.
 *
 * Values are stable within the v0.1.1 API contract. `IdFError` indicates an
 * ESP-IDF HTTP/TLS operation failed; `lastError()` can provide the last server
 * initialization/HTTPD error where applicable.
 */
enum class Status : uint8_t {
    Ok = 0,                 /**< Operation completed or was accepted. */
    InvalidArgument,        /**< A required pointer, capacity, or value is invalid. */
    InvalidState,           /**< The operation is not valid in the current lifecycle/response state. */
    NoMemory,               /**< Required bounded storage could not be allocated. */
    QueueFull,              /**< The bounded request queue has no available slot. */
    RouteConflict,           /**< A route with a conflicting method/URI is already registered. */
    IdFError,                /**< ESP-IDF HTTPD/TLS operation failed. */
    Timeout,                 /**< A bounded wait did not finish before its deadline. */
    Cancelled,               /**< The request was cancelled or its peer disconnected. */
    NotFound,                 /**< A requested header or query parameter does not exist. */
    BufferTooSmall,           /**< Caller-provided output storage cannot hold the result and terminator. */
    AllocatorUnavailable,     /**< Required PSRAM/MbedTLS allocator capability is unavailable. */
};

/** @brief Bounded ESP-IDF HTTPS server and request-worker settings.
 *
 * Capacities are copied by `configure()`. Certificate and key bytes are
 * borrowed by ESP-IDF after `begin()` and must remain alive and unchanged until
 * `stop()` succeeds. The 1024-byte request-header value is the v0.1.1 default
 * and supported maximum; smaller positive values may be selected.
 */
struct ServerConfig {
    // PEM pointers are borrowed by ESP-IDF after begin(); keep both buffers
    // alive and unchanged until stop() has returned successfully.
    const char* certificatePem = nullptr; /**< NUL-terminated PEM server certificate; borrowed through successful stop. */
    size_t certificatePemBytes = 0;       /**< Certificate length in bytes, including the terminating NUL expected by ESP-IDF. */
    const char* privateKeyPem = nullptr;  /**< NUL-terminated PEM private key; borrowed through successful stop. */
    size_t privateKeyPemBytes = 0;        /**< Private-key length in bytes, including the terminating NUL expected by ESP-IDF. */
    uint16_t port = 443;                 /**< TCP port passed to the ESP-IDF HTTPS server. */
    uint16_t maxOpenSockets = 4;          /**< HTTPS server socket limit; does not define a supported client-count guarantee. */
    uint16_t workerCount = 2;             /**< Number of request worker tasks. */
    uint16_t queueDepth = 4;              /**< Number of requests allowed to wait behind active workers. */
    uint16_t maxRoutes = 12;              /**< Maximum registered route count. */
    uint16_t workerStackBytes = 6144;     /**< Stack allocation per request worker, in bytes. */
    uint8_t workerPriority = 5;            /**< FreeRTOS priority for request workers. */
    BaseType_t workerCore = tskNO_AFFINITY;/**< FreeRTOS core affinity; `tskNO_AFFINITY` leaves placement unpinned. */
    uint16_t receiveTimeoutSeconds = 3;    /**< ESP-IDF socket receive timeout. */
    uint16_t sendTimeoutSeconds = 3;       /**< ESP-IDF socket send timeout. */
    uint32_t handlerTimeoutMs = 10000;     /**< Cooperative request deadline; application callbacks are not preempted. */
    size_t maxUriBytes = 96;               /**< Maximum accepted URI length in bytes. */
    size_t maxHeaderBytes = 1024;          /**< Request-header limit; v0.1.1 supports at most 1024 bytes. */
    size_t maxRequestBodyBytes = 2048;     /**< Default per-request body bound, further reducible per route. */
    size_t maxResponseBytes = 8192;         /**< Maximum response representation size. */
    size_t responseChunkBytes = 2048;       /**< Maximum response chunk and bounded temporary response buffer size. */
};

/** @brief Observable lifecycle state of an accepted HTTP request. */
enum class RequestState : uint8_t {
    Received = 0, /**< Accepted by the HTTP layer. */
    Queued,        /**< Waiting for a request worker. */
    Running,       /**< Route/body callback is executing. */
    Responding,    /**< Response output has started. */
    Completed,     /**< Response reached a terminal success state. */
    Cancelled,     /**< Peer or server cancelled the request. */
    TimedOut,      /**< Request deadline expired. */
    Failed,        /**< Request ended with an error. */
};

/** @brief Application predicate queried to observe cooperative request cancellation.
 * @param context Application-owned callback context.
 * @return `true` when the associated request is cancelled.
 */
using CancellationPredicate = bool (*)(void* context);

/** @brief Exactly-once ownership lease for transferring a request to an async owner.
 *
 * A successful transfer commits terminal ownership. The receiver must eventually
 * call `release()` exactly once for the acquired lease.
 */
struct AsyncRequestLease {
    void* context = nullptr;                       /**< Context passed to `releaseCallback`. */
    void (*releaseCallback)(void*) = nullptr;      /**< Releases the acquired Core request reference. */
    void* transferContext = nullptr;               /**< Context passed to the optional transfer callback. */
    bool (*transferCallback)(void*) = nullptr;     /**< Optional ownership-transfer gate. */
    bool transferred = false;                      /**< True after a successful `commitTransfer()`. */

    /** @brief Commit the request ownership transfer.
     * @return `true` once on success; `false` if already transferred or rejected by the gate.
     */
    bool commitTransfer() {
        if (transferred) return false;
        if (transferCallback != nullptr && !transferCallback(transferContext)) return false;
        transferred = true;
        transferContext = nullptr;
        transferCallback = nullptr;
        return true;
    }

    /** @brief Release the acquired lease and clear its callbacks and state. */
    void release() {
        if (releaseCallback != nullptr) releaseCallback(context);
        context = nullptr;
        releaseCallback = nullptr;
        transferContext = nullptr;
        transferCallback = nullptr;
        transferred = false;
    }
};

/** @brief Acquires the lease used to retain a request for an async owner.
 * @param context Application/Core-owned acquire context.
 * @param lease Output lease initialized by the acquire callback.
 * @return `true` when a lease is available.
 */
using AsyncLeaseAcquire = bool (*)(void* context, AsyncRequestLease* lease);

/** @brief Callback-scoped, read-only view of an HTTP request.
 *
 * The view is non-copyable and non-movable. URI/body pointers are borrowed and
 * become unavailable when request ownership is transferred asynchronously.
 */
struct RequestView {
    RequestView() = default;
    RequestView(const RequestView&) = delete;
    RequestView& operator=(const RequestView&) = delete;
    RequestView(RequestView&&) = delete;
    RequestView& operator=(RequestView&&) = delete;

    httpd_method_t method = HTTP_GET; /**< ESP-IDF HTTP method for this request. */
    size_t contentLength = 0;         /**< Declared request-body length in bytes. */
    int socket = -1;                  /**< HTTPD socket descriptor; valid only for callback-scoped use. */
    uint32_t deadlineAtMs = 0;        /**< Wrap-aware FreeRTOS millisecond deadline. */

    // Borrowed request data is valid only during the route callback and is
    // revoked when async ownership is transferred (for example to SSE).
    /** @brief Return the borrowed URI, or null after async ownership transfer.
     * @return Callback-scoped URI pointer, or null when access was revoked.
     */
    const char* uri() const { return accessRevoked_ ? nullptr : uri_; }
    /** @brief Return the borrowed request body, or null after async ownership transfer.
     * @return Callback-scoped body pointer, or null when access was revoked.
     */
    const uint8_t* body() const { return accessRevoked_ ? nullptr : body_; }
    /** @brief Return the body length, or zero after async ownership transfer.
     * @return Number of valid body bytes.
     */
    size_t bodyBytes() const { return accessRevoked_ ? 0 : bodyBytes_; }

    /** @brief Bind Core request data and cooperative lifetime callbacks.
     *
     * This low-level integration method is normally called by the Core adapter;
     * applications should consume the request view supplied to their route.
     * @param request ESP-IDF request handle.
     * @param maxQueryBytes Maximum query bytes accepted by copy operations.
     * @param cancellation Optional cancellation predicate.
     * @param cancellationContext Context passed to `cancellation`.
     * @param leaseAcquire Optional async-ownership lease acquisition callback.
     * @param leaseContext Context passed to `leaseAcquire`.
     * @param uri Borrowed normalized URI storage.
     * @param body Borrowed body storage.
     * @param bodyBytes Valid body byte count.
     */
    void bindRequest(httpd_req_t* request,
                     size_t maxQueryBytes,
                     CancellationPredicate cancellation = nullptr,
                     void* cancellationContext = nullptr,
                     AsyncLeaseAcquire leaseAcquire = nullptr,
                     void* leaseContext = nullptr,
                     const char* uri = nullptr,
                     const uint8_t* body = nullptr,
                     size_t bodyBytes = 0) {
        request_ = request;
        accessRevoked_ = false;
        uri_ = uri;
        body_ = body;
        bodyBytes_ = bodyBytes;
        maxQueryBytes_ = maxQueryBytes;
        cancellation_ = cancellation;
        cancellationContext_ = cancellationContext;
        leaseAcquire_ = leaseAcquire;
        leaseContext_ = leaseContext;
    }

    /** @brief Check whether Core or the peer has cancelled this request.
     * @return `true` when the cancellation predicate reports cancellation.
     */
    bool isCancelled() const {
        return cancellation_ != nullptr && cancellation_(cancellationContext_);
    }

    /** @brief Copy one request header into caller-owned storage.
     * @param name NUL-terminated header name.
     * @param output Destination buffer.
     * @param outputBytes Destination capacity including the NUL terminator.
     * @return `Ok`, `NotFound`, `BufferTooSmall`, or an underlying request-state/memory error.
     */
    Status copyHeaderValue(const char* name, char* output, size_t outputBytes) const;
    /** @brief Copy one query parameter into caller-owned storage.
     * @param name NUL-terminated parameter name.
     * @param output Destination buffer.
     * @param outputBytes Destination capacity including the NUL terminator.
     * @return `Ok`, `NotFound`, `BufferTooSmall`, or an underlying request-state/memory error.
     * @note The value is copied as returned by ESP-IDF; percent-encoded sequences are not URL-decoded.
     */
    Status copyQueryParameter(const char* name, char* output, size_t outputBytes) const;
    /** @brief Copy the remote peer IP address without its port.
     * @param buffer Caller-owned destination; it is empty on failure when capacity is nonzero.
     * @param capacity Destination capacity including the NUL terminator.
     * @return `Ok`, `InvalidArgument`, `InvalidState`, `Cancelled`, `BufferTooSmall`, or `IdFError`.
     * @note Evaluation order is: revoked ownership, request validity, output arguments,
     *       cancellation, socket validity/address lookup, then destination capacity.
     *       The first matching condition determines the status. If buffer is non-null
     *       and capacity is nonzero, it is cleared before checks. IPv6 support follows
     *       the SDK's `LWIP_IPV6` configuration. The request socket is callback-scoped;
     *       do not call after ownership transfer. No storage is retained or allocated.
     *       Text representation follows the address family exposed by the target SDK:
     *       one IPv4 peer may be formatted as `192.168.1.26` or `::FFFF:192.168.1.26`.
     *       Do not use string equality alone to test IP-address equivalence; this method
     *       does not normalize IPv4-mapped IPv6 addresses.
     */
    Status copyRemoteAddress(char* buffer, size_t capacity) const;
    /** @brief Copy the local server IP address without its port.
     * @param buffer Caller-owned destination; it is empty on failure when capacity is nonzero.
     * @param capacity Destination capacity including the NUL terminator.
     * @return `Ok`, `InvalidArgument`, `InvalidState`, `Cancelled`, `BufferTooSmall`, or `IdFError`.
     * @note Evaluation order is: revoked ownership, request validity, output arguments,
     *       cancellation, socket validity/address lookup, then destination capacity.
     *       The first matching condition determines the status. If buffer is non-null
     *       and capacity is nonzero, it is cleared before checks. IPv6 support follows
     *       the SDK's `LWIP_IPV6` configuration. The request socket is callback-scoped;
     *       do not call after ownership transfer. No storage is retained or allocated.
     *       Text representation follows the address family exposed by the target SDK:
     *       one IPv4 address may be formatted as `192.168.1.26` or `::FFFF:192.168.1.26`.
     *       Do not use string equality alone to test IP-address equivalence; this method
     *       does not normalize IPv4-mapped IPv6 addresses.
     */
    Status copyLocalAddress(char* buffer, size_t capacity) const;

    /** @brief Test the wrap-aware request deadline.
     * @return `true` when the deadline has been reached.
     */
    bool deadlineReached() const {
        return static_cast<int32_t>(millis() - deadlineAtMs) >= 0;
    }

private:
    friend class AsyncHttpsSse;
    void revokeRequestAccess() const { accessRevoked_ = true; }
    httpd_req_t* request_ = nullptr;
    const char* uri_ = nullptr;
    const uint8_t* body_ = nullptr;
    size_t bodyBytes_ = 0;
    mutable bool accessRevoked_ = false;
    size_t maxQueryBytes_ = 0;
    CancellationPredicate cancellation_ = nullptr;
    void* cancellationContext_ = nullptr;
    AsyncLeaseAcquire leaseAcquire_ = nullptr;
    void* leaseContext_ = nullptr;
    bool acquireAsyncLease(AsyncRequestLease* lease) const {
        if (lease == nullptr) return false;
        if (leaseAcquire_ == nullptr) return true; // Standalone host harness without a Core owner.
        return leaseAcquire_(leaseContext_, lease);
    }
};

/** @brief Callback-scoped writer for a bounded HTTP response.
 *
 * All mutation methods return a `Status` and the first terminal operation wins.
 * Callers must stop writing after an error or after ownership is deferred.
 */
class ResponseWriter {
public:
    /** @brief Construct a callback-scoped response writer.
     * @param request Active ESP-IDF request.
     * @param maxResponseBytes Maximum representation bytes accepted by the writer.
     * @param maxChunkBytes Maximum bytes accepted by one chunk operation.
     * @param cancellation Optional cooperative cancellation predicate.
     * @param cancellationContext Context passed to `cancellation`.
     */
    ResponseWriter(httpd_req_t* request,
                   size_t maxResponseBytes,
                   size_t maxChunkBytes,
                   CancellationPredicate cancellation = nullptr,
                   void* cancellationContext = nullptr);
    ResponseWriter(const ResponseWriter&) = delete;
    ResponseWriter& operator=(const ResponseWriter&) = delete;
    ResponseWriter(ResponseWriter&&) = delete;
    ResponseWriter& operator=(ResponseWriter&&) = delete;

    /** @brief Set the HTTP status line before output begins.
     * @param status NUL-terminated HTTP status line, such as `200 OK`.
     * @return `Ok` or the response-state/HTTPD error.
     */
    Status setStatus(const char* status);
    /** @brief Set the response Content-Type before output begins.
     * @param contentType NUL-terminated media type.
     * @return `Ok` or the response-state/HTTPD error.
     */
    Status setContentType(const char* contentType);
    /** @brief Set or replace a response header before output begins.
     * @param name NUL-terminated header name.
     * @param value NUL-terminated header value.
     * @return `Ok` or the response-state/HTTPD error.
     */
    Status setHeader(const char* name, const char* value);
    /** @brief Send a complete bounded response body.
     * @param data Body bytes; may be null only when `bytes` is zero.
     * @param bytes Body length.
     * @return Status indicating success, invalid state, limit violation, cancellation, or transport failure.
     */
    Status send(const void* data, size_t bytes);
    // Sends response headers for a representation of this size without a body.
    // Intended for HTTP HEAD responses; bytesSent() remains zero.
    /** @brief Send an HTTP HEAD response for a representation without sending its body.
     * @param representationBytes Entity length that a corresponding GET would send.
     * @return `Ok` or the response-state/HTTPD error. `bytesSent()` remains zero.
     */
    Status sendHeadResponse(size_t representationBytes);
    /** @brief Send a NUL-terminated text body as a complete response.
     * @param text Text body, not retained after this call.
     * @return `Ok` or the response-state, limit, cancellation, or transport error.
     */
    Status sendText(const char* text);
    /** @brief Send one chunk of a chunked response.
     * @param data Chunk bytes; may be null only when `bytes` is zero.
     * @param bytes Chunk length, no greater than `maxChunkBytes()`.
     * @return `Ok` or the response-state, limit, cancellation, or transport error.
     */
    Status sendChunk(const void* data, size_t bytes);
    /** @brief Finish a chunked response and finalize it.
     * @return `Ok` or the response-state, cancellation, or transport error.
     */
    Status finishChunks();
    /** @brief Abort the response; an already-sent response cannot be replaced.
     * @return Status from the terminal abort operation.
     */
    Status abort();
    /** @brief Return whether this writer has reached a terminal state.
     * @return `true` after completion, abort, failure, or deferred ownership.
     */
    bool isFinalized() const { return finalized_; }
    /** @brief Return whether terminal completion ownership was transferred to an async owner.
     * @return `true` after successful async completion deferral.
     */
    bool isCompletionDeferred() const { return deferred_; }
    /** @brief Return whether a response operation failed.
     * @return `true` after a failed response operation.
     */
    bool isFailed() const { return failed_; }
    /** @brief Check whether the request has been cancelled.
     * @return `true` when the cancellation predicate reports cancellation.
     */
    bool isCancelled() const {
        return cancellation_ != nullptr && cancellation_(cancellationContext_);
    }
    /** @brief Return bytes successfully committed to the response so far.
     * @return Committed response body bytes.
     */
    size_t bytesSent() const { return bytesSent_; }
    /** @brief Return the configured response representation limit.
     * @return Maximum representation bytes.
     */
    size_t maxResponseBytes() const { return maxResponseBytes_; }
    /** @brief Return the configured per-chunk limit.
     * @return Maximum chunk bytes.
     */
    size_t maxChunkBytes() const { return maxChunkBytes_; }

private:
    friend class AsyncHttpsSse;
    // Commits terminal ownership through the acquired Core lease. The request
    // must already have started its response. The lease commit is the single
    // ownership linearization point and must precede publication to a sender.
    Status deferCompletion(AsyncRequestLease& lease);
    httpd_req_t* request_;
    size_t maxResponseBytes_;
    size_t maxChunkBytes_;
    size_t bytesSent_;
    bool headersSent_;
    bool finalized_;
    bool failed_;
    bool deferred_;
    bool firstSendLogged_;
    CancellationPredicate cancellation_;
    void* cancellationContext_;
};

/** @brief Application route callback executed on a bounded request worker.
 *
 * Different requests may execute concurrently. The application owns and must
 * synchronize `userContext`; request and response objects are callback-scoped.
 */
using RouteCallback = void (*)(const RequestView& request,
                               ResponseWriter& response,
                               void* userContext);
/** @brief Receives one request-body chunk on a route worker.
 * @param data Borrowed chunk bytes, valid only for the callback.
 * @param bytes Chunk length.
 * @param offset Offset from the start of the request body.
 * @param finalChunk True for the final body chunk.
 * @param userContext Application-owned route context.
 * @return `Status::Ok` to continue; another status rejects the body and skips the route callback.
 */
using BodyChunkCallback = Status (*)(const uint8_t* data, size_t bytes,
                                     size_t offset, bool finalChunk,
                                     void* userContext);

/** @brief Registration settings for one HTTP method and URI. */
struct RouteConfig {
    httpd_method_t method = HTTP_GET;       /**< ESP-IDF method value. */
    const char* uri = nullptr;              /**< NUL-terminated URI; copied when registered. */
    size_t maxBodyBytes = 0;                /**< Route body limit; zero means no body is accepted. */
    BodyChunkCallback bodyChunkCallback = nullptr; /**< Optional streaming body callback. */
    RouteCallback callback = nullptr;       /**< Required route handler. */
    // Callback pointers and userContext are copied, not owned. They must stay
    // valid through stop(); callbacks for separate requests may run concurrently.
    void* userContext = nullptr;            /**< Borrowed application context; must outlive server stop. */
};

/** @brief Bounded asynchronous HTTPS server backed by ESP-IDF HTTPD/TLS.
 *
 * The application owns this object, callback storage, and TLS buffers. Configure
 * and register routes before `begin()`. Call `stop()` from a control task and
 * verify its result before releasing resources referenced by callbacks.
 */
class AsyncHttpsServer {
public:
    struct Impl;
    AsyncHttpsServer();
    ~AsyncHttpsServer();
    AsyncHttpsServer(const AsyncHttpsServer&) = delete;
    AsyncHttpsServer& operator=(const AsyncHttpsServer&) = delete;

    /** @brief Validate and copy server configuration before startup.
     * @param config Settings to validate and copy.
     * @return `Ok` or an argument, state, memory, or allocator error.
     */
    Status configure(const ServerConfig& config);
    /** @brief Register a route before startup; URI bytes are copied, callbacks are borrowed.
     * @param route Route method, URI, limits, callback, and borrowed context.
     * @return `Ok`, `RouteConflict`, `InvalidArgument`, `InvalidState`, `NoMemory`, or an IDF error.
     */
    Status addRoute(const RouteConfig& route);
    /** @brief Start HTTPS and the bounded request worker pool.
     * @return `Ok` when started; otherwise a validation, allocation, or IDF error.
     */
    Status begin();
    // Call outside a route callback. Stops admission and waits at most timeoutMs
    // for route callbacks/requests; stop async owners such as SSE first.
    /** @brief Stop admission and wait for active callbacks/request owners.
     * @param timeoutMs Maximum wait in milliseconds.
     * @return `Ok` when stopped; `Timeout` leaves cleanup pending for a later retry.
     * @pre Call outside a route callback; stop async owners such as SSE first.
     */
    Status stop(uint32_t timeoutMs = 5000);
    /** @brief Return whether the HTTPS listener is running.
     * @return `true` while the listener is active.
     */
    bool isRunning() const;
    /** @brief Return the most recent server initialization/HTTPD error.
     * @return Last stored Core status; this is not a per-request result.
     */
    Status lastError() const;

    // Process-wide policy. Call after PSRAM initialization and before Wi-Fi/TLS users.
    // The library does not undo or replace this policy during begin()/stop().
    /** @brief Install the process-wide PSRAM-only MbedTLS allocator policy.
     * @pre Initialize PSRAM first and call before Wi-Fi/TLS users.
     * @return `Ok` on success; no silent Internal-RAM fallback is installed.
     */
    static Status installMbedTlsPsramAllocator();
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    /** @brief Emit allocator placement diagnostics when diagnostics are enabled at build time. */
    void traceMemoryAllocations();
#endif

private:
    StaticSemaphore_t lifecycleMutexStorage_{};
    SemaphoreHandle_t lifecycleMutex_;
    Impl* impl_;
};

}  // namespace async_https

