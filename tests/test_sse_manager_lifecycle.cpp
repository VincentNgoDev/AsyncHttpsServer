#include "AsyncHttpsSse.h"
#include "freertos/semphr.h"
#include "RequestLifecycle.h"
#include "esp_http_server.h"
#include "stub_runtime.h"
#include "AsyncHttpsDiagnostics.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <thread>
#include <type_traits>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": " #expr "\n"; \
    std::exit(1); \
} } while (0)

using namespace async_https;

namespace async_https {
struct AsyncHttpsSseTestAccess {
    static void setBroadcastLockHook(AsyncHttpsSse& manager,
                                     bool (*hook)(size_t, void*), void* context) {
        manager.broadcastLockTestHook_ = hook;
        manager.broadcastLockTestContext_ = context;
    }
    static void setPublishLockHook(AsyncHttpsSse& manager,
                                   bool (*hook)(void*), void* context) {
        manager.publishLockTestHook_ = hook;
        manager.publishLockTestContext_ = context;
    }
    static void pauseWorker(AsyncHttpsSse& manager) {
        manager.setWorkerPausedForTests(true);
    }
};
}

static_assert(!std::is_copy_constructible<RequestView>::value,
              "RequestView must not duplicate a revocable request capability");
static_assert(!std::is_copy_constructible<ResponseWriter>::value,
              "ResponseWriter must not duplicate the response ownership capability");

