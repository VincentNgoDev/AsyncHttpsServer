#include "AsyncHttpsSse.h"
#include "AsyncHttpsMemory.h"
#include "AsyncHttpsDiagnostics.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <esp_system.h>

#include <new>
#include <atomic>
#include <stdio.h>
#include <string.h>

namespace async_https {
namespace {

struct ClientSlot {
    SseClientQueue queue;
    SseEventRecord** events = nullptr;
    SseClientToken token{};
    httpd_req_t* request = nullptr;
    void* binding = nullptr;
    SseHooks hooks{};
    uint32_t resyncStartedAt = 0;
    uint32_t ackProgressAt = 0;
    uint32_t lastHeartbeatAt = 0;
    AsyncRequestLease requestLease{};
    char closeReason[32] = {};
    int16_t closeClass = 1;
    bool active = false;
    bool closeRequested = false;
};

enum SseCloseClass : int16_t {
    SseCloseServerInitiated = 1,
    SseCloseAckTimeout = 2,
    SseCloseSendFailedUnknown = 3,
    SseCloseInternalFailure = 4
};

void* allocateClientMemory(void*, size_t bytes) {
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const size_t freeBefore = heap_caps_get_free_size(caps);
#endif
    void* ptr = memory::allocatePsram(bytes);
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    diagnostics::traceAllocation("sse_event_or_payload", bytes, ptr, caps);
    diagnostics::traceHeapDelta("sse_queue_allocation", freeBefore,
                                heap_caps_get_free_size(caps), caps);
#endif
    return ptr;
}
void releaseClientMemory(void*, void* ptr) { memory::releasePsram(ptr); }

class LockGuard {
public:
    explicit LockGuard(SemaphoreHandle_t mutex, TickType_t timeout = portMAX_DELAY)
        : mutex_(mutex), locked_(mutex_ != nullptr && xSemaphoreTake(mutex_, timeout) == pdTRUE) {}
    ~LockGuard() { if (locked_) xSemaphoreGive(mutex_); }
    bool locked() const { return locked_; }
    bool lock() { if (!locked_ && mutex_ != nullptr) locked_ = xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE; return locked_; }
    void unlock() { if (locked_) { xSemaphoreGive(mutex_); locked_ = false; } }
private:
    SemaphoreHandle_t mutex_;
    bool locked_;
};

bool elapsed(uint32_t now, uint32_t since, uint32_t duration) {
    return static_cast<uint32_t>(now - since) >= duration;
}

}  // namespace

struct AsyncHttpsSse::Impl {
    SseConfig config{};
    ClientSlot* clients = nullptr;
    StaticSemaphore_t* mutexStorage = nullptr;
    SemaphoreHandle_t mutex = nullptr;
    SemaphoreHandle_t workerExit = nullptr;
    TaskHandle_t worker = nullptr;
    StaticTask_t* workerControl = nullptr;
    StackType_t* workerStack = nullptr;
    char* frameBuffer = nullptr;
    size_t frameBufferBytes = 0;
    std::atomic<bool> running{false};
    bool stopping = false; // Protected by AsyncHttpsSse::lifecycleMutex_.
#if defined(ASYNC_HTTPS_TEST_HOOKS)
    std::atomic<bool> workerPausedForTests{false};
#endif

    ClientSlot* find(const SseClientToken& token) {
        for (size_t i = 0; i < config.maxClients; ++i) {
            ClientSlot& c = clients[i];
            if (c.active && c.token.clientId == token.clientId &&
                c.token.streamId == token.streamId && c.token.epoch == token.epoch) return &c;
        }
        return nullptr;
    }

    static bool sameToken(const SseClientToken& a, const SseClientToken& b) {
        return a.clientId == b.clientId && a.streamId == b.streamId && a.epoch == b.epoch;
    }

    void release(ClientSlot& c) {
        c.queue.close();
        c.active = false;
        c.request = nullptr;
        c.requestLease = AsyncRequestLease{};
        c.binding = nullptr;
        c.hooks = SseHooks{};
        c.resyncStartedAt = 0;
        c.ackProgressAt = 0;
        c.lastHeartbeatAt = 0;
        c.closeClass = SseCloseServerInitiated;
        c.closeReason[0] = '\0';
        c.closeRequested = false;
    }

    bool completeEventSend(ClientSlot& client, uint32_t sequence, bool success) {
        SseQueueStats before{};
        if (success) before = client.queue.stats();
        if (!client.queue.completeSend(sequence, success)) return false;
        if (success && config.applicationAckEnabled) {
            const SseQueueStats after = client.queue.stats();
            const bool hadOutstanding = before.lastSent > before.lastAcknowledged;
            const bool hasOutstanding = after.lastSent > after.lastAcknowledged;
            if (!hadOutstanding && hasOutstanding) client.ackProgressAt = millis();
        }
        return success;
    }

