/** @file AsyncHttpsSse.h
 * @brief Public bounded server-sent-event API.
 */
#pragma once

#include "AsyncHttpsSseCore.h"
#include "AsyncHttpsServer.h"

#include <stddef.h>
#include <stdint.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace async_https {

/** @brief Result of SSE manager lifecycle and client-management operations. */
enum class SseManagerStatus : uint8_t {
    Ok,             /**< Operation succeeded. */
    InvalidArgument,/**< A required pointer, capacity, or event value is invalid. */
    InvalidState,   /**< Operation is incompatible with the manager lifecycle. */
    NoMemory,       /**< Required bounded storage could not be allocated. */
    NotFound,       /**< Client token does not identify an active client. */
    Closed,         /**< Stream or manager is closed. */
    BufferTooSmall, /**< Caller output buffer cannot hold the framed event. */
};

/** @brief Explicit memory, queue, ACK, heartbeat, and sender-task limits for SSE.
 *
 * Capacities must be non-zero. The application should budget these values
 * together with the Core socket/worker limits. Application ACK is disabled by
 * default and is enabled only when explicitly requested.
 */
struct SseConfig {
    size_t maxClients = 0;                   /**< Maximum simultaneous SSE streams. */
    size_t maxEventsPerClient = 0;           /**< Maximum queued event records per client. */
    size_t maxQueuedBytesPerClient = 0;      /**< Maximum accounted queue bytes per client. */
    size_t maxEventBytes = 0;                /**< Maximum payload bytes in one event. */
    bool applicationAckEnabled = false;      /**< Enable explicit application ACK validation. */
    uint32_t acknowledgementTimeoutMs = 0;    /**< Time allowed for an outstanding ACK before revocation. */
    uint32_t resyncGraceMs = 0;              /**< Grace interval before revoking a client requiring resync. */
    uint32_t heartbeatIntervalMs = 0;         /**< Heartbeat interval; zero disables heartbeat frames. */
    uint32_t servicePollMs = 0;               /**< Sender-task queue/service poll interval. */
    uint16_t workerStackBytes = 0;            /**< Sender task stack size in bytes. */
    uint8_t workerPriority = 0;                /**< FreeRTOS sender task priority. */
    BaseType_t workerCore = tskNO_AFFINITY;    /**< FreeRTOS sender task affinity. */
};

/** @brief Opaque identity for a client subscription and one stream epoch. */
struct SseClientToken {
    uint32_t clientId = 0; /**< Manager-local client identity. */
    uint32_t streamId = 0; /**< Stream identifier used to reject stale tokens. */
    uint32_t epoch = 0;    /**< Stream generation used for resume/ACK validation. */
};

/** @brief Client identity and application binding passed to lifecycle hooks. */
struct SseClientInfo {
    SseClientToken token{}; /**< Opaque client/stream token. */
    void* binding = nullptr; /**< Borrowed application binding supplied at subscription. */
};

/** @brief Admission hook called synchronously before accepting an SSE client.
 * @param client Client token and borrowed binding.
 * @param context Application hook context.
 * @return `true` to admit the client.
 */
using SseAdmissionHook = bool (*)(const SseClientInfo& client, void* context);
/** @brief Revocation hook called after a stream is revoked or closed.
 * @param client Revoked client token and borrowed binding.
 * @param reason NUL-terminated reason string, valid only for the callback.
 * @param context Application hook context.
 */
using SseRevocationHook = void (*)(const SseClientInfo& client, const char* reason, void* context);

/** @brief Application admission/revocation callbacks and their shared context.
 *
 * Callbacks run without the manager data mutex held. They must be thread-safe,
 * return promptly, and must not call a blocking manager stop from the sender task.
 */
struct SseHooks {
    // admit runs synchronously in the registerClient/openStream caller context.
    // revoke may run in the sender task or the caller of closeClient/timeout/stop.
    // Both run without the manager mutex held, must be thread-safe and return promptly.
    SseAdmissionHook admit = nullptr;   /**< Optional synchronous admission callback. */
    SseRevocationHook revoke = nullptr; /**< Optional revocation callback. */
    void* context = nullptr;             /**< Borrowed callback context. */
};