namespace {
SseConfig config() {
    SseConfig c{};
    c.maxClients = 2;
    c.maxEventsPerClient = 3;
    c.maxQueuedBytesPerClient = 256;
    c.maxEventBytes = 128;
    c.applicationAckEnabled = true;
    c.acknowledgementTimeoutMs = 60000;
    c.resyncGraceMs = 60000;
    c.heartbeatIntervalMs = 60000;
    c.servicePollMs = 1;
    c.workerStackBytes = 4096;
    c.workerPriority = 1;
    return c;
}

struct HookState {
    std::atomic<unsigned> admissions{0};
    std::atomic<unsigned> revocations{0};
    std::atomic<unsigned> reentrantQueries{0};
    std::atomic<unsigned> reentrantRevocations{0};
    std::atomic<bool> tryStopFromRevoke{false};
    std::atomic<bool> restartWithOneClientFromRevoke{false};
    std::atomic<SseManagerStatus> stopFromRevoke{SseManagerStatus::Ok};
    std::atomic<SseManagerStatus> restartFromRevoke{SseManagerStatus::Ok};
    std::mutex mutex;
    std::condition_variable changed;
    bool blockAdmission = false;
    bool releaseAdmission = false;
    bool blockRevocation = false;
    bool releaseRevocation = false;
    AsyncHttpsSse* manager = nullptr;
};

bool admitHook(const SseClientInfo& info, void* opaque) {
    HookState* state = static_cast<HookState*>(opaque);
    ++state->admissions;
    if (state->manager != nullptr) {
        SseQueueStats stats{};
        if (state->manager->getClientStats(info.token, &stats) == SseManagerStatus::NotFound)
            ++state->reentrantQueries;
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    state->changed.notify_all();
    if (state->blockAdmission) state->changed.wait(lock, [&] { return state->releaseAdmission; });
    return true;
}

void revokeHook(const SseClientInfo& info, const char*, void* opaque) {
    HookState* state = static_cast<HookState*>(opaque);
    ++state->revocations;
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->changed.notify_all();
        if (state->blockRevocation)
            state->changed.wait(lock, [&] { return state->releaseRevocation; });
    }
    if (state->tryStopFromRevoke.load() && state->manager != nullptr)
        state->stopFromRevoke = state->manager->stop();
    if (state->restartWithOneClientFromRevoke.load() && state->manager != nullptr) {
        const SseManagerStatus stopped = state->manager->stop();
        SseConfig reduced = config();
        reduced.maxClients = 1;
        state->restartFromRevoke = stopped == SseManagerStatus::Ok
            ? state->manager->begin(reduced) : stopped;
    }
    if (state->manager != nullptr) {
        SseQueueStats stats{};
        if (state->manager->getClientStats(info.token, &stats) == SseManagerStatus::NotFound)
            ++state->reentrantRevocations;
    }
}

SseHooks makeHooks(HookState& state) { return SseHooks{admitHook, revokeHook, &state}; }

SseEventSpec event(const char* payload, SsePriority priority = SsePriority::Normal,
                   SseDropPolicy policy = SseDropPolicy::NonDroppable,
                   bool stateRelevant = true, const char* key = nullptr, const char* kind = nullptr) {
    return SseEventSpec{"state-update", payload, std::strlen(payload), priority, policy,
                        key, kind, stateRelevant};
}

uint32_t diagnosticWriteCount() {
    diagnostics::Event one{};
    uint32_t writes = 0;
    diagnostics::copyRecentEvents(&one, 1, &writes);
    return writes;
}

std::vector<diagnostics::Event> diagnosticsSince(uint32_t firstSequence) {
    diagnostics::Event recent[64]{};
    const size_t count = diagnostics::copyRecentEvents(recent, 64);
    std::vector<diagnostics::Event> result;
    for (size_t i = 0; i < count; ++i) {
        if (recent[i].sequence >= firstSequence) result.push_back(recent[i]);
    }
    return result;
}

const diagnostics::Event* findDiagnostic(const std::vector<diagnostics::Event>& events,
                                         const char* stage) {
    for (const diagnostics::Event& event : events) {
        if (std::strcmp(event.stage, stage) == 0) return &event;
    }
    return nullptr;
}

SseManagerStatus open(AsyncHttpsSse& manager, httpd_req_t& request, HookState& state,
                      SseClientToken* token, SseResumeResult* resume = nullptr) {
    RequestView view{};
    view.bindRequest(&request, 64);
    ResponseWriter response(&request, 4096, 1024);
    return manager.openStream(view, response, &request, makeHooks(state), token, resume);
}

SsePublishResult publishUntilQueued(AsyncHttpsSse& manager, const SseClientToken& token,
                                   const SseEventSpec& spec, unsigned timeoutMs = 1000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    SsePublishResult result = SsePublishResult::Busy;
    do {
        result = manager.publish(token, spec);
        if (result != SsePublishResult::Busy) return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    return result;
}

SsePublishResult broadcastUntilNotBusy(AsyncHttpsSse& manager, const SseEventSpec& spec,
                                        unsigned timeoutMs = 1000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    SsePublishResult result = SsePublishResult::Busy;
    do {
        result = manager.broadcast(spec);
        if (result != SsePublishResult::Busy) return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    return result;
}

void pauseWorker(AsyncHttpsSse& manager) {
    AsyncHttpsSseTestAccess::pauseWorker(manager);
}

struct CoreHandoffState {
    async_https::detail::RequestLifecycle lifecycle;
    async_https::detail::AsyncOwnershipGate gate;
    std::atomic<unsigned> cancelChecks{0};
    std::atomic<unsigned> leaseReleases{0};
    std::atomic<unsigned> transferAttempts{0};
    uint32_t now = 100;
    uint32_t deadline = 200;
    unsigned cancelAtCheck = 0;
    bool failLeaseAcquisition = false;
    bool expireAtTransfer = false;

    CoreHandoffState() {
        CHECK(lifecycle.queue());
        CHECK(lifecycle.start());
        CHECK(lifecycle.beginResponse());
    }
};

bool coreRequestCancelled(void* opaque) {
    CoreHandoffState* state = static_cast<CoreHandoffState*>(opaque);
    const unsigned check = state->cancelChecks.fetch_add(1) + 1;
    if (state->cancelAtCheck != 0 && check >= state->cancelAtCheck) {
        state->lifecycle.requestCancel();
        return true;
    }
    return state->lifecycle.cancelRequested();
}

bool acquireCoreHandoffLease(void* opaque, AsyncRequestLease* lease) {
    CoreHandoffState* state = static_cast<CoreHandoffState*>(opaque);
    if (state == nullptr || lease == nullptr || state->failLeaseAcquisition || !state->gate.tryAcquire())
        return false;
    lease->context = state;
    lease->releaseCallback = [](void* releaseOpaque) {
        CoreHandoffState* released = static_cast<CoreHandoffState*>(releaseOpaque);
        released->gate.release();
        ++released->leaseReleases;
    };
    lease->transferContext = state;
    lease->transferCallback = [](void* transferOpaque) {
        CoreHandoffState* transfer = static_cast<CoreHandoffState*>(transferOpaque);
        ++transfer->transferAttempts;
        const uint32_t commitTime = transfer->expireAtTransfer ? transfer->deadline : transfer->now;
        return transfer->lifecycle.commitAsyncTransfer(commitTime, transfer->deadline);
    };
    return true;
}

SseManagerStatus openWithCoreHandoff(AsyncHttpsSse& manager, httpd_req_t& request,
                                     CoreHandoffState& state, ResponseWriter& response,
                                     SseClientToken* token, RequestView* viewStorage = nullptr) {
    RequestView localView{};
    RequestView& view = viewStorage == nullptr ? localView : *viewStorage;
    view.bindRequest(&request, 64, coreRequestCancelled, &state,
                     acquireCoreHandoffLease, &state, "/events", nullptr, 0);
    const SseHooks noHooks{};
    return manager.openStream(view, response, &request, noHooks, token);
}

bool coreWorkerMayComplete(CoreHandoffState& state, httpd_req_t& request) {
    if (!async_https::detail::workerMayComplete(state.lifecycle) ||
        !state.lifecycle.claimCompletion()) return false;
    httpd_req_async_handler_complete(&request);
    return true;
}

bool waitUntil(const std::function<bool()>& predicate, unsigned timeoutMs = 1000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}

void waitForHeldSend(httpd_req_t& request) {
    std::unique_lock<std::mutex> lock(request.mutex);
    CHECK(request.changed.wait_for(lock, std::chrono::seconds(1), [&] { return request.eventSendEntered; }));
}

void releaseHeldSend(httpd_req_t& request) {
    {
        std::lock_guard<std::mutex> lock(request.mutex);
        request.releaseHeldSend = true;
    }
    request.changed.notify_all();
}

void test_real_manager_two_client_isolation_and_nonblocking_publish() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    HookState slowHooks{}, fastHooks{};
    slowHooks.manager = &manager;
    fastHooks.manager = &manager;
    httpd_req_t slowRequest{}, fastRequest{};
    SseClientToken slow{}, fast{};
    CHECK(open(manager, slowRequest, slowHooks, &slow) == SseManagerStatus::Ok);
    CHECK(open(manager, fastRequest, fastHooks, &fast) == SseManagerStatus::Ok);
    CHECK(slow.streamId != fast.streamId && slow.epoch != fast.epoch);

    {
        std::lock_guard<std::mutex> lock(slowRequest.mutex);
        slowRequest.holdNextEventSend = true;
    }
    CHECK(publishUntilQueued(manager, slow, event("slow")) == SsePublishResult::Queued);
    waitForHeldSend(slowRequest);

    const auto started = std::chrono::steady_clock::now();
    CHECK(publishUntilQueued(manager, fast, event("fast")) == SsePublishResult::Queued);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(100));
    SseQueueStats slowStats{}, fastStats{};
    CHECK(manager.getClientStats(slow, &slowStats) == SseManagerStatus::Ok);
    CHECK(manager.getClientStats(fast, &fastStats) == SseManagerStatus::Ok);
    CHECK(slowStats.sent == 0 && fastStats.queuedEvents == 1);

    releaseHeldSend(slowRequest);
    CHECK(waitUntil([&] { return slowRequest.eventChunks.load() == 1 && fastRequest.eventChunks.load() == 1; }));
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

void test_application_ack_is_opt_in_and_timeout_starts_after_first_send() {
    {
        AsyncHttpsSse manager;
        SseConfig cfg = config();
        cfg.applicationAckEnabled = false;
        cfg.acknowledgementTimeoutMs = 0;
        CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
        pauseWorker(manager);
        HookState state{};
        SseClientToken token{};
        CHECK(manager.registerClient(&state, makeHooks(state), &token) == SseManagerStatus::Ok);

        // Long idle periods do not trigger application-ACK recovery.
        CHECK(manager.pollTimeouts(millis() + 100000) == 0);
        CHECK(manager.publish(token, event("ack-disabled")) == SsePublishResult::Queued);
        char frame[1024]{};
        size_t written = 0;
        uint32_t sequence = 0;
        CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
        CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
        CHECK(manager.acknowledge(token, sequence, &state) == SseAckResult::Disabled);
        CHECK(manager.pollTimeouts(millis() + 100000) == 0);
        SseQueueStats stats{};
        CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok);
        CHECK(stats.lastSent == sequence && stats.lastAcknowledged == 0 && !stats.resyncRequired);
        CHECK(manager.stop() == SseManagerStatus::Ok);
    }

    {
        AsyncHttpsSse manager;
        SseConfig cfg = config();
        cfg.applicationAckEnabled = true;
        cfg.acknowledgementTimeoutMs = 40;
        cfg.resyncGraceMs = 30;
        CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
        pauseWorker(manager);
        HookState state{};
        SseClientToken token{};
        hostSetMillis(1000);
        CHECK(manager.registerClient(&state, makeHooks(state), &token) == SseManagerStatus::Ok);

        // An idle stream has no outstanding application state and must not time out.
        hostSetMillis(50000);
        CHECK(manager.pollTimeouts(50000) == 0);
        SseQueueStats stats{};
        CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && !stats.resyncRequired);

        CHECK(manager.publish(token, event("pending")) == SsePublishResult::Queued);
        char frame[1024]{};
        size_t written = 0;
        uint32_t sequence = 0;
        CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
        CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
        const uint32_t sentAt = 50000;
        CHECK(manager.pollTimeouts(sentAt + cfg.acknowledgementTimeoutMs - 1) == 0);
        CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && !stats.resyncRequired);
        CHECK(manager.pollTimeouts(sentAt + cfg.acknowledgementTimeoutMs) == 0);
        CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.resyncRequired);
        CHECK(manager.pollTimeouts(sentAt + cfg.acknowledgementTimeoutMs + cfg.resyncGraceMs - 1) == 0);
        CHECK(manager.pollTimeouts(sentAt + cfg.acknowledgementTimeoutMs + cfg.resyncGraceMs) == 1);
        CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::NotFound);
        CHECK(state.revocations.load() == 1);
        CHECK(manager.stop() == SseManagerStatus::Ok);
        hostUseSteadyMillis();
    }
}