    static void workerThunk(void* argument);
    void workerLoop();
    void scheduleClose(ClientSlot& client, const char* reason,
                       int16_t closeClass = SseCloseServerInitiated);
};

void AsyncHttpsSse::Impl::workerThunk(void* argument) {
    Impl* self = static_cast<Impl*>(argument);
    if (self != nullptr) {
        self->workerLoop();
        diagnostics::trace("SSE_WORKER_STACK_HWM", -1, 0,
                           uxTaskGetStackHighWaterMark(nullptr), 0,
                           "bytes from unused stack watermark");
        xSemaphoreGive(self->workerExit);
    }
    vTaskSuspend(nullptr);
}

void AsyncHttpsSse::Impl::workerLoop() {
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    diagnostics::trace("SSE_WORKER_CORE", -1, static_cast<int>(xPortGetCoreID()));
#endif
    while (running.load(std::memory_order_acquire)) {
#if defined(ASYNC_HTTPS_TEST_HOOKS)
        if (workerPausedForTests.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(config.servicePollMs));
            continue;
        }
#endif
        bool progressed = false;
        const uint32_t now = millis();
        for (size_t i = 0; i < config.maxClients && running.load(std::memory_order_acquire); ++i) {
            SseClientToken token{};
            httpd_req_t* request = nullptr;
            bool closing = false;
            bool sendHeartbeat = false;
            bool eventReady = false;
            int16_t closeClass = SseCloseServerInitiated;
            uint32_t sequence = 0;
            uint32_t lastSent = 0;
            uint32_t lastAcknowledged = 0;
            size_t frameBytes = 0;
            int socket = -1;
            AsyncRequestLease requestLease{};
            SseHooks hooks{};
            SseClientInfo info{};
            char reason[sizeof(clients[0].closeReason)] = {};
            {
                LockGuard lock(mutex, 0);
                if (!lock.locked()) continue;
                ClientSlot& client = clients[i];
                if (!client.active || client.request == nullptr) continue;
                request = client.request;
                socket = httpd_req_to_sockfd(request);
                token = client.token;
                if (client.closeRequested || client.queue.closed()) {
                    hooks = client.hooks;
                    info = SseClientInfo{client.token, client.binding};
                    const SseQueueStats stats = client.queue.stats();
                    lastSent = stats.lastSent;
                    lastAcknowledged = stats.lastAcknowledged;
                    closeClass = client.closeClass;
                    memcpy(reason, client.closeReason[0] == '\0' ? "closed" : client.closeReason,
                           sizeof(reason) - 1);
                    client.request = nullptr;
                    requestLease = client.requestLease;
                    release(client);
                    closing = true;
                } else {
                    const SseQueueStats queueStats = client.queue.stats();
                    if (config.applicationAckEnabled && !queueStats.resyncRequired &&
                        queueStats.lastSent > queueStats.lastAcknowledged &&
                        elapsed(now, client.ackProgressAt, config.acknowledgementTimeoutMs)) {
                        client.queue.markResync();
                        client.resyncStartedAt = now == 0 ? UINT32_MAX : now;
                    }
                    if (client.resyncStartedAt != 0 &&
                        elapsed(now, client.resyncStartedAt, config.resyncGraceMs)) {
                        scheduleClose(client, "ack-timeout-resync", SseCloseAckTimeout);
                    }
                    sendHeartbeat = !client.closeRequested && queueStats.queuedEvents == 0 &&
                        elapsed(now, client.lastHeartbeatAt, config.heartbeatIntervalMs);
                    SseEventRecord* event = nullptr;
                    if (!client.closeRequested && client.queue.takeNext(&event)) {
                        sequence = event->sequence;
                        const SseManagerStatus formatted = AsyncHttpsSse::formatEvent(
                            client.token, *event, frameBuffer, frameBufferBytes, &frameBytes);
                        if (formatted == SseManagerStatus::Ok) eventReady = true;
                        else {
                            client.queue.completeSend(sequence, false);
                            scheduleClose(client, "frame-format-failed", SseCloseInternalFailure);
                            sendHeartbeat = false;
                        }
                    }
                }
            }

            if (closing) {
                const esp_err_t terminalChunkResult = httpd_resp_send_chunk(request, nullptr, 0);
                const esp_err_t completeResult = httpd_req_async_handler_complete(request);
                requestLease.release();
                diagnostics::trace("SSE_STREAM_CLOSED", socket, closeClass, lastSent,
                                   lastAcknowledged, reason);
                diagnostics::trace("SSE_CLOSE_CHUNK_RESULT", socket, terminalChunkResult,
                                   lastSent, lastAcknowledged, reason);
                diagnostics::trace("SSE_ASYNC_COMPLETE_RESULT", socket, completeResult,
                                   lastSent, lastAcknowledged, reason);
                if (hooks.revoke != nullptr) hooks.revoke(info, reason, hooks.context);
                progressed = true;
                continue;
            }

            if (eventReady) {
                const esp_err_t sendResult = httpd_resp_send_chunk(request, frameBuffer,
                                                                    static_cast<ssize_t>(frameBytes));
                uint32_t lastAcknowledgedAfterSend = 0;
                bool sendFailureRecorded = false;
                {
                    LockGuard lock(mutex);
                    if (lock.locked()) {
                        ClientSlot* client = find(token);
                        if (client != nullptr) {
                            const bool sent = sendResult == ESP_OK;
                            completeEventSend(*client, sequence, sent);
                            if (sent) client->lastHeartbeatAt = millis();
                            else {
                                lastAcknowledgedAfterSend = client->queue.stats().lastAcknowledged;
                                scheduleClose(*client, "event-send-failed", SseCloseSendFailedUnknown);
                                sendFailureRecorded = true;
                            }
                        }
                    }
                }
                if (sendFailureRecorded) {
                    // ESP-IDF's HTTPS send path does not expose request-correlated
                    // evidence that would justify labeling this a peer disconnect.
                    diagnostics::trace("SSE_SEND_FAILED_UNKNOWN", socket, sendResult,
                                       sequence, lastAcknowledgedAfterSend,
                                       "transport-cause-unavailable");
                }
                progressed = true;
            } else if (sendHeartbeat) {
                static const char heartbeat[] = ": heartbeat\n\n";
                const esp_err_t sendResult = httpd_resp_send_chunk(request, heartbeat,
                                                                    sizeof(heartbeat) - 1);
                uint32_t lastAcknowledgedAfterHeartbeat = 0;
                bool heartbeatFailureRecorded = false;
                if (sendResult == ESP_OK) {
                    LockGuard lock(mutex, 0);
                    if (lock.locked()) {
                        ClientSlot* client = find(token);
                        if (client != nullptr) client->lastHeartbeatAt = millis();
                    }
                } else {
                    LockGuard lock(mutex, 0);
                    if (lock.locked()) {
                        ClientSlot* client = find(token);
                        if (client != nullptr) {
                            lastAcknowledgedAfterHeartbeat = client->queue.stats().lastAcknowledged;
                            scheduleClose(*client, "heartbeat-send-failed", SseCloseSendFailedUnknown);
                            heartbeatFailureRecorded = true;
                        }
                    }
                }
                if (heartbeatFailureRecorded) {
                    diagnostics::trace("SSE_HEARTBEAT_FAILED_UNKNOWN", socket, sendResult,
                                       0, lastAcknowledgedAfterHeartbeat,
                                       "transport-cause-unavailable");
                }
                progressed = true;
            }
        }
        if (!progressed) vTaskDelay(pdMS_TO_TICKS(config.servicePollMs));
    }
}

