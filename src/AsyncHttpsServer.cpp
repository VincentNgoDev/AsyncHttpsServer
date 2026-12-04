#include "AsyncHttpsServer.h"
#include "AsyncHttpsDiagnostics.h"
#include "AsyncHttpsMemory.h"
#include "RequestLifecycle.h"

#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <stdio.h>
#include <atomic>
#include <new>
#include <string.h>
#include <mbedtls/platform.h>

namespace async_https {
namespace {

struct RouteEntry;
struct WorkerStart {
    AsyncHttpsServer::Impl* owner;
    uint16_t index;
};

struct RequestContext {
    httpd_req_t* request;
    RouteEntry* route;
    int socket;
    detail::RequestLifecycle lifecycle;
    uint32_t deadlineAtMs;
};

struct RouteEntry {
    AsyncHttpsServer::Impl* owner;
    char* uri;
    httpd_method_t method;
    size_t maxBodyBytes;
    BodyChunkCallback bodyChunkCallback;
    RouteCallback callback;
    void* userContext;
};

void* tlsPsramCalloc(size_t count, size_t size) {
    if (size != 0 && count > static_cast<size_t>(-1) / size) return nullptr;
    return memory::allocatePsram(count * size, true);
}

void tlsPsramFree(void* ptr) { memory::releasePsram(ptr); }
std::atomic<uint8_t> tlsAllocatorState{0}; // 0=not installed, 1=installation in progress, 2=installed.

class LockGuard {
public:
    explicit LockGuard(SemaphoreHandle_t mutex)
        : mutex_(mutex), locked_(mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {}
    ~LockGuard() { if (locked_) xSemaphoreGive(mutex_); }
    bool locked() const { return locked_; }
    void unlock() { if (locked_) { xSemaphoreGive(mutex_); locked_ = false; } }
    bool lock() {
        if (!locked_) locked_ = mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE;
        return locked_;
    }
private:
    SemaphoreHandle_t mutex_;
    bool locked_;
};

void sendPlainError(httpd_req_t* request, const char* status, const char* message) {
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    httpd_resp_send(request, message, HTTPD_RESP_USE_STRLEN);
}

void closeUnreadRequestBody(httpd_req_t* request) {
    if (request != nullptr && request->content_len != 0) {
        const int socket = httpd_req_to_sockfd(request);
        if (socket >= 0) {
            httpd_sess_trigger_close(request->handle, socket);
        }
    }
}

bool sameRoute(const RouteEntry& entry, httpd_method_t method, const char* uri) {
    return entry.method == method && entry.uri != nullptr && strcmp(entry.uri, uri) == 0;
}

RequestState publicState(detail::RequestPhase phase) {
    switch (phase) {
        case detail::RequestPhase::Received: return RequestState::Received;
        case detail::RequestPhase::Queued: return RequestState::Queued;
        case detail::RequestPhase::Running: return RequestState::Running;
        case detail::RequestPhase::Responding: return RequestState::Responding;
        case detail::RequestPhase::Completed: return RequestState::Completed;
        case detail::RequestPhase::Cancelled: return RequestState::Cancelled;
        case detail::RequestPhase::TimedOut: return RequestState::TimedOut;
        case detail::RequestPhase::Failed: return RequestState::Failed;
    }
    return RequestState::Failed;
}

bool requestCancelled(void* opaque) {
    RequestContext* context = static_cast<RequestContext*>(opaque);
    if (context == nullptr) return true;
    if (context->lifecycle.cancelRequested()) return true;
    if (detail::RequestLifecycle::deadlineReached(millis(), context->deadlineAtMs)) {
        context->lifecycle.timeout();
        return true;
    }
    return context->lifecycle.terminal();
}

}  // namespace

struct AsyncHttpsServer::Impl {
    static const uint32_t kStopGate = 0x80000000U;
    ServerConfig config{};
    bool configured = false;
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    detail::AsyncOwnershipGate asyncOwnershipGate;
    std::atomic<uint32_t> routeEntryGate{0};
    Status error = Status::Ok;
    httpd_handle_t handle = nullptr;
    QueueHandle_t queue = nullptr;
    SemaphoreHandle_t requestSlots = nullptr;
    SemaphoreHandle_t workerExitSem = nullptr;
    RouteEntry* routes = nullptr;
    size_t routeCount = 0;
    TaskHandle_t* workers = nullptr;
    StaticTask_t* taskControls = nullptr;
    StackType_t** workerStacks = nullptr;
    WorkerStart* workerStarts = nullptr;
    uint16_t workerStorageCount = 0;
    uint16_t createdWorkers = 0;