void test_worker_ack_window_starts_after_first_send_following_idle() {
    AsyncHttpsSse manager;
    SseConfig cfg = config();
    cfg.acknowledgementTimeoutMs = 200;
    cfg.resyncGraceMs = 1000;
    hostSetMillis(1000);
    CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
    HookState state{};
    httpd_req_t request{};
    SseClientToken token{};
    CHECK(open(manager, request, state, &token) == SseManagerStatus::Ok);

    // Advance logical time beyond the ACK deadline while no application event is outstanding.
    hostSetMillis(5000);
    CHECK(manager.pollTimeouts(5000) == 0);
    SseQueueStats stats{};
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && !stats.resyncRequired);
    CHECK(publishUntilQueued(manager, token, event("first-after-idle")) == SsePublishResult::Queued);
    CHECK(waitUntil([&] {
        return request.eventChunks.load() == 1 &&
               manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.lastSent == 1;
    }));

    // The sender worker must start the ACK deadline when its first event is sent.
    CHECK(manager.pollTimeouts(5199) == 0);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && !stats.resyncRequired);
    CHECK(manager.pollTimeouts(5200) == 0);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.resyncRequired);
    CHECK(manager.stop() == SseManagerStatus::Ok);
    hostUseSteadyMillis();
}

void test_ack_deadline_survives_continuous_sends_and_wraparound() {
    AsyncHttpsSse manager;
    SseConfig cfg = config();
    cfg.acknowledgementTimeoutMs = 200;
    cfg.resyncGraceMs = 1000;
    hostSetMillis(1000);
    CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState state{};
    SseClientToken token{};
    CHECK(manager.registerClient(&state, makeHooks(state), &token) == SseManagerStatus::Ok);

    const uint32_t firstSendAt = UINT32_MAX - 100;
    hostSetMillis(firstSendAt);
    CHECK(manager.publish(token, event("first")) == SsePublishResult::Queued);
    char frame[1024]{};
    size_t written = 0;
    uint32_t sequence = 0;
    CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
    CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);

    // A later successful send must not extend an already running ACK deadline.
    hostSetMillis(firstSendAt + 100);
    CHECK(manager.publish(token, event("second")) == SsePublishResult::Queued);
    CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
    CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
    SseQueueStats stats{};
    CHECK(manager.pollTimeouts(firstSendAt + cfg.acknowledgementTimeoutMs - 1) == 0);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && !stats.resyncRequired);
    CHECK(manager.pollTimeouts(firstSendAt + cfg.acknowledgementTimeoutMs) == 0);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok);
    if (!stats.resyncRequired) std::cerr << "wrap ACK timeout did not fire: start=" << firstSendAt
                                         << " now=" << (firstSendAt + cfg.acknowledgementTimeoutMs)
                                         << " sent=" << stats.lastSent << " ack=" << stats.lastAcknowledged << "\n";
    CHECK(stats.resyncRequired);
    CHECK(manager.stop() == SseManagerStatus::Ok);
    hostUseSteadyMillis();
}