void AsyncHttpsSse::Impl::scheduleClose(ClientSlot& client, const char* reason,
                                        int16_t closeClass) {
    if (client.closeRequested) return;
    client.closeRequested = true;
    const char* text = reason == nullptr ? "closed" : reason;
    size_t i = 0;
    while (i + 1 < sizeof(client.closeReason) && text[i] != '\0') {
        client.closeReason[i] = text[i];
        ++i;
    }
    client.closeReason[i] = '\0';
    client.closeClass = closeClass;
}

AsyncHttpsSse::AsyncHttpsSse()
    : lifecycleMutex_(xSemaphoreCreateMutexStatic(&lifecycleMutexStorage_)), impl_(nullptr) {}

#if defined(ASYNC_HTTPS_TEST_HOOKS)
void AsyncHttpsSse::setWorkerPausedForTests(bool paused) {
    LockGuard lifecycle(lifecycleMutex_);
    if (lifecycle.locked() && impl_ != nullptr)
        impl_->workerPausedForTests.store(paused, std::memory_order_release);
}
#endif

AsyncHttpsSse::~AsyncHttpsSse() { stop(); }

SseManagerStatus AsyncHttpsSse::begin(const SseConfig& config) {
    if (config.maxClients == 0 || config.maxEventsPerClient == 0 ||
        config.maxQueuedBytesPerClient == 0 || config.maxEventBytes == 0 ||
        (config.applicationAckEnabled && config.acknowledgementTimeoutMs == 0) ||
        config.resyncGraceMs == 0 ||
        config.heartbeatIntervalMs == 0 || config.servicePollMs == 0 ||
        config.workerStackBytes == 0 || config.workerStackBytes % sizeof(StackType_t) != 0)
        return SseManagerStatus::InvalidArgument;
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked() || impl_ != nullptr) return SseManagerStatus::InvalidState;
    size_t frameBufferBytes = 0;
    if (!sseFrameBufferBytes(config.maxEventBytes, &frameBufferBytes) ||
        config.maxClients > SIZE_MAX / sizeof(ClientSlot) ||
        config.maxEventsPerClient > SIZE_MAX / sizeof(SseEventRecord*)) return SseManagerStatus::InvalidArgument;
    if (!memory::isPsramAvailable()) return SseManagerStatus::NoMemory;

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const size_t psramFreeBefore = heap_caps_get_free_size(psramCaps);
    const size_t internalFreeBefore = heap_caps_get_free_size(internalCaps);