    static void releaseAsyncLease(void* opaque) {
        Impl* self = static_cast<Impl*>(opaque);
        if (self != nullptr) self->asyncOwnershipGate.release();
    }

    static bool acquireAsyncLease(void* opaque, AsyncRequestLease* lease) {
        RequestContext* requestContext = static_cast<RequestContext*>(opaque);
        if (requestContext == nullptr || requestContext->route == nullptr || lease == nullptr) return false;
        Impl* self = requestContext->route->owner;
        if (self == nullptr) return false;
        if (!self->asyncOwnershipGate.tryAcquire()) return false;
        lease->context = self;
        lease->releaseCallback = &releaseAsyncLease;
        lease->transferContext = requestContext;
        lease->transferCallback = [](void* transferOpaque) -> bool {
            RequestContext* transferred = static_cast<RequestContext*>(transferOpaque);
            return transferred != nullptr && transferred->lifecycle.commitAsyncTransfer(
                millis(), transferred->deadlineAtMs);
        };
        return true;
    }

    bool claimStop() {
        return asyncOwnershipGate.claimStop();
    }

    bool enterRoute() {
        uint32_t observed = routeEntryGate.load(std::memory_order_acquire);
        for (;;) {
            if ((observed & kStopGate) != 0 || (observed & ~kStopGate) == kStopGate - 1) return false;
            if (routeEntryGate.compare_exchange_weak(observed, observed + 1,
                    std::memory_order_acq_rel, std::memory_order_acquire)) return true;
        }
    }

    void leaveRoute() { routeEntryGate.fetch_sub(1, std::memory_order_acq_rel); }

    uint16_t maxOutstanding() const {
        return static_cast<uint16_t>(config.workerCount + config.queueDepth);
    }

    bool isCurrentWorker() const {
        const TaskHandle_t current = xTaskGetCurrentTaskHandle();
        if (current == nullptr || workers == nullptr) return false;
        for (uint16_t i = 0; i < createdWorkers; ++i) if (workers[i] == current) return true;
        return false;
    }