void test_cumulative_ack_progress_and_caught_up_send_start_new_deadline() {
    AsyncHttpsSse manager;
    SseConfig cfg = config();
    cfg.acknowledgementTimeoutMs = 200;
    cfg.resyncGraceMs = 1000;
    hostSetMillis(1000);
    CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState state{};
    SseClientToken token{};
    CHECK(manager.registerClient(&state, makeHooks(state), &token) == SseManagerStatus::Ok);
    char frame[1024]{};
    size_t written = 0;
    uint32_t sequence = 0;

    hostSetMillis(5000);
    CHECK(manager.publish(token, event("sent-one")) == SsePublishResult::Queued);
    CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
    CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
    CHECK(sequence == 1);
    hostSetMillis(5050);
    CHECK(manager.publish(token, event("sent-two")) == SsePublishResult::Queued);
    CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
    CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
    CHECK(sequence == 2);

    hostSetMillis(5100);
    CHECK(manager.acknowledge(token, 2, &state) == SseAckResult::Accepted);
    CHECK(manager.publish(token, event("sent-three")) == SsePublishResult::Queued);
    CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
    CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
    CHECK(sequence == 3);

    SseQueueStats stats{};
    CHECK(manager.pollTimeouts(5299) == 0);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && !stats.resyncRequired);
    CHECK(manager.pollTimeouts(5300) == 0);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.resyncRequired);
    CHECK(manager.stop() == SseManagerStatus::Ok);
    hostUseSteadyMillis();
}

void test_actual_manager_ack_resume_and_reentrant_admission() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState state{};
    state.manager = &manager;
    httpd_req_t request{};
    request.lastEventId = "771-4-2";
    SseClientToken token{};
    CHECK(manager.registerClient(&request, makeHooks(state), &token) == SseManagerStatus::Ok);
    const SseResumeResult resume = manager.validateLastEventId(token, request.lastEventId.c_str());
    CHECK(resume == SseResumeResult::ResyncRequired);
    CHECK(state.reentrantQueries == 1);
    CHECK(manager.publish(token, event("snapshot-needed")) == SsePublishResult::Queued);
    CHECK(manager.acknowledge(token, 1, &request) == SseAckResult::BeyondSent);
    char frame[1024]{};
    size_t written = 0;
    uint32_t sequence = 0;
    CHECK(manager.takeNextEvent(token, frame, sizeof(frame), &written, &sequence) == SseManagerStatus::Ok);
    CHECK(sequence == 1 && std::strstr(frame, "event: state-update") != nullptr);
    CHECK(manager.completeEventSend(token, sequence, true) == SseManagerStatus::Ok);
    CHECK(manager.acknowledge(token, sequence, &request) == SseAckResult::Accepted);
    CHECK(manager.acknowledge(token, sequence, &request) == SseAckResult::Backward);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

void test_maximum_event_id_and_multiline_frame_bound() {
    SseClientToken token{1, UINT32_MAX, UINT32_MAX};
    SseEventRecord event{};
    std::memset(event.name, 'n', sizeof(event.name) - 1);
    event.name[sizeof(event.name) - 1] = '\0';
    event.sequence = UINT32_MAX;
    std::string payload(255, '\r');
    event.data = const_cast<char*>(payload.data());
    event.dataBytes = payload.size();
    size_t required = 0, written = 0;
    CHECK(sseFrameBufferBytes(payload.size(), &required));
    std::string frame(required, '\0');
    CHECK(AsyncHttpsSse::formatEvent(token, event, &frame[0], frame.size(), &written) == SseManagerStatus::Ok);
    CHECK(written <= required);
    CHECK(frame.compare(0, 37, "id: 4294967295-4294967295-4294967295\n") == 0);
    CHECK(frame.find("data: \r") == std::string::npos);
    SseEventRecord empty{};
    std::strcpy(empty.name, "empty");
    const char emptyPayload[] = "";
    empty.data = const_cast<char*>(emptyPayload);
    CHECK(AsyncHttpsSse::formatEvent(SseClientToken{2,1,1}, empty, &frame[0], frame.size(), &written) == SseManagerStatus::Ok);
    CHECK(frame.compare(0, written, "id: 1-1-0\nevent: empty\ndata: \n\n") == 0);
}