#endif

    Impl* impl = static_cast<Impl*>(memory::allocatePsram(sizeof(Impl), true));
    if (impl == nullptr) return SseManagerStatus::NoMemory;
    new (impl) Impl{};
    impl->config = config;
    impl->clients = static_cast<ClientSlot*>(memory::allocatePsram(sizeof(ClientSlot) * config.maxClients, true));
    impl->mutexStorage = static_cast<StaticSemaphore_t*>(memory::allocateInternal(sizeof(StaticSemaphore_t), true));
    bool clientsConstructed = false;
    if (impl->clients != nullptr) {
        for (size_t i = 0; i < config.maxClients; ++i) new (&impl->clients[i]) ClientSlot{};
        clientsConstructed = true;
        for (size_t i = 0; i < config.maxClients; ++i) {
            impl->clients[i].events = static_cast<SseEventRecord**>(
                memory::allocatePsram(sizeof(SseEventRecord*) * config.maxEventsPerClient, true));
            if (impl->clients[i].events == nullptr) break;
        }
    }
    impl->mutex = impl->mutexStorage == nullptr ? nullptr : xSemaphoreCreateMutexStatic(impl->mutexStorage);
    impl->workerStack = static_cast<StackType_t*>(memory::allocateInternal(config.workerStackBytes, true));
    impl->workerControl = static_cast<StaticTask_t*>(memory::allocateInternal(sizeof(StaticTask_t), true));
    impl->frameBufferBytes = frameBufferBytes;
    impl->frameBuffer = static_cast<char*>(memory::allocatePsram(impl->frameBufferBytes));
    impl->workerExit = xSemaphoreCreateCountingWithCaps(1, 0, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    bool allEventSlotsAllocated = clientsConstructed;
    if (allEventSlotsAllocated) {
        for (size_t i = 0; i < config.maxClients; ++i) {
            if (impl->clients[i].events == nullptr) { allEventSlotsAllocated = false; break; }
        }
    }
    if (!allEventSlotsAllocated || impl->mutex == nullptr || impl->workerStack == nullptr ||
        impl->workerControl == nullptr || impl->frameBuffer == nullptr || impl->workerExit == nullptr) {
        if (impl->workerExit != nullptr) vSemaphoreDeleteWithCaps(impl->workerExit);
        memory::releasePsram(impl->frameBuffer);
        memory::releaseInternal(impl->workerControl);
        memory::releaseInternal(impl->workerStack);
        if (clientsConstructed) {
            for (size_t i = 0; i < config.maxClients; ++i) {
                SseEventRecord** events = impl->clients[i].events;
                impl->clients[i].~ClientSlot();
                memory::releasePsram(events);
            }
        }
        memory::releasePsram(impl->clients);
        memory::releaseInternal(impl->mutexStorage);
        impl->~Impl();
        memory::releasePsram(impl);
        return SseManagerStatus::NoMemory;
    }
    impl->running.store(true, std::memory_order_release);
    impl->worker = xTaskCreateStaticPinnedToCore(Impl::workerThunk, "ah-sse", 
        config.workerStackBytes / sizeof(StackType_t), impl, config.workerPriority,
        impl->workerStack, impl->workerControl, config.workerCore);
    if (impl->worker == nullptr) {
        impl->running.store(false, std::memory_order_release);
        vSemaphoreDeleteWithCaps(impl->workerExit);
        memory::releasePsram(impl->frameBuffer);
        memory::releaseInternal(impl->workerControl);
        memory::releaseInternal(impl->workerStack);
        for (size_t i = 0; i < config.maxClients; ++i) {
            SseEventRecord** events = impl->clients[i].events;
            impl->clients[i].~ClientSlot();
            memory::releasePsram(events);
        }
        memory::releasePsram(impl->clients);
        memory::releaseInternal(impl->mutexStorage);
        impl->~Impl();
        memory::releasePsram(impl);
        return SseManagerStatus::NoMemory;
    }
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    diagnostics::traceAllocation("sse_manager_impl", sizeof(Impl), impl, psramCaps);
    diagnostics::traceAllocation("sse_client_registry", sizeof(ClientSlot) * config.maxClients,
                                 impl->clients, psramCaps);
    diagnostics::traceAllocation("sse_mutex_storage", sizeof(StaticSemaphore_t), impl->mutexStorage,
                                 internalCaps);
    diagnostics::traceAllocation("sse_sender_stack", config.workerStackBytes, impl->workerStack,
                                 internalCaps);
    diagnostics::traceAllocation("sse_sender_tcb", sizeof(StaticTask_t), impl->workerControl,
                                 internalCaps);
    diagnostics::traceAllocation("sse_frame_buffer", impl->frameBufferBytes, impl->frameBuffer,
                                 psramCaps);
    diagnostics::traceAllocation("sse_worker_exit_sem", 0, impl->workerExit, internalCaps);
    for (size_t i = 0; i < config.maxClients; ++i) {
        diagnostics::traceAllocation("sse_event_pointer_table",
                                     sizeof(SseEventRecord*) * config.maxEventsPerClient,
                                     impl->clients[i].events, psramCaps);
    }
    diagnostics::traceHeapDelta("sse_manager_begin_psram", psramFreeBefore,
                                heap_caps_get_free_size(psramCaps), psramCaps);
    diagnostics::traceHeapDelta("sse_manager_begin_internal", internalFreeBefore,
                                heap_caps_get_free_size(internalCaps), internalCaps);
#endif
    impl_ = impl;
    ++lifecycleGeneration_;
    return SseManagerStatus::Ok;
}

SseManagerStatus AsyncHttpsSse::registerClient(void* binding, const SseHooks& hooks, SseClientToken* token) {
    if (token == nullptr) return SseManagerStatus::InvalidArgument;
    SseClientToken candidate{};
    candidate.clientId = esp_random();
    candidate.streamId = esp_random();
    candidate.epoch = esp_random();
    if (candidate.clientId == 0) candidate.clientId = 1;
    if (candidate.streamId == 0) candidate.streamId = 1;
    if (candidate.epoch == 0) candidate.epoch = 1;
    SseClientInfo proposed{candidate, binding};
    // Admission hooks are application callbacks. Do not hold the manager
    // lifecycle lock while invoking them; a hook may safely query or revoke
    // another client without recursively deadlocking this manager.
    if (hooks.admit != nullptr && !hooks.admit(proposed, hooks.context)) return SseManagerStatus::Closed;

    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseManagerStatus::InvalidState;
    if (impl_ == nullptr) return SseManagerStatus::InvalidState;
    LockGuard lock(impl_->mutex);
    if (!lock.locked() || !impl_->running) return SseManagerStatus::InvalidState;
    for (size_t i = 0; i < impl_->config.maxClients; ++i) {
        ClientSlot& c = impl_->clients[i];
        if (c.active && c.token.clientId == candidate.clientId) return SseManagerStatus::Closed;
        if (c.active) continue;
        if (!c.queue.initialize(c.events, impl_->config.maxEventsPerClient,
                                impl_->config.maxQueuedBytesPerClient,
                                candidate.streamId, candidate.epoch, binding,
                                allocateClientMemory, releaseClientMemory, nullptr)) {
            return SseManagerStatus::NoMemory;
        }
        c.token = candidate;
        c.binding = binding;
        c.hooks = hooks;
        c.resyncStartedAt = 0;
        c.ackProgressAt = millis();
        c.active = true;
        *token = candidate;
        return SseManagerStatus::Ok;
    }
    return SseManagerStatus::Closed;
}