/** @brief Bounded server-sent event manager with one sender task.
 *
 * The manager owns its queue/event storage and request leases after a successful
 * `openStream()`. Stop this manager before stopping the Core server. Hooks and
 * bindings are borrowed and must remain valid until clients are revoked.
 */
class AsyncHttpsSse {
public:
    struct Impl;
    AsyncHttpsSse();
    ~AsyncHttpsSse();
    AsyncHttpsSse(const AsyncHttpsSse&) = delete;
    AsyncHttpsSse& operator=(const AsyncHttpsSse&) = delete;

    // Capacities are mandatory. application ACK is off unless explicitly enabled.
    /** @brief Validate capacities, allocate bounded storage, and start the sender task.
     * @param config Non-zero bounded queue, payload, client, and sender-task limits.
     * @return `Ok` when started; otherwise invalid settings, lifecycle state, or allocation failure.
     */
    SseManagerStatus begin(const SseConfig& config);
    /** @brief Register an application-bound client without opening an HTTP stream.
     * @param binding Borrowed application identity associated with the subscription.
     * @param hooks Admission and revocation callbacks; copied, but their context is borrowed.
     * @param token Receives the opaque token required by subsequent operations.
     * @return `Ok` on registration; otherwise invalid state/arguments or capacity exhaustion.
     */
    SseManagerStatus registerClient(void* binding, const SseHooks& hooks, SseClientToken* token);
    // Starts a persistent SSE response and transfers the request clone created
    // by AsyncHttpsServer into this manager's single bounded sender task.
    /** @brief Transfer an HTTP request into a persistent SSE response.
     * @param request Callback-scoped Core request view.
     * @param response Callback-scoped Core response writer.
     * @param binding Borrowed application binding for this client.
     * @param hooks Admission and revocation callbacks.
     * @param token Receives the new opaque client/stream token.
     * @param resumeResult Optional result describing reconnect-hint handling.
     * @return Manager status; on success the manager owns the deferred request lease.
     */
    SseManagerStatus openStream(const RequestView& request, ResponseWriter& response,
                                void* binding, const SseHooks& hooks,
                                SseClientToken* token,
                                SseResumeResult* resumeResult = nullptr);
    /** @brief Queue an event for one client token. The result reports admission, not delivery.
     * @param token Active client token.
     * @param event Event data and bounded queue policy.
     * @return Admission result such as `Queued`, `Coalesced`, `Dropped`, or `Closed`.
     */
    SsePublishResult publish(const SseClientToken& token, const SseEventSpec& event);
    /** @brief Broadcast an event to all registered clients and report partial admission accurately.
     * @param event Event data and bounded queue policy.
     * @return Aggregate result; `Partial` records that at least one client accepted the event
     *         before another client could not be processed.
     */
    SsePublishResult broadcast(const SseEventSpec& event);
    // Copies the next framed SSE event into caller-owned bounded storage. The
    // queue retains the in-flight record until completeEventSend() reports outcome.
    /** @brief Copy the next framed event to caller-owned storage for a sender implementation.
     * @param token Active client token.
     * @param output Destination frame buffer.
     * @param outputBytes Destination capacity in bytes.
     * @param writtenBytes Receives the frame length; may be null if not needed.
     * @param sequence Receives the event sequence; may be null if not needed.
     * @return `Ok` when a frame was copied, `NotFound`/`Closed` for inactive streams,
     *         or `BufferTooSmall` when the destination cannot hold the frame.
     */
    SseManagerStatus takeNextEvent(const SseClientToken& token, char* output,
                              size_t outputBytes, size_t* writtenBytes,
                              uint32_t* sequence);
    /** @brief Record the send result for an in-flight event sequence.
     * @param token Active client token.
     * @param sequence Sequence returned by `takeNextEvent()`.
     * @param success True only when the transport accepted the complete frame.
     * @return `Ok` when recorded; otherwise the token/sequence is stale or the stream is closed.
     */
    SseManagerStatus completeEventSend(const SseClientToken& token, uint32_t sequence, bool success);
    /** @brief Validate and record an application ACK for a sent sequence.
     * @param token Active client token.
     * @param sequence Event sequence acknowledged by the application.
     * @param binding Application identity supplied at subscription; must match the client.
     * @return ACK validation result, including accepted, duplicate, stale, or rejected outcomes.
     */
    SseAckResult acknowledge(const SseClientToken& token, uint32_t sequence, void* binding);
    /** @brief Validate a browser `Last-Event-ID` for the current token and resync state.
     * @param token Active client token.
     * @param lastEventId NUL-terminated encoded resume identifier, or null when absent.
     * @return Resume validation result; this validates continuity and may require a fresh
     *         snapshot. It does not replay historical events.
     */
    SseResumeResult validateLastEventId(const SseClientToken& token, const char* lastEventId);
    /** @brief Close a client registration and request revocation of its stream.
     * An open HTTP stream is closed asynchronously by the sender task; request-lease
     * and client storage cleanup finish when that task processes the close. A client
     * registered without an open stream is released immediately.
     * @param token Active client token.
     * @param reason Optional NUL-terminated reason passed to the revocation hook.
     * @return `Ok` when closure is accepted; otherwise `NotFound` or an invalid-state result.
     */
    SseManagerStatus closeClient(const SseClientToken& token, const char* reason);
    /** @brief Process ACK and resynchronization deadlines at the supplied wrap-aware tick value.
     * @param nowMs Current wrap-aware millisecond tick value.
     * @return Number of client streams acted on by this poll.
     */
    size_t pollTimeouts(uint32_t nowMs);
    /** @brief Copy a synchronized snapshot of queue and ACK counters for one active client.
     * @param token Active client token.
     * @param output Receives a snapshot of queue counters and state.
     * @return `Ok` when copied; otherwise invalid output, missing client, or closed stream.
     */
    SseManagerStatus getClientStats(const SseClientToken& token, SseQueueStats* output) const;
    /** @brief Revoke clients, stop the sender task, and release manager-owned resources.
     * @return `Ok` after cleanup; a timeout/error leaves cleanup pending for a later retry.
     */
    SseManagerStatus stop();
#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
    /** @brief Emit SSE allocation placement diagnostics when diagnostics are enabled.
     * Writes to the configured log backend; has no return value.
     */
    void traceMemoryAllocations() const;
#endif
    /** @brief Format one event record into caller-owned bounded SSE wire storage.
     * @param token Client token whose identifiers are used in the wire frame.
     * @param event Event fields and payload to encode.
     * @param output Destination buffer.
     * @param outputBytes Destination capacity in bytes.
     * @param writtenBytes Receives encoded byte count.
     * @return `Ok` when formatted; otherwise invalid fields or insufficient output capacity.
     */
    static SseManagerStatus formatEvent(const SseClientToken& token,
                                        const SseEventRecord& event,
                                        char* output, size_t outputBytes,
                                        size_t* writtenBytes);

private:
#if defined(ASYNC_HTTPS_TEST_HOOKS)
    friend struct AsyncHttpsSseTestAccess;
    void setWorkerPausedForTests(bool paused);
    bool (*broadcastLockTestHook_)(size_t, void*) = nullptr;
    void* broadcastLockTestContext_ = nullptr;
    bool (*publishLockTestHook_)(void*) = nullptr;
    void* publishLockTestContext_ = nullptr;
#endif
    StaticSemaphore_t lifecycleMutexStorage_{};
    SemaphoreHandle_t lifecycleMutex_;
    Impl* impl_;
    uint64_t lifecycleGeneration_ = 0;
};

}  // namespace async_https