void test_publish_all_reports_partial_admission() {
    AsyncHttpsSse manager;
    SseConfig cfg = config();
    cfg.maxEventBytes = 256;
    CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState firstHooks{}, secondHooks{};
    httpd_req_t firstRequest{}, secondRequest{};
    SseClientToken first{}, second{};
    CHECK(manager.registerClient(&firstRequest, makeHooks(firstHooks), &first) == SseManagerStatus::Ok);
    CHECK(manager.registerClient(&secondRequest, makeHooks(secondHooks), &second) == SseManagerStatus::Ok);
    std::string largePayload(200, 'x');
    SseEventSpec large{"state-update", largePayload.data(), largePayload.size(), SsePriority::Normal,
                       SseDropPolicy::NonDroppable, nullptr, nullptr, true};
    CHECK(manager.publish(first, large) == SsePublishResult::Queued);
    CHECK(broadcastUntilNotBusy(manager, event("shared")) == SsePublishResult::Partial);
    SseQueueStats stats{};
    CHECK(manager.getClientStats(second, &stats) == SseManagerStatus::Ok);
    CHECK(stats.queuedEvents == 1);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

bool failPublishAllLockForSecondClient(size_t index, void*) { return index != 1; }

void test_publish_all_returns_partial_when_later_client_is_busy() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState firstHooks{}, secondHooks{};
    SseClientToken first{}, second{};
    CHECK(manager.registerClient(nullptr, makeHooks(firstHooks), &first) == SseManagerStatus::Ok);
    CHECK(manager.registerClient(nullptr, makeHooks(secondHooks), &second) == SseManagerStatus::Ok);
    AsyncHttpsSseTestAccess::setBroadcastLockHook(manager,
                                                    failPublishAllLockForSecondClient, nullptr);
    CHECK(manager.broadcast(event("accepted-before-contention")) == SsePublishResult::Partial);
    AsyncHttpsSseTestAccess::setBroadcastLockHook(manager, nullptr, nullptr);
    SseQueueStats firstStats{}, secondStats{};
    CHECK(manager.getClientStats(first, &firstStats) == SseManagerStatus::Ok);
    CHECK(manager.getClientStats(second, &secondStats) == SseManagerStatus::Ok);
    CHECK(firstStats.queuedEvents == 1);
    CHECK(secondStats.queuedEvents == 0);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

bool denyPublishLock(void*) { return false; }

void test_publish_busy_does_not_enqueue() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState state{};
    SseClientToken token{};
    CHECK(manager.registerClient(nullptr, makeHooks(state), &token) == SseManagerStatus::Ok);
    AsyncHttpsSseTestAccess::setPublishLockHook(manager, denyPublishLock, nullptr);
    CHECK(manager.publish(token, event("contended")) == SsePublishResult::Busy);
    AsyncHttpsSseTestAccess::setPublishLockHook(manager, nullptr, nullptr);
    SseQueueStats stats{};
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.queuedEvents == 0);
    CHECK(manager.publish(token, event("retry")) == SsePublishResult::Queued);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.queuedEvents == 1);
    AsyncHttpsSseTestAccess::setBroadcastLockHook(manager,
        [](size_t, void*) { return false; }, nullptr);
    CHECK(manager.broadcast(event("busy-all")) == SsePublishResult::Busy);
    AsyncHttpsSseTestAccess::setBroadcastLockHook(manager, nullptr, nullptr);
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.queuedEvents == 1);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

void test_publish_all_stops_old_generation_after_reentrant_restart_with_lower_capacity() {
    AsyncHttpsSse manager;
    SseConfig initial = config();
    initial.maxEventsPerClient = 1;
    CHECK(manager.begin(initial) == SseManagerStatus::Ok);
    pauseWorker(manager);
    HookState state{};
    state.manager = &manager;
    state.restartWithOneClientFromRevoke = true;
    SseHooks hooks{nullptr, revokeHook, &state};
    SseClientToken token{};
    CHECK(manager.registerClient(nullptr, hooks, &token) == SseManagerStatus::Ok);
    CHECK(manager.publish(token, event("occupy-one-slot")) == SsePublishResult::Queued);
    CHECK(broadcastUntilNotBusy(manager, event("cause-overflow-and-restart")) == SsePublishResult::Partial);
    CHECK(state.restartFromRevoke.load() == SseManagerStatus::Ok);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

void test_revoke_during_send_completes_once_and_calls_hook_once() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    HookState state{};
    state.manager = &manager;
    httpd_req_t request{};
    SseClientToken token{};
    CHECK(open(manager, request, state, &token) == SseManagerStatus::Ok);
    {
        std::lock_guard<std::mutex> lock(request.mutex);
        request.holdNextEventSend = true;
    }
    CHECK(publishUntilQueued(manager, token, event("held")) == SsePublishResult::Queued);
    waitForHeldSend(request);
    CHECK(manager.closeClient(token, "test-revoke") == SseManagerStatus::Ok);
    CHECK(state.revocations.load() == 0);
    releaseHeldSend(request);
    CHECK(waitUntil([&] { return request.asyncCompletions.load() == 1 && state.revocations.load() == 1; }));
    CHECK(state.reentrantRevocations.load() == 1);
    CHECK(manager.closeClient(token, "duplicate") == SseManagerStatus::NotFound);
    CHECK(state.revocations.load() == 1);
    CHECK(manager.stop() == SseManagerStatus::Ok);
    CHECK(request.asyncCompletions.load() == 1);
}