SseManagerStatus AsyncHttpsSse::openStream(const RequestView& request, ResponseWriter& response,
                                           void* binding, const SseHooks& hooks,
                                           SseClientToken* token,
                                           SseResumeResult* resumeResult) {
    if (request.request_ == nullptr || token == nullptr ||
        response.request_ == nullptr) return SseManagerStatus::InvalidArgument;
    char lastEventId[SSE_LAST_EVENT_ID_MAX_BYTES + 1] = {};
    const Status headerStatus = request.copyHeaderValue("Last-Event-ID", lastEventId, sizeof(lastEventId));
    if (headerStatus != Status::Ok && headerStatus != Status::NotFound) return SseManagerStatus::InvalidArgument;

    SseClientToken candidate{};
    const SseManagerStatus registered = registerClient(binding, hooks, &candidate);
    if (registered != SseManagerStatus::Ok) return registered;
    const SseResumeResult resume = validateLastEventId(candidate,
        headerStatus == Status::Ok ? lastEventId : nullptr);
    if (resume == SseResumeResult::Invalid) {
        closeClient(candidate, "invalid-last-event-id");
        return SseManagerStatus::InvalidArgument;
    }

    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked() || impl_ == nullptr) {
        lifecycle.unlock();
        closeClient(candidate, "manager-stopping");
        return SseManagerStatus::InvalidState;
    }

    if (response.setStatus("200 OK") != Status::Ok ||
        response.setContentType("text/event-stream; charset=utf-8") != Status::Ok ||
        response.setHeader("Cache-Control", "no-cache, no-store") != Status::Ok ||
        response.setHeader("X-Accel-Buffering", "no") != Status::Ok ||
        response.sendChunk(": connected\n\n", sizeof(": connected\n\n") - 1) != Status::Ok) {
        lifecycle.unlock();
        closeClient(candidate, "stream-open-failed");
        return SseManagerStatus::InvalidState;
    }

    bool associated = false;
    {
        LockGuard lock(impl_->mutex);
        if (lock.locked() && impl_->running) {
            ClientSlot* client = impl_->find(candidate);
            if (client != nullptr) {
                // The sender observes request only while holding this mutex.
                // Commit Core terminal ownership before publishing the request
                // handle to the sender. Cancellation after this point belongs
                // to the SSE owner, never to the old worker.
                AsyncRequestLease requestLease{};
                if (request.acquireAsyncLease(&requestLease) &&
                    response.deferCompletion(requestLease) == Status::Ok) {
                    request.revokeRequestAccess();
                    client->request = request.request_;
                    client->requestLease = requestLease;
                    client->lastHeartbeatAt = millis();
                    associated = true;
                } else requestLease.release();
            }
        }
    }
    if (!associated) {
        lifecycle.unlock();
        closeClient(candidate, "manager-stopping");
        return SseManagerStatus::InvalidState;
    }
    *token = candidate;
    if (resumeResult != nullptr) *resumeResult = resume;
    return SseManagerStatus::Ok;
}

SsePublishResult AsyncHttpsSse::publish(const SseClientToken& token, const SseEventSpec& event) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SsePublishResult::Busy;
    if (impl_ == nullptr || event.dataBytes > impl_->config.maxEventBytes) return SsePublishResult::Invalid;
    SseHooks hooks{}; SseClientInfo info{}; bool notify = false;
    SsePublishResult result = SsePublishResult::Closed;
    {
#if defined(ASYNC_HTTPS_TEST_HOOKS)
        if (publishLockTestHook_ != nullptr && !publishLockTestHook_(publishLockTestContext_))
            return SsePublishResult::Busy;
#endif
        LockGuard lock(impl_->mutex, 0);
        if (!lock.locked()) return SsePublishResult::Busy;
        ClientSlot* c = impl_->find(token);
        if (c == nullptr) return SsePublishResult::Closed;
        result = c->queue.publish(event);
        const SseQueueStats stats = c->queue.stats();
        if (stats.resyncRequired && c->resyncStartedAt == 0) {
            const uint32_t now = millis();
            c->resyncStartedAt = now == 0 ? UINT32_MAX : now;
        }
        if (result == SsePublishResult::Closed) {
            if (c->request != nullptr) {
                impl_->scheduleClose(*c, "queue-overflow", SseCloseServerInitiated);
            } else {
                info = SseClientInfo{c->token, c->binding}; hooks = c->hooks;
                impl_->release(*c); notify = true;
            }
        }
    }
    if (notify && hooks.revoke != nullptr) {
        lifecycle.unlock();
        hooks.revoke(info, "queue-overflow", hooks.context);
    }
    return result;
}