    void traceAllocationInventory() {
        // Diagnostics-only snapshot, emitted by worker 0 when it handles a request.
        // Repeated snapshots allow read-only serial capture to start after boot.
        diagnostics::traceAllocation("server_impl", sizeof(Impl), this,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("route_table", sizeof(RouteEntry) * config.maxRoutes, routes,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        for (size_t i = 0; i < routeCount; ++i) {
            diagnostics::traceAllocation("route_uri", strlen(routes[i].uri) + 1, routes[i].uri,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        diagnostics::traceAllocation("worker_handles", sizeof(TaskHandle_t) * workerStorageCount,
                                     workers, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_stack_registry", sizeof(StackType_t*) * workerStorageCount,
                                     workerStacks, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_start_contexts", sizeof(WorkerStart) * workerStorageCount,
                                     workerStarts, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_tcb_array", sizeof(StaticTask_t) * workerStorageCount,
                                     taskControls, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        for (uint16_t i = 0; i < workerStorageCount; ++i) {
            char name[24];
            snprintf(name, sizeof(name), "worker_stack_%u", static_cast<unsigned>(i));
            diagnostics::traceAllocation(name, config.workerStackBytes, workerStacks[i],
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
        diagnostics::traceAllocation("request_queue_sdk_block", 0, queue,
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("request_slots_sdk_block", 0, requestSlots,
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_exit_sem_sdk_block", 0, workerExitSem,
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }

    static esp_err_t routeThunk(httpd_req_t* request) {
        if (request == nullptr || request->user_ctx == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }
        const int socket = httpd_req_to_sockfd(request);
        diagnostics::trace("HTTP_REQUEST", socket, static_cast<int>(request->method),
                           request->content_len, 0, request->uri);
        RouteEntry* route = static_cast<RouteEntry*>(request->user_ctx);
        Impl* self = route->owner;
        if (self == nullptr || !self->enterRoute()) {
            sendPlainError(request, "503 Service Unavailable", "Server stopping");
            closeUnreadRequestBody(request);
            return ESP_OK;
        }
        struct RouteExit { Impl* owner; ~RouteExit() { owner->leaveRoute(); } } routeExit{self};
        if (!self->running || self->queue == nullptr || self->requestSlots == nullptr) {
            sendPlainError(request, "503 Service Unavailable", "Server stopping");
            closeUnreadRequestBody(request);
            return ESP_OK;
        }
        if (xSemaphoreTake(self->requestSlots, 0) != pdTRUE) {
            diagnostics::trace("ADMISSION_REJECT", socket, static_cast<int>(Status::QueueFull),
                               0, 0, "request slots exhausted");
            sendPlainError(request, "503 Service Unavailable", "Request queue full");
            closeUnreadRequestBody(request);
            return ESP_OK;
        }

        RequestContext* context = memory::shouldFailRequestContextAllocation()
                                      ? nullptr
                                      : static_cast<RequestContext*>(
                                            memory::allocatePsram(sizeof(RequestContext)));
        if (context == nullptr) {
            xSemaphoreGive(self->requestSlots);
            diagnostics::trace("REQUEST_CONTEXT_ALLOC_FAIL", socket,
                               static_cast<int>(Status::NoMemory));
            sendPlainError(request, "503 Service Unavailable", "Request capacity unavailable");
            closeUnreadRequestBody(request);
            return ESP_OK;
        }
        diagnostics::traceAllocation("request_context", sizeof(RequestContext), context,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        new (context) RequestContext{};
        context->request = nullptr;
        context->route = route;
        context->socket = httpd_req_to_sockfd(request);
        context->deadlineAtMs = millis() + self->config.handlerTimeoutMs;
        const esp_err_t beginError = httpd_req_async_handler_begin(request, &context->request);
        if (beginError != ESP_OK) {
            memory::releasePsram(context);
            xSemaphoreGive(self->requestSlots);
            diagnostics::trace("ASYNC_HANDOFF_FAIL", socket, beginError);
            sendPlainError(request, "503 Service Unavailable", "Request handoff failed");
            closeUnreadRequestBody(request);
            return ESP_OK;
        }
        diagnostics::traceAllocation("httpd_async_request", sizeof(httpd_req_t), context->request, 0);
        if (!context->lifecycle.queue()) {
            context->lifecycle.finish(detail::RequestPhase::Failed);
            if (context->lifecycle.claimCompletion()) httpd_req_async_handler_complete(context->request);
            memory::releasePsram(context);
            xSemaphoreGive(self->requestSlots);
            return ESP_OK;
        }
        if (xQueueSend(self->queue, &context, 0) != pdTRUE) {
            diagnostics::trace("ASYNC_QUEUE_REJECT", context->socket,
                               static_cast<int>(Status::QueueFull), 0,
                               uxQueueMessagesWaiting(self->queue), request->uri);
            context->lifecycle.finish(detail::RequestPhase::Failed);
            sendPlainError(context->request, "503 Service Unavailable", "Request queue full");
            closeUnreadRequestBody(context->request);
            if (context->lifecycle.claimCompletion()) httpd_req_async_handler_complete(context->request);
            memory::releasePsram(context);
            xSemaphoreGive(self->requestSlots);
        }
        return ESP_OK;
    }

    static void workerThunk(void* argument) {
        WorkerStart* start = static_cast<WorkerStart*>(argument);
        Impl* self = start->owner;
        const uint16_t workerIndex = start->index;
        for (;;) {
            RequestContext* context = nullptr;
            if (xQueueReceive(self->queue, &context, portMAX_DELAY) != pdTRUE) {
                continue;
            }
            if (context == nullptr) {
                break;
            }
            self->serve(context, workerIndex);
        }
        diagnostics::trace("WORKER_STACK_HWM", -1, 0,
                           uxTaskGetStackHighWaterMark(nullptr), workerIndex,
                           "worker index; HWM bytes on S2/S3 byte-sized StackType_t");
        xSemaphoreGive(self->workerExitSem);
        // Keep the statically allocated TCB and stack under manager ownership.
        // stopWorkers() waits for eSuspended before deleting the task and then
        // releasing those buffers. Self-deleting here leaves the manager waiting
        // forever for a state that can no longer be reached.
        vTaskSuspend(nullptr);
    }

    void sendError(RequestContext* context, const char* status, const char* message) {
        httpd_resp_set_status(context->request, status);
        httpd_resp_set_type(context->request, "text/plain; charset=utf-8");
        httpd_resp_send(context->request, message, HTTPD_RESP_USE_STRLEN);
    }

    void complete(RequestContext* context) {
        if (context != nullptr && context->request != nullptr &&
            detail::workerMayComplete(context->lifecycle) && context->lifecycle.claimCompletion()) {
            const esp_err_t result = httpd_req_async_handler_complete(context->request);
            diagnostics::trace("ASYNC_COMPLETE", context->socket, result, 0, 0,
                               context->route == nullptr ? nullptr : context->route->uri);
            context->request = nullptr;
        }
    }

    void closeSocket(RequestContext* context, const char* reason) {
        if (context == nullptr || context->socket < 0 || handle == nullptr) return;
        const esp_err_t result = httpd_sess_trigger_close(handle, context->socket);
        diagnostics::trace("SOCKET_CLOSE_REQUEST", context->socket, result, 0, 0, reason);
    }

    void serve(RequestContext* context, uint16_t workerIndex) {
        httpd_req_t* request = context->request;
        size_t responseBytes = 0;
        context->lifecycle.start();
        diagnostics::trace("WORKER_START", context->socket,
                           static_cast<int>(publicState(context->lifecycle.phase())),
                           request->content_len, uxQueueMessagesWaiting(queue), request->uri);
        const size_t bodyLength = request->content_len;
        const size_t bodyLimit = context->route->maxBodyBytes < config.maxRequestBodyBytes
                                     ? context->route->maxBodyBytes
                                     : config.maxRequestBodyBytes;
        if (bodyLength > bodyLimit) {
            context->lifecycle.finish(detail::RequestPhase::Failed);
            sendError(context, "413 Payload Too Large", "Request body exceeds configured limit");
            closeSocket(context, "request body too large");
        } else {
            uint8_t* body = nullptr;
            if (bodyLength != 0) {
                body = memory::shouldFailRequestBodyAllocation()
                           ? nullptr
                           : static_cast<uint8_t*>(memory::allocatePsram(bodyLength));
                if (body == nullptr) {
                    context->lifecycle.finish(detail::RequestPhase::Failed);
                    sendError(context, "503 Service Unavailable", "Request memory unavailable");
                    diagnostics::trace("REQUEST_BODY_ALLOC_FAIL", context->socket,
                                       static_cast<int>(Status::NoMemory), bodyLength);
                    closeSocket(context, "request body allocation failed");
                }
            }
            if (body != nullptr) diagnostics::traceAllocation("request_body", bodyLength, body,
                                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (bodyLength == 0 || body != nullptr) {
                size_t received = 0;
                bool receiveFailed = false;
                bool bodyRejected = false;
                while (received < bodyLength) {
                    if (requestCancelled(context)) {
                        receiveFailed = true;
                        break;
                    }
                    const size_t remaining = bodyLength - received;
                    const size_t chunk = remaining > 512 ? 512 : remaining;
                    const int count = httpd_req_recv(request, reinterpret_cast<char*>(body + received), chunk);
                    if (count <= 0) {
                        receiveFailed = true;
                        break;
                    }
                    const size_t countBytes = static_cast<size_t>(count);
                    if (!context->lifecycle.accountBody(countBytes, bodyLimit)) {
                        bodyRejected = true;
                        break;
                    }
                    if (!bodyRejected && context->route->bodyChunkCallback != nullptr &&
                        context->route->bodyChunkCallback(body + received, countBytes, received,
                                                          received + countBytes == bodyLength,
                                                          context->route->userContext) != Status::Ok) {
                        bodyRejected = true;
                    }
                    received += static_cast<size_t>(count);
                }
                if (receiveFailed) {
                    const bool expired = detail::RequestLifecycle::deadlineReached(millis(), context->deadlineAtMs);
                    if (expired) context->lifecycle.timeout();
                    else context->lifecycle.cancel();
                    if (!expired) sendError(context, "408 Request Timeout", "Unable to read complete request body");
                    closeSocket(context, expired ? "request body deadline reached" : "request body receive failed");
                } else if (bodyRejected) {
                    context->lifecycle.finish(detail::RequestPhase::Failed);
                    sendError(context, "400 Bad Request", "Route rejected request body chunk");
                } else if (requestCancelled(context)) {
                    context->lifecycle.timeout();
                    closeSocket(context, "handler deadline reached before route callback");
                } else {
                    RequestView view;
                    view.method = static_cast<httpd_method_t>(request->method);
                    view.contentLength = bodyLength;
                    view.socket = context->socket;
                    view.deadlineAtMs = context->deadlineAtMs;
                    view.bindRequest(request, config.maxUriBytes, requestCancelled, context,
                                     &Impl::acquireAsyncLease, context,
                                     request->uri, body, received);
                    ResponseWriter response(request, config.maxResponseBytes, config.responseChunkBytes,
                                            requestCancelled, context);
                    context->lifecycle.beginResponse();
                    context->route->callback(view, response, context->route->userContext);
                    responseBytes = response.bytesSent();
                    if (detail::workerPostCallbackAction(context->lifecycle) ==
                        detail::WorkerPostCallbackAction::RelinquishToAsyncOwner) {
                        // The commit is independent of cancellation/deadline
                        // state after the callback. The new owner alone may
                        // complete the request or close its socket.
                        context->request = nullptr;
                    } else {
                        if (response.isFailed() || response.isCancelled()) {
                            if (detail::RequestLifecycle::deadlineReached(millis(), context->deadlineAtMs))
                                context->lifecycle.timeout();
                            else context->lifecycle.requestCancel();
                            closeSocket(context, "response writer failed");
                        } else if (!response.isFinalized()) {
                            if (response.bytesSent() != 0) {
                                response.finishChunks();
                            } else {
                                response.setStatus("500 Internal Server Error");
                                response.setContentType("text/plain; charset=utf-8");
                                response.sendText("Route callback returned without completing the response");
                            }
                            responseBytes = response.bytesSent();
                        }
                        if (responseBytes != 0 && !context->lifecycle.accountResponse(responseBytes, config.maxResponseBytes)) {
                            context->lifecycle.finish(detail::RequestPhase::Failed);
                            closeSocket(context, "response byte accounting exceeded bound");
                        } else if (detail::RequestLifecycle::deadlineReached(millis(), context->deadlineAtMs)) {
                            context->lifecycle.timeout();
                            closeSocket(context, "handler deadline reached");
                        } else if (response.isFailed() || response.isCancelled()) {
                            context->lifecycle.finish(detail::RequestPhase::Cancelled);
                        } else {
                            context->lifecycle.finish(detail::RequestPhase::Completed);
                        }
                    }
                }
            }
            memory::releasePsram(body);
        }
        diagnostics::trace("WORKER_DONE", context->socket,
                           static_cast<int>(publicState(context->lifecycle.phase())),
                           responseBytes, 0,
                           context->route == nullptr ? nullptr : context->route->uri);
        diagnostics::trace("WORKER_REQUEST_HWM", context->socket, workerIndex,
                           uxTaskGetStackHighWaterMark(nullptr), static_cast<uint32_t>(context->lifecycle.phase()),
                           context->route == nullptr ? nullptr : context->route->uri);
        complete(context);
        memory::releasePsram(context);
        xSemaphoreGive(requestSlots);
    }

    Status startWorkers() {
        const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        const size_t controlFreeBefore = heap_caps_get_free_size(internalCaps);
        queue = xQueueCreateWithCaps(config.queueDepth, sizeof(RequestContext*),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        requestSlots = xSemaphoreCreateCountingWithCaps(maxOutstanding(), maxOutstanding(),
                                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (queue == nullptr || requestSlots == nullptr) {
            return Status::NoMemory;
        }
        workers = static_cast<TaskHandle_t*>(memory::allocatePsram(sizeof(TaskHandle_t) * config.workerCount, true));
        workerStacks = static_cast<StackType_t**>(memory::allocatePsram(sizeof(StackType_t*) * config.workerCount, true));
        workerStarts = static_cast<WorkerStart*>(memory::allocatePsram(sizeof(WorkerStart) * config.workerCount, true));
        taskControls = static_cast<StaticTask_t*>(memory::allocateInternal(sizeof(StaticTask_t) * config.workerCount, true));
        diagnostics::traceAllocation("worker_handles", sizeof(TaskHandle_t) * config.workerCount, workers,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_stack_registry", sizeof(StackType_t*) * config.workerCount,
                                     workerStacks, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_start_contexts", sizeof(WorkerStart) * config.workerCount,
                                     workerStarts, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        diagnostics::traceAllocation("worker_tcb_array", sizeof(StaticTask_t) * config.workerCount,
                                     taskControls, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        workerStorageCount = config.workerCount;
        workerExitSem = xSemaphoreCreateCountingWithCaps(config.workerCount, 0,
                                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (workers == nullptr || workerStacks == nullptr || workerStarts == nullptr ||
            taskControls == nullptr || workerExitSem == nullptr) {
            return Status::NoMemory;
        }
        for (uint16_t i = 0; i < config.workerCount; ++i) {
            workerStacks[i] = static_cast<StackType_t*>(memory::allocateInternal(config.workerStackBytes, true));
            if (workerStacks[i] == nullptr) return Status::NoMemory;
            workerStarts[i] = WorkerStart{this, i};
            diagnostics::traceAllocation("worker_stack", config.workerStackBytes, workerStacks[i],
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            char name[configMAX_TASK_NAME_LEN];
            snprintf(name, sizeof(name), "shhttps-%u", static_cast<unsigned>(i));
            workers[i] = xTaskCreateStaticPinnedToCore(
                workerThunk, name, config.workerStackBytes, &workerStarts[i], config.workerPriority,
                workerStacks[i], &taskControls[i], config.workerCore);
            if (workers[i] == nullptr) {
                return Status::NoMemory;
            }
            createdWorkers = i + 1;
        }
        diagnostics::traceHeapDelta("worker_storage_and_control_create", controlFreeBefore,
                                    heap_caps_get_free_size(internalCaps), internalCaps);
        return Status::Ok;
    }

    void stopWorkers() {
        if (queue != nullptr) {
            for (uint16_t i = 0; i < createdWorkers; ++i) {
                RequestContext* stopToken = nullptr;
                xQueueSend(queue, &stopToken, portMAX_DELAY);
            }
            for (uint16_t i = 0; i < createdWorkers; ++i) {
                if (workerExitSem != nullptr) {
                    xSemaphoreTake(workerExitSem, portMAX_DELAY);
                }
            }
            for (uint16_t i = 0; i < createdWorkers; ++i) {
                while (eTaskGetState(workers[i]) != eSuspended) vTaskDelay(1);
                vTaskDelete(workers[i]);
            }
            vQueueDeleteWithCaps(queue);
            queue = nullptr;
        }
        if (requestSlots != nullptr) {
            vSemaphoreDeleteWithCaps(requestSlots);
            requestSlots = nullptr;
        }
        if (workerExitSem != nullptr) {
            vSemaphoreDeleteWithCaps(workerExitSem);
            workerExitSem = nullptr;
        }
        createdWorkers = 0;
        for (uint16_t i = 0; i < workerStorageCount; ++i) {
            memory::releaseInternal(workerStacks == nullptr ? nullptr : workerStacks[i]);
        }
        memory::releaseInternal(taskControls);
        memory::releasePsram(workerStacks);
        memory::releasePsram(workerStarts);
        memory::releasePsram(workers);
        taskControls = nullptr;
        workerStacks = nullptr;
        workerStarts = nullptr;
        workers = nullptr;
        workerStorageCount = 0;
    }

    Status startHttpd() {
        httpd_ssl_config_t ssl = HTTPD_SSL_CONFIG_DEFAULT();
        ssl.port_secure = config.port;
        ssl.httpd.max_open_sockets = config.maxOpenSockets;
        ssl.httpd.max_uri_handlers = config.maxRoutes;
        ssl.httpd.max_uri_len = config.maxUriBytes + 1;
        ssl.httpd.uri_match_fn = httpd_uri_match_wildcard;
        ssl.httpd.max_req_hdr_len = config.maxHeaderBytes;
        ssl.httpd.recv_wait_timeout = config.receiveTimeoutSeconds;
        ssl.httpd.send_wait_timeout = config.sendTimeoutSeconds;
        ssl.servercert = reinterpret_cast<const uint8_t*>(config.certificatePem);
        ssl.servercert_len = config.certificatePemBytes;
        ssl.prvtkey_pem = reinterpret_cast<const uint8_t*>(config.privateKeyPem);
        ssl.prvtkey_len = config.privateKeyPemBytes;
#if defined(CONFIG_LWIP_MAX_SOCKETS)
        char diagnosticDetail[96];
        snprintf(diagnosticDetail, sizeof(diagnosticDetail),
                 "lru=%u lwip_max=%d internal_reserved=3 stack=%u",
                 ssl.httpd.lru_purge_enable ? 1U : 0U, CONFIG_LWIP_MAX_SOCKETS,
                 static_cast<unsigned>(config.workerStackBytes));
#else
        char diagnosticDetail[] = "lru setting inherited from HTTPS default; lwip max unavailable";
#endif
        diagnostics::trace("HTTPS_CONFIG", -1, config.maxOpenSockets,
                           config.workerCount, config.queueDepth, diagnosticDetail);
        if (httpd_ssl_start(&handle, &ssl) != ESP_OK) {
            handle = nullptr;
            return Status::IdFError;
        }

        for (size_t routeIndex = 0; routeIndex < routeCount; ++routeIndex) {
            RouteEntry& route = routes[routeIndex];
            httpd_uri_t uri{};
            uri.uri = route.uri;
            uri.method = route.method;
            uri.handler = routeThunk;
            uri.user_ctx = &route;
            if (httpd_register_uri_handler(handle, &uri) != ESP_OK) {
                httpd_ssl_stop(handle);
                handle = nullptr;
                return Status::IdFError;
            }
        }
        return Status::Ok;
    }
};

AsyncHttpsServer::AsyncHttpsServer()
    : lifecycleMutex_(xSemaphoreCreateMutexStatic(&lifecycleMutexStorage_)), impl_(nullptr) {}

AsyncHttpsServer::~AsyncHttpsServer() {
    if (impl_ != nullptr) {
        const Status status = stop(5000);
        if (status == Status::Ok) {
            for (size_t i = 0; i < impl_->routeCount; ++i) memory::releasePsram(impl_->routes[i].uri);
            memory::releasePsram(impl_->routes);
            impl_->~Impl();
            memory::releasePsram(impl_);
        }
        // If an application callback did not return within the stop bound, keep Impl alive so
        // outstanding worker contexts never dereference freed state. Call stop() explicitly and
        // retry after the callback completes to avoid this best-effort destructor path.
        impl_ = nullptr;
    }
}

Status AsyncHttpsServer::configure(const ServerConfig& config) {
    if (config.certificatePem == nullptr ||
        config.privateKeyPem == nullptr || config.certificatePemBytes == 0 ||
        config.privateKeyPemBytes == 0 || config.port == 0 || config.maxOpenSockets == 0 ||
        config.workerCount == 0 || config.queueDepth == 0 || config.maxRoutes == 0 ||
        config.workerStackBytes < 2048 ||
        static_cast<uint32_t>(config.workerCount) + config.queueDepth > UINT16_MAX ||
        config.receiveTimeoutSeconds == 0 ||
        config.sendTimeoutSeconds == 0 || config.maxUriBytes == 0 || config.maxHeaderBytes == 0 ||
        config.maxRequestBodyBytes == 0 || config.maxResponseBytes == 0 ||
        config.responseChunkBytes == 0 || !detail::validHandlerTimeoutMs(config.handlerTimeoutMs) ||
        config.responseChunkBytes > config.maxResponseBytes) {
        return Status::InvalidArgument;
    }
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return Status::InvalidState;
    if (impl_ != nullptr && (impl_->stopping || impl_->isCurrentWorker())) return Status::InvalidState;
    if (impl_ != nullptr && (impl_->running || impl_->handle != nullptr || impl_->queue != nullptr ||
                             impl_->routeCount != 0)) return Status::InvalidState;
    if (config.maxUriBytes > CONFIG_HTTPD_MAX_URI_LEN ||
        config.maxHeaderBytes > CONFIG_HTTPD_MAX_REQ_HDR_LEN) {
        return Status::InvalidArgument;
    }
    if (!psramFound()) return Status::AllocatorUnavailable;
    if (impl_ == nullptr) {
        impl_ = static_cast<Impl*>(memory::allocatePsram(sizeof(Impl), true));
        if (impl_ == nullptr) return Status::NoMemory;
        diagnostics::traceAllocation("server_impl", sizeof(Impl), impl_,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        new (impl_) Impl{};
    }
    RouteEntry* routeTable = static_cast<RouteEntry*>(memory::allocatePsram(sizeof(RouteEntry) * config.maxRoutes));
    if (routeTable == nullptr) return Status::NoMemory;
    diagnostics::traceAllocation("route_table", sizeof(RouteEntry) * config.maxRoutes, routeTable,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    memory::releasePsram(impl_->routes);
    impl_->routes = routeTable;
    impl_->config = config;
    impl_->configured = true;
    impl_->error = Status::Ok;
    return Status::Ok;
}

Status AsyncHttpsServer::installMbedTlsPsramAllocator() {
#if defined(MBEDTLS_PLATFORM_MEMORY)
    uint8_t expected = 0;
    if (!tlsAllocatorState.compare_exchange_strong(expected, 1,
            std::memory_order_acq_rel, std::memory_order_acquire))
        return expected == 2 ? Status::Ok : Status::InvalidState;
    if (!psramFound()) {
        tlsAllocatorState.store(0, std::memory_order_release);
        return Status::AllocatorUnavailable;
    }
    const int result = mbedtls_platform_set_calloc_free(tlsPsramCalloc, tlsPsramFree);
    if (result != 0) {
        tlsAllocatorState.store(0, std::memory_order_release);
        return Status::IdFError;
    }
    tlsAllocatorState.store(2, std::memory_order_release);
    return Status::Ok;
#else
    return Status::AllocatorUnavailable;
#endif
}

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
void AsyncHttpsServer::traceMemoryAllocations() {
    LockGuard lifecycle(lifecycleMutex_);
    if (lifecycle.locked() && impl_ != nullptr && impl_->running && !impl_->stopping)
        impl_->traceAllocationInventory();
}
#endif

Status AsyncHttpsServer::addRoute(const RouteConfig& route) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return Status::InvalidState;
    if (impl_ != nullptr && (impl_->stopping || impl_->isCurrentWorker())) return Status::InvalidState;
    if (impl_ == nullptr || !impl_->configured || impl_->running || impl_->handle != nullptr ||
        impl_->queue != nullptr || route.uri == nullptr ||
        route.callback == nullptr || route.maxBodyBytes > impl_->config.maxRequestBodyBytes) {
        return Status::InvalidArgument;
    }
    const size_t uriBytes = strlen(route.uri);
    if (uriBytes == 0 || uriBytes > impl_->config.maxUriBytes || impl_->routeCount >= impl_->config.maxRoutes) {
        return Status::InvalidArgument;
    }
    for (size_t i = 0; i < impl_->routeCount; ++i) {
        const RouteEntry& existing = impl_->routes[i];
        if (sameRoute(existing, route.method, route.uri)) {
            return Status::RouteConflict;
        }
    }
    char* uriCopy = static_cast<char*>(memory::allocatePsram(uriBytes + 1));
    if (uriCopy == nullptr) return Status::NoMemory;
    diagnostics::traceAllocation("route_uri", uriBytes + 1, uriCopy,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    memcpy(uriCopy, route.uri, uriBytes + 1);
    RouteEntry& entry = impl_->routes[impl_->routeCount];
    new (&entry) RouteEntry{};
    entry.owner = impl_;
    entry.uri = uriCopy;
    entry.method = route.method;
    entry.maxBodyBytes = route.maxBodyBytes;
    entry.bodyChunkCallback = route.bodyChunkCallback;
    entry.callback = route.callback;
    entry.userContext = route.userContext;
    ++impl_->routeCount;
    return Status::Ok;
}

Status AsyncHttpsServer::begin() {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return Status::InvalidState;
    if (impl_ != nullptr && (impl_->stopping || impl_->isCurrentWorker())) return Status::InvalidState;
    if (tlsAllocatorState.load(std::memory_order_acquire) != 2 || impl_ == nullptr || !impl_->configured || impl_->running ||
        impl_->handle != nullptr || impl_->queue != nullptr || impl_->routeCount == 0) {
        return Status::InvalidState;
    }
    Status status = impl_->startWorkers();
    if (status != Status::Ok) {
        impl_->stopWorkers();
        impl_->error = status;
        return status;
    }
    impl_->asyncOwnershipGate.reset();
    impl_->routeEntryGate.store(0, std::memory_order_release);
    impl_->running = true;
    status = impl_->startHttpd();
    if (status != Status::Ok) {
        impl_->running = false;
        impl_->stopWorkers();
        impl_->error = status;
        return status;
    }
    impl_->stopping = false;
    return Status::Ok;
}

Status AsyncHttpsServer::stop(uint32_t timeoutMs) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return Status::InvalidState;
    if (impl_ == nullptr) {
        return Status::InvalidState;
    }
    if (impl_->stopping || impl_->isCurrentWorker()) return Status::InvalidState;
    if (!impl_->claimStop()) return Status::InvalidState;
    if (!impl_->running && impl_->handle == nullptr && impl_->queue == nullptr) {
        return Status::Ok;
    }
    impl_->routeEntryGate.fetch_or(Impl::kStopGate, std::memory_order_acq_rel);
    impl_->running = false;
    impl_->stopping = true;
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(timeoutMs);
    // Let callbacks already running on a request worker finish calls into this
    // object. Other lifecycle mutations observe stopping and fail before they
    // inspect worker handles or alter resources.
    lifecycle.unlock();
    while ((impl_->routeEntryGate.load(std::memory_order_acquire) & ~Impl::kStopGate) != 0) {
        if ((xTaskGetTickCount() - start) >= timeout) {
            if (!lifecycle.lock()) return Status::InvalidState;
            impl_->stopping = false;
            return Status::Timeout;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    while (impl_->requestSlots != nullptr &&
           uxSemaphoreGetCount(impl_->requestSlots) < impl_->maxOutstanding()) {
        if ((xTaskGetTickCount() - start) >= timeout) {
            if (!lifecycle.lock()) return Status::InvalidState;
            impl_->stopping = false;
            return Status::Timeout;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (impl_->handle != nullptr) {
        if (httpd_ssl_stop(impl_->handle) != ESP_OK) {
            if (!lifecycle.lock()) return Status::InvalidState;
            impl_->error = Status::IdFError;
            impl_->stopping = false;
            return Status::IdFError;
        }
        impl_->handle = nullptr;
    }
    impl_->stopWorkers();
    if (!lifecycle.lock()) return Status::InvalidState;
    impl_->stopping = false;
    return Status::Ok;
}

bool AsyncHttpsServer::isRunning() const {
    return impl_ != nullptr && impl_->running;
}

Status AsyncHttpsServer::lastError() const {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return Status::InvalidState;
    return impl_ == nullptr ? Status::InvalidState : impl_->error;
}

}  // namespace async_https