void test_unknown_send_failure_preserves_transport_and_cleanup_results() {
    const uint32_t firstDiagnostic = diagnosticWriteCount();
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    HookState state{};
    state.manager = &manager;
    state.tryStopFromRevoke = true;
    httpd_req_t request{};
    request.socket = 901;
    request.terminalChunkError = ESP_ERR_HTTPD_INVALID_REQ;
    request.asyncCompleteError = ESP_ERR_HTTPD_RESP_SEND;
    SseClientToken token{};
    CHECK(open(manager, request, state, &token) == SseManagerStatus::Ok);
    CHECK(publishUntilQueued(manager, token, event("ack-before-disconnect")) == SsePublishResult::Queued);
    CHECK(waitUntil([&] {
        SseQueueStats stats{};
        return request.eventChunks.load() == 1 &&
               manager.getClientStats(token, &stats) == SseManagerStatus::Ok && stats.lastSent == 1;
    }));
    CHECK(manager.acknowledge(token, 1, &request) == SseAckResult::Accepted);
    {
        std::lock_guard<std::mutex> lock(request.mutex);
        request.holdNextEventSend = true;
    }
    CHECK(publishUntilQueued(manager, token, event("disconnect-during-send")) == SsePublishResult::Queued);
    waitForHeldSend(request);
    {
        std::lock_guard<std::mutex> lock(request.mutex);
        request.failEventSends = true;
        request.eventSendError = ESP_ERR_HTTPD_RESP_SEND;
    }
    releaseHeldSend(request);
    CHECK(waitUntil([&] { return request.asyncCompletions.load() == 1 && state.revocations.load() == 1; }));
    CHECK(state.stopFromRevoke.load() == SseManagerStatus::InvalidState);
    SseQueueStats stats{};
    CHECK(manager.getClientStats(token, &stats) == SseManagerStatus::NotFound);
    CHECK(manager.stop() == SseManagerStatus::Ok);

    const std::vector<diagnostics::Event> events = diagnosticsSince(firstDiagnostic);
    const diagnostics::Event* sendFailure = findDiagnostic(events, "SSE_SEND_FAILED_UNKNOWN");
    const diagnostics::Event* closed = findDiagnostic(events, "SSE_STREAM_CLOSED");
    const diagnostics::Event* terminalChunk = findDiagnostic(events, "SSE_CLOSE_CHUNK_RESULT");
    const diagnostics::Event* asyncComplete = findDiagnostic(events, "SSE_ASYNC_COMPLETE_RESULT");
    CHECK(sendFailure != nullptr);
    CHECK(sendFailure->socket == 901);
    CHECK(sendFailure->code == ESP_ERR_HTTPD_RESP_SEND);
    CHECK(sendFailure->bytes == 2);
    CHECK(sendFailure->aux == 1);
    CHECK(std::strcmp(sendFailure->detail, "transport-cause-unavailable") == 0);
    CHECK(closed != nullptr);
    CHECK(closed->code == 3); // SendFailedUnknown; do not infer peer disconnect.
    CHECK(closed->bytes == 1);
    CHECK(closed->aux == 1);
    CHECK(std::strcmp(closed->detail, "event-send-failed") == 0);
    CHECK(terminalChunk != nullptr && terminalChunk->code == ESP_ERR_HTTPD_INVALID_REQ);
    CHECK(asyncComplete != nullptr && asyncComplete->code == ESP_ERR_HTTPD_RESP_SEND);
}

void test_ack_timeout_and_server_revoke_are_distinct_close_classes() {
    uint32_t firstDiagnostic = diagnosticWriteCount();
    AsyncHttpsSse manager;
    SseConfig cfg = config();
    cfg.acknowledgementTimeoutMs = 20;
    cfg.resyncGraceMs = 20;
    CHECK(manager.begin(cfg) == SseManagerStatus::Ok);
    HookState state{};
    state.manager = &manager;
    httpd_req_t request{};
    request.socket = 902;
    SseClientToken token{};
    CHECK(open(manager, request, state, &token) == SseManagerStatus::Ok);
    CHECK(publishUntilQueued(manager, token, event("ack-timeout")) == SsePublishResult::Queued);
    CHECK(waitUntil([&] { return request.asyncCompletions.load() == 1; }, 1000));
    CHECK(manager.stop() == SseManagerStatus::Ok);
    const std::vector<diagnostics::Event> events = diagnosticsSince(firstDiagnostic);
    const diagnostics::Event* closed = findDiagnostic(events, "SSE_STREAM_CLOSED");
    CHECK(closed != nullptr);
    CHECK(closed->code == 2); // AckTimeout.
    CHECK(std::strcmp(closed->detail, "ack-timeout-resync") == 0);

    firstDiagnostic = diagnosticWriteCount();
    AsyncHttpsSse secondManager;
    CHECK(secondManager.begin(config()) == SseManagerStatus::Ok);
    HookState secondState{};
    secondState.manager = &secondManager;
    httpd_req_t secondRequest{};
    secondRequest.socket = 903;
    SseClientToken secondToken{};
    CHECK(open(secondManager, secondRequest, secondState, &secondToken) == SseManagerStatus::Ok);
    CHECK(secondManager.closeClient(secondToken, "application-revoke") == SseManagerStatus::Ok);
    CHECK(waitUntil([&] { return secondRequest.asyncCompletions.load() == 1; }, 1000));
    CHECK(secondManager.stop() == SseManagerStatus::Ok);
    const std::vector<diagnostics::Event> serverEvents = diagnosticsSince(firstDiagnostic);
    const diagnostics::Event* serverClosed = findDiagnostic(serverEvents, "SSE_STREAM_CLOSED");
    CHECK(serverClosed != nullptr);
    CHECK(serverClosed->code == 1); // ServerInitiated.
    CHECK(std::strcmp(serverClosed->detail, "application-revoke") == 0);
}