SsePublishResult AsyncHttpsSse::broadcast(const SseEventSpec& event) {
    if (!SseClientQueue::validEventSpec(event)) return SsePublishResult::Invalid;
    size_t clientCount = 0;
    uint64_t generation = 0;
    {
        LockGuard lifecycle(lifecycleMutex_);
        if (!lifecycle.locked()) return SsePublishResult::Busy;
        if (impl_ == nullptr || impl_->stopping) return SsePublishResult::Closed;
        if (event.dataBytes > impl_->config.maxEventBytes) return SsePublishResult::Invalid;
        clientCount = impl_->config.maxClients;
        generation = lifecycleGeneration_;
    }

    bool any = false;
    bool accepted = false;
    bool partial = false;
    bool busy = false;
    for (size_t i = 0; i < clientCount; ++i) {
        SseHooks hooks{};
        SseClientInfo info{};
        bool notify = false;
        bool lifecycleChanged = false;
        {
            LockGuard lifecycle(lifecycleMutex_);
            if (!lifecycle.locked()) {
                partial = true;
                busy = true;
                break;
            }
            if (lifecycleGeneration_ != generation || impl_ == nullptr || impl_->stopping) {
                lifecycleChanged = true;
            } else if (i >= impl_->config.maxClients) {
                // A generation must have a stable capacity. Keep this guard so a
                // future lifecycle change cannot turn a stale index into an OOB read.
                lifecycleChanged = true;
            } else {
#if defined(ASYNC_HTTPS_TEST_HOOKS)
                if (broadcastLockTestHook_ != nullptr &&
                    !broadcastLockTestHook_(i, broadcastLockTestContext_)) {
                    partial = true;
                    busy = true;
                    continue;
                }
#endif
                LockGuard lock(impl_->mutex, 0);
                if (!lock.locked()) {
                    partial = true;
                    busy = true;
                    continue;
                }
                ClientSlot& client = impl_->clients[i];
                if (!client.active) continue;
                any = true;
                const SsePublishResult result = client.queue.publish(event);
                const SseQueueStats stats = client.queue.stats();
                if (stats.resyncRequired && client.resyncStartedAt == 0) {
                    const uint32_t now = millis();
                    client.resyncStartedAt = now == 0 ? UINT32_MAX : now;
                }
                if (result == SsePublishResult::Closed) {
                    if (client.request != nullptr) {
                        impl_->scheduleClose(client, "queue-overflow", SseCloseServerInitiated);
                    } else {
                        info = SseClientInfo{client.token, client.binding};
                        hooks = client.hooks;
                        impl_->release(client);
                        notify = true;
                    }
                }
                if (result == SsePublishResult::Queued || result == SsePublishResult::Coalesced)
                    accepted = true;
                else
                    partial = true;
            }
        }
        if (lifecycleChanged) return accepted || partial ? SsePublishResult::Partial
                                                         : SsePublishResult::Closed;
        if (notify && hooks.revoke != nullptr) {
            // Application code may stop/restart the manager. It must run with
            // both the lifecycle and client mutexes released.
            hooks.revoke(info, "queue-overflow", hooks.context);
        }
    }
    if (!accepted && busy) return SsePublishResult::Busy;
    if (!any) return SsePublishResult::Closed;
    if (partial) return SsePublishResult::Partial;
    return accepted ? SsePublishResult::Queued : SsePublishResult::Closed;
}

SseManagerStatus AsyncHttpsSse::takeNextEvent(const SseClientToken& token, char* output,
                                         size_t outputBytes, size_t* writtenBytes,
                                         uint32_t* sequence) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseManagerStatus::InvalidState;
    if (impl_ == nullptr || output == nullptr || outputBytes == 0 || writtenBytes == nullptr || sequence == nullptr)
        return SseManagerStatus::InvalidArgument;
    LockGuard lock(impl_->mutex);
    if (!lock.locked()) return SseManagerStatus::InvalidState;
    size_t requiredBytes = 0;
    if (!sseFrameBufferBytes(impl_->config.maxEventBytes, &requiredBytes) || outputBytes < requiredBytes)
        return SseManagerStatus::BufferTooSmall;
    ClientSlot* c = impl_->find(token);
    if (c == nullptr) return SseManagerStatus::NotFound;
    SseEventRecord* event = nullptr;
    if (!c->queue.takeNext(&event)) return c->queue.closed() ? SseManagerStatus::Closed : SseManagerStatus::NotFound;
    const SseManagerStatus status = formatEvent(token, *event, output, outputBytes, writtenBytes);
    *sequence = event->sequence;
    if (status != SseManagerStatus::Ok) c->queue.completeSend(event->sequence, false);
    return status;
}

SseManagerStatus AsyncHttpsSse::completeEventSend(const SseClientToken& token, uint32_t sequence, bool success) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseManagerStatus::InvalidState;
    if (impl_ == nullptr) return SseManagerStatus::InvalidState;
    SseHooks hooks{}; SseClientInfo info{}; bool notify = false;
    {
        LockGuard lock(impl_->mutex);
        if (!lock.locked()) return SseManagerStatus::InvalidState;
        ClientSlot* c = impl_->find(token);
        if (c == nullptr) return SseManagerStatus::NotFound;
        if (!impl_->completeEventSend(*c, sequence, success)) {
            if (!success) {
                if (c->request != nullptr) {
                    impl_->scheduleClose(*c, "event-send-failed", SseCloseSendFailedUnknown);
                } else {
                    info = SseClientInfo{c->token, c->binding}; hooks = c->hooks;
                    impl_->release(*c); notify = true;
                }
            } else return SseManagerStatus::InvalidArgument;
        }
    }
    if (notify && hooks.revoke != nullptr) {
        lifecycle.unlock();
        hooks.revoke(info, "send-failure", hooks.context);
    }
    return success ? SseManagerStatus::Ok : SseManagerStatus::Closed;
}

SseAckResult AsyncHttpsSse::acknowledge(const SseClientToken& token, uint32_t sequence, void* binding) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseAckResult::Closed;
    if (impl_ == nullptr) return SseAckResult::Closed;
    LockGuard lock(impl_->mutex);
    if (!lock.locked()) return SseAckResult::Closed;
    ClientSlot* c = impl_->find(token);
    if (c == nullptr) return SseAckResult::Closed;
    if (!impl_->config.applicationAckEnabled) return SseAckResult::Disabled;
    const SseAckResult result = c->queue.acknowledge(token.streamId, token.epoch, sequence, binding);
    if (result == SseAckResult::Accepted) c->ackProgressAt = millis();
    return result;
}