void test_shutdown_waits_for_inflight_send_and_cleans_once() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    HookState state{};
    httpd_req_t request{};
    SseClientToken token{};
    CHECK(open(manager, request, state, &token) == SseManagerStatus::Ok);
    {
        std::lock_guard<std::mutex> lock(request.mutex);
        request.holdNextEventSend = true;
    }
    CHECK(publishUntilQueued(manager, token, event("shutdown")) == SsePublishResult::Queued);
    waitForHeldSend(request);
    std::atomic<bool> stopDone{false};
    SseManagerStatus stopStatus = SseManagerStatus::InvalidState;
    hostFailNextAllocation();
    std::thread stopper([&] { stopStatus = manager.stop(); stopDone = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!stopDone.load());
    releaseHeldSend(request);
    stopper.join();
    CHECK(stopStatus == SseManagerStatus::Ok);
    CHECK(hostAllocationFailurePending()); // stop performed required cleanup without requesting a new block.
    hostClearAllocationFailure();
    CHECK(request.asyncCompletions.load() == 1);
    CHECK(state.revocations.load() == 1);
}

void test_admission_stop_interleaving_does_not_hold_lifecycle_lock() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    HookState state{};
    state.manager = &manager;
    state.blockAdmission = true;
    SseClientToken token{};
    SseManagerStatus subscribeStatus = SseManagerStatus::Ok;
    std::thread subscriber([&] { subscribeStatus = manager.registerClient(&state, makeHooks(state), &token); });
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        CHECK(state.changed.wait_for(lock, std::chrono::seconds(1), [&] { return state.admissions.load() == 1; }));
    }
    CHECK(manager.stop() == SseManagerStatus::Ok);
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.releaseAdmission = true;
    }
    state.changed.notify_all();
    subscriber.join();
    CHECK(subscribeStatus == SseManagerStatus::InvalidState);
}

void test_stop_allows_sender_revoke_callback_to_reenter_manager() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    HookState state{};
    state.manager = &manager;
    state.blockRevocation = true;
    httpd_req_t request{};
    SseClientToken token{};
    CHECK(open(manager, request, state, &token) == SseManagerStatus::Ok);
    CHECK(manager.closeClient(token, "shutdown-reentry") == SseManagerStatus::Ok);
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        CHECK(state.changed.wait_for(lock, std::chrono::seconds(1), [&] { return state.revocations.load() == 1; }));
    }
    std::atomic<bool> stopDone{false};
    SseManagerStatus stopStatus = SseManagerStatus::InvalidState;
    std::thread stopper([&] { stopStatus = manager.stop(); stopDone = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!stopDone.load());
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.releaseRevocation = true;
    }
    state.changed.notify_all();
    stopper.join();
    CHECK(stopStatus == SseManagerStatus::Ok);
    CHECK(state.reentrantRevocations.load() == 1);
    CHECK(request.asyncCompletions.load() == 1);
}

void test_core_ownership_commit_prevents_worker_completion() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    httpd_req_t request{};
    request.query = "q=before-transfer";
    CoreHandoffState handoff{};
    ResponseWriter response(&request, 4096, 1024, coreRequestCancelled, &handoff);
    RequestView view{};
    const uint8_t body[] = {'o', 'k'};
    view.bindRequest(&request, 64, nullptr, nullptr, nullptr, nullptr,
                     "/events", body, sizeof(body));
    CHECK(std::strcmp(view.uri(), "/events") == 0);
    CHECK(view.body() == body && view.bodyBytes() == sizeof(body));
    char queryBeforeTransfer[32] = {};
    CHECK(view.copyQueryParameter("q", queryBeforeTransfer, sizeof(queryBeforeTransfer)) == Status::Ok);
    CHECK(std::strcmp(queryBeforeTransfer, "before-transfer") == 0);
    SseClientToken token{};
    CHECK(openWithCoreHandoff(manager, request, handoff, response, &token, &view) == SseManagerStatus::Ok);
    CHECK(handoff.lifecycle.asyncOwnerCommitted());
    CHECK(response.isCompletionDeferred());
    CHECK(view.uri() == nullptr && view.body() == nullptr && view.bodyBytes() == 0);
    char header[32] = {}, query[32] = {};
    const unsigned headerReads = request.headerReads.load();
    const unsigned queryReads = request.queryReads.load();
    CHECK(view.copyHeaderValue("Last-Event-ID", header, sizeof(header)) == Status::InvalidState);
    CHECK(view.copyQueryParameter("q", query, sizeof(query)) == Status::InvalidState);
    char address[48] = "must-be-cleared";
    CHECK(view.copyRemoteAddress(address, sizeof(address)) == Status::InvalidState);
    CHECK(view.copyRemoteAddress(nullptr, 0) == Status::InvalidState);
    CHECK(address[0] == '\0');
    CHECK(request.headerReads.load() == headerReads && request.queryReads.load() == queryReads);

    const unsigned responseCalls = request.responseCalls.load();
    CHECK(response.setStatus("204 No Content") == Status::InvalidState);
    CHECK(response.setContentType("text/plain") == Status::InvalidState);
    CHECK(response.setHeader("X-Stale", "1") == Status::InvalidState);
    CHECK(response.send("x", 1) == Status::InvalidState);
    CHECK(response.sendHeadResponse(1) == Status::InvalidState);
    CHECK(response.sendText(nullptr) == Status::InvalidState);
    CHECK(response.sendChunk("x", 1) == Status::InvalidState);
    CHECK(response.finishChunks() == Status::InvalidState);
    CHECK(response.abort() == Status::InvalidState);
    CHECK(!response.isFailed() && !response.isFinalized());
    CHECK(request.responseCalls.load() == responseCalls);
    CHECK(async_https::detail::workerPostCallbackAction(handoff.lifecycle) ==
          async_https::detail::WorkerPostCallbackAction::RelinquishToAsyncOwner);
    CHECK(!coreWorkerMayComplete(handoff, request));
    CHECK(manager.closeClient(token, "ownership-test") == SseManagerStatus::Ok);
    CHECK(waitUntil([&] { return request.asyncCompletions.load() == 1 && handoff.leaseReleases.load() == 1; }));
    CHECK(!coreWorkerMayComplete(handoff, request));
    CHECK(request.asyncCompletions.load() == 1);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