SseResumeResult AsyncHttpsSse::validateLastEventId(const SseClientToken& token, const char* lastEventId) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseResumeResult::Invalid;
    if (impl_ == nullptr) return SseResumeResult::Invalid;
    LockGuard lock(impl_->mutex);
    if (!lock.locked()) return SseResumeResult::Invalid;
    ClientSlot* c = impl_->find(token);
    return c == nullptr ? SseResumeResult::Invalid : c->queue.validateResumeHint(lastEventId);
}

SseManagerStatus AsyncHttpsSse::closeClient(const SseClientToken& token, const char* reason) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseManagerStatus::InvalidState;
    if (impl_ == nullptr) return SseManagerStatus::InvalidState;
    SseHooks hooks{}; SseClientInfo info{}; bool notify = false;
    {
        LockGuard lock(impl_->mutex);
        if (!lock.locked()) return SseManagerStatus::InvalidState;
        ClientSlot* c = impl_->find(token);
        if (c == nullptr) return SseManagerStatus::NotFound;
        hooks = c->hooks; info = SseClientInfo{c->token, c->binding};
        if (c->request != nullptr) impl_->scheduleClose(*c, reason == nullptr ? "revoked" : reason);
        else { impl_->release(*c); notify = true; }
    }
    if (notify && hooks.revoke != nullptr) {
        lifecycle.unlock();
        hooks.revoke(info, reason == nullptr ? "revoked" : reason, hooks.context);
    }
    return SseManagerStatus::Ok;
}

size_t AsyncHttpsSse::pollTimeouts(uint32_t nowMs) {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return 0;
    if (impl_ == nullptr) return 0;
    size_t expired = 0;
    for (size_t i = 0; i < impl_->config.maxClients; ++i) {
        SseHooks hooks{}; SseClientInfo info{}; bool notify = false;
        {
            LockGuard lock(impl_->mutex);
            if (!lock.locked()) continue;
            ClientSlot& c = impl_->clients[i];
            if (!c.active) continue;
            const SseQueueStats stats = c.queue.stats();
            if (impl_->config.applicationAckEnabled && !stats.resyncRequired &&
                stats.lastSent > stats.lastAcknowledged &&
                elapsed(nowMs, c.ackProgressAt, impl_->config.acknowledgementTimeoutMs)) {
                c.queue.markResync(); c.resyncStartedAt = nowMs == 0 ? UINT32_MAX : nowMs;
            }
            if (c.resyncStartedAt != 0 && elapsed(nowMs, c.resyncStartedAt, impl_->config.resyncGraceMs)) {
                if (c.request != nullptr) {
                    impl_->scheduleClose(c, "ack-timeout-resync", SseCloseAckTimeout);
                    ++expired;
                } else {
                    hooks = c.hooks; info = SseClientInfo{c.token, c.binding};
                    impl_->release(c); notify = true; ++expired;
                }
            }
        }
        if (notify && hooks.revoke != nullptr) {
            lifecycle.unlock();
            hooks.revoke(info, "ack-timeout-resync", hooks.context);
            return expired;
        }
    }
    return expired;
}

SseManagerStatus AsyncHttpsSse::getClientStats(const SseClientToken& token, SseQueueStats* output) const {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseManagerStatus::InvalidState;
    if (impl_ == nullptr || output == nullptr) return SseManagerStatus::InvalidArgument;
    LockGuard lock(impl_->mutex);
    if (!lock.locked()) return SseManagerStatus::InvalidState;
    ClientSlot* c = impl_->find(token);
    if (c == nullptr) return SseManagerStatus::NotFound;
    *output = c->queue.stats();
    return SseManagerStatus::Ok;
}

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
void AsyncHttpsSse::traceMemoryAllocations() const {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked() || impl_ == nullptr) return;
    const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    diagnostics::traceAllocation("sse_manager_impl", sizeof(Impl), impl_, psramCaps);
    diagnostics::traceAllocation("sse_client_registry",
                                 sizeof(ClientSlot) * impl_->config.maxClients,
                                 impl_->clients, psramCaps);
    diagnostics::traceAllocation("sse_mutex_storage", sizeof(StaticSemaphore_t),
                                 impl_->mutexStorage, internalCaps);
    diagnostics::traceAllocation("sse_sender_stack", impl_->config.workerStackBytes,
                                 impl_->workerStack, internalCaps);
    diagnostics::traceAllocation("sse_sender_tcb", sizeof(StaticTask_t),
                                 impl_->workerControl, internalCaps);
    if (impl_->worker != nullptr) {
        diagnostics::trace("SSE_WORKER_STACK_HWM_LIVE", -1, 0,
                           uxTaskGetStackHighWaterMark(impl_->worker),
                           impl_->config.workerStackBytes,
                           "bytes free now; aux=stack bytes requested");
    }
    diagnostics::traceAllocation("sse_frame_buffer", impl_->frameBufferBytes,
                                 impl_->frameBuffer, psramCaps);
    diagnostics::traceAllocation("sse_worker_exit_sem", 0, impl_->workerExit, internalCaps);
    for (size_t i = 0; i < impl_->config.maxClients; ++i) {
        diagnostics::traceAllocation("sse_event_pointer_table",
                                     sizeof(SseEventRecord*) * impl_->config.maxEventsPerClient,
                                     impl_->clients[i].events, psramCaps);
    }
    const size_t psramFree = heap_caps_get_free_size(psramCaps);
    const size_t internalFree = heap_caps_get_free_size(internalCaps);
    diagnostics::trace("SSE_MEMORY_SNAPSHOT", -1, 0, psramFree,
                       static_cast<uint32_t>(internalFree),
                       "bytes field=free_psram, aux=free_internal; live objects listed above");
}
#endif

SseManagerStatus AsyncHttpsSse::stop() {
    LockGuard lifecycle(lifecycleMutex_);
    if (!lifecycle.locked()) return SseManagerStatus::InvalidState;
    if (impl_ == nullptr) return SseManagerStatus::Ok;
    Impl* impl = impl_;
    // A revocation hook runs on the sender task. Waiting for workerExit from
    // that task would self-deadlock; leave cleanup to an external caller.
    if (impl->worker == xTaskGetCurrentTaskHandle()) return SseManagerStatus::InvalidState;
    if (impl->stopping) return SseManagerStatus::InvalidState;
    impl->stopping = true;
    ++lifecycleGeneration_;
    {
        LockGuard lock(impl->mutex);
        if (!lock.locked()) return SseManagerStatus::InvalidState;
        impl->running.store(false, std::memory_order_release);
    }
    if (impl->worker != nullptr) {
        // The sender may be completing an application revoke callback which
        // re-enters this manager. Let that callback acquire lifecycleMutex_
        // before waiting for task termination.
        lifecycle.unlock();
        xSemaphoreTake(impl->workerExit, portMAX_DELAY);
        while (eTaskGetState(impl->worker) != eSuspended) vTaskDelay(1);
        if (!lifecycle.lock()) return SseManagerStatus::InvalidState;
        vTaskDelete(impl->worker);
        impl->worker = nullptr;
    }

    for (size_t i = 0; i < impl->config.maxClients; ++i) {
        SseHooks hooks{}; SseClientInfo info{}; httpd_req_t* request = nullptr; bool notify = false;
        AsyncRequestLease requestLease{};
        {
            LockGuard lock(impl->mutex);
            if (lock.locked() && impl->clients[i].active) {
                ClientSlot& c = impl->clients[i]; hooks = c.hooks;
                info = SseClientInfo{c.token, c.binding}; request = c.request;
                requestLease = c.requestLease;
                impl->release(c); notify = true;
            }
        }
        if (request != nullptr) {
            httpd_resp_send_chunk(request, nullptr, 0);
            httpd_req_async_handler_complete(request);
            requestLease.release();
        }
        if (notify && hooks.revoke != nullptr) {
            lifecycle.unlock();
            hooks.revoke(info, "server-stop", hooks.context);
            if (!lifecycle.lock()) return SseManagerStatus::InvalidState;
        }
    }
    for (size_t i = 0; i < impl->config.maxClients; ++i) {
        SseEventRecord** events = impl->clients[i].events;
        impl->clients[i].~ClientSlot();
        memory::releasePsram(events);
    }
    vSemaphoreDeleteWithCaps(impl->workerExit);
    vSemaphoreDelete(impl->mutex);
    memory::releasePsram(impl->frameBuffer);
    memory::releaseInternal(impl->workerStack);
    memory::releaseInternal(impl->workerControl);
    memory::releaseInternal(impl->mutexStorage);
    memory::releasePsram(impl->clients);
    impl->~Impl(); memory::releasePsram(impl); impl_ = nullptr;
    return SseManagerStatus::Ok;
}

SseManagerStatus AsyncHttpsSse::formatEvent(const SseClientToken& token,
                                            const SseEventRecord& event,
                                            char* output, size_t outputBytes,
                                            size_t* writtenBytes) {
    if (output == nullptr || outputBytes == 0 || writtenBytes == nullptr || token.streamId == 0 || token.epoch == 0)
        return SseManagerStatus::InvalidArgument;
    size_t used = 0;
    const int idBytes = snprintf(output, outputBytes, "id: %lu-%lu-%lu\nevent: %s\n",
                                 static_cast<unsigned long>(token.streamId),
                                 static_cast<unsigned long>(token.epoch),
                                 static_cast<unsigned long>(event.sequence), event.name);
    if (idBytes < 0 || static_cast<size_t>(idBytes) >= outputBytes) return SseManagerStatus::BufferTooSmall;
    used = static_cast<size_t>(idBytes);
    if (event.dataBytes == 0) {
        static const char emptyData[] = "data: \n\n";
        if (sizeof(emptyData) - 1 > outputBytes - used) return SseManagerStatus::BufferTooSmall;
        memcpy(output + used, emptyData, sizeof(emptyData) - 1); used += sizeof(emptyData) - 1;
    } else {
        size_t lineStart = 0;
        for (size_t i = 0; i <= event.dataBytes; ++i) {
            if (i != event.dataBytes && event.data[i] != '\n' && event.data[i] != '\r') continue;
            static const char prefix[] = "data: ";
            const size_t lineBytes = i - lineStart;
            if (sizeof(prefix) - 1 + lineBytes + 1 > outputBytes - used) return SseManagerStatus::BufferTooSmall;
            memcpy(output + used, prefix, sizeof(prefix) - 1); used += sizeof(prefix) - 1;
            memcpy(output + used, event.data + lineStart, lineBytes); used += lineBytes;
            output[used++] = '\n';
            if (i < event.dataBytes && event.data[i] == '\r' && i + 1 < event.dataBytes && event.data[i + 1] == '\n') ++i;
            lineStart = i + 1;
        }
        if (1 > outputBytes - used) return SseManagerStatus::BufferTooSmall;
        output[used++] = '\n';
    }
    *writtenBytes = used;
    return SseManagerStatus::Ok;
}

}  // namespace async_https