void test_core_deadline_at_transfer_commit_rolls_back_to_worker() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    httpd_req_t request{};
    CoreHandoffState handoff{};
    handoff.expireAtTransfer = true;
    ResponseWriter response(&request, 4096, 1024, coreRequestCancelled, &handoff);
    SseClientToken token{};
    CHECK(openWithCoreHandoff(manager, request, handoff, response, &token) == SseManagerStatus::InvalidState);
    CHECK(handoff.transferAttempts.load() == 1);
    CHECK(handoff.leaseReleases.load() == 1 && handoff.gate.activeLeases() == 0);
    CHECK(!handoff.lifecycle.asyncOwnerCommitted() && handoff.lifecycle.workerOwnsTerminal());
    CHECK(handoff.lifecycle.phase() == async_https::detail::RequestPhase::TimedOut);
    CHECK(!response.isCompletionDeferred());
    CHECK(response.finishChunks() == Status::Cancelled);
    CHECK(coreWorkerMayComplete(handoff, request));
    CHECK(!coreWorkerMayComplete(handoff, request));
    CHECK(request.asyncCompletions.load() == 1);
    CHECK(manager.stop() == SseManagerStatus::Ok);
}

void test_core_lease_acquisition_and_defer_failures_release_provisional_lease() {
    AsyncHttpsSse manager;
    CHECK(manager.begin(config()) == SseManagerStatus::Ok);
    {
        httpd_req_t request{};
        CoreHandoffState handoff{};
        handoff.failLeaseAcquisition = true;
        ResponseWriter response(&request, 4096, 1024, coreRequestCancelled, &handoff);
        SseClientToken token{};
        CHECK(openWithCoreHandoff(manager, request, handoff, response, &token) == SseManagerStatus::InvalidState);
        CHECK(handoff.transferAttempts.load() == 0 && handoff.leaseReleases.load() == 0);
        CHECK(handoff.lifecycle.workerOwnsTerminal());
        CHECK(response.finishChunks() == Status::Ok);
        CHECK(handoff.lifecycle.cancel());
        CHECK(coreWorkerMayComplete(handoff, request));
        CHECK(request.asyncCompletions.load() == 1);
    }
    {
        httpd_req_t request{};
        CoreHandoffState handoff{};
        handoff.cancelAtCheck = 6; // setStatus/type/headers/chunk, then defer pre-commit check
        ResponseWriter response(&request, 4096, 1024, coreRequestCancelled, &handoff);
        SseClientToken token{};
        CHECK(openWithCoreHandoff(manager, request, handoff, response, &token) == SseManagerStatus::InvalidState);
        CHECK(handoff.transferAttempts.load() == 0);
        CHECK(handoff.leaseReleases.load() == 1 && handoff.gate.activeLeases() == 0);
        CHECK(handoff.lifecycle.workerOwnsTerminal());
        CHECK(response.isCancelled());
        CHECK(response.finishChunks() == Status::Cancelled || response.isFinalized());
        handoff.lifecycle.cancel();
        CHECK(coreWorkerMayComplete(handoff, request));
        CHECK(request.asyncCompletions.load() == 1);
    }
    CHECK(manager.stop() == SseManagerStatus::Ok);
}
}  // namespace

int main() {
    test_real_manager_two_client_isolation_and_nonblocking_publish();
    test_application_ack_is_opt_in_and_timeout_starts_after_first_send();
    test_worker_ack_window_starts_after_first_send_following_idle();
    test_ack_deadline_survives_continuous_sends_and_wraparound();
    test_cumulative_ack_progress_and_caught_up_send_start_new_deadline();
    test_actual_manager_ack_resume_and_reentrant_admission();
    test_maximum_event_id_and_multiline_frame_bound();
    test_publish_all_reports_partial_admission();
    test_publish_all_returns_partial_when_later_client_is_busy();
    test_publish_busy_does_not_enqueue();
    test_publish_all_stops_old_generation_after_reentrant_restart_with_lower_capacity();
    test_revoke_during_send_completes_once_and_calls_hook_once();
    test_unknown_send_failure_preserves_transport_and_cleanup_results();
    test_ack_timeout_and_server_revoke_are_distinct_close_classes();
    test_shutdown_waits_for_inflight_send_and_cleans_once();
    test_admission_stop_interleaving_does_not_hold_lifecycle_lock();
    test_stop_allows_sender_revoke_callback_to_reenter_manager();
    test_core_ownership_commit_prevents_worker_completion();
    test_core_deadline_at_transfer_commit_rolls_back_to_worker();
    test_core_lease_acquisition_and_defer_failures_release_provisional_lease();
    std::cout << "Actual SSE manager lifecycle and Core-to-SSE ownership handoff regressions: PASS\n";
    return 0;
}
