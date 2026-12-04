#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace async_https {
namespace detail {

// Request deadlines use a signed, wrap-aware 32-bit comparison. Durations
// longer than half the counter range cannot be ordered unambiguously.
inline bool validHandlerTimeoutMs(uint32_t timeoutMs) {
    return timeoutMs != 0 && timeoutMs <= static_cast<uint32_t>(INT32_MAX);
}

enum class RequestPhase : uint8_t {
    Received = 0,
    Queued,
    Running,
    Responding,
    Completed,
    Cancelled,
    TimedOut,
    Failed,
};

inline bool isTerminal(RequestPhase phase) {
    return phase == RequestPhase::Completed || phase == RequestPhase::Cancelled ||
           phase == RequestPhase::TimedOut || phase == RequestPhase::Failed;
}

class ByteCounter {
public:
    ByteCounter() : value_(0) {}

    bool tryAdd(size_t bytes, size_t limit) {
        size_t current = value_.load(std::memory_order_relaxed);
        for (;;) {
            if (current > limit || bytes > limit - current) {
                return false;
            }
            if (value_.compare_exchange_weak(current, current + bytes,
                                             std::memory_order_acq_rel,
                                             std::memory_order_relaxed)) {
                return true;
            }
        }
    }

    size_t value() const { return value_.load(std::memory_order_acquire); }

private:
    std::atomic<size_t> value_;
};

class AdmissionCounter {
public:
    AdmissionCounter() : active_(0) {}

    bool tryAcquire(size_t capacity) {
        size_t current = active_.load(std::memory_order_relaxed);
        for (;;) {
            if (current >= capacity) {
                return false;
            }
            if (active_.compare_exchange_weak(current, current + 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                return true;
            }
        }
    }

    bool release() {
        size_t current = active_.load(std::memory_order_relaxed);
        for (;;) {
            if (current == 0) {
                return false;
            }
            if (active_.compare_exchange_weak(current, current - 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                return true;
            }
        }
    }

    size_t active() const { return active_.load(std::memory_order_acquire); }

private:
    std::atomic<size_t> active_;
};

class RequestLifecycle {
public:
    RequestLifecycle()
        : phase_(static_cast<uint8_t>(RequestPhase::Received)),
          ownership_(kWorkerOwner), bodyBytes_(), responseBytes_() {}

    RequestPhase phase() const {
        return static_cast<RequestPhase>(phase_.load(std::memory_order_acquire));
    }

    bool queue() { return transition(RequestPhase::Received, RequestPhase::Queued); }
    bool start() { return transition(RequestPhase::Queued, RequestPhase::Running); }
    bool beginResponse() { return transition(RequestPhase::Running, RequestPhase::Responding); }

    bool finish(RequestPhase terminal) {
        if (!isTerminal(terminal)) {
            return false;
        }
        uint8_t current = phase_.load(std::memory_order_acquire);
        for (;;) {
            if (isTerminal(static_cast<RequestPhase>(current))) {
                return false;
            }
            if (phase_.compare_exchange_weak(current, static_cast<uint8_t>(terminal),
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
                return true;
            }
        }
    }

    void requestCancel() { ownership_.fetch_or(kCancelRequested, std::memory_order_acq_rel); }
    bool cancel() {
        requestCancel();
        return finish(RequestPhase::Cancelled);
    }
    bool timeout() {
        requestCancel();
        return finish(RequestPhase::TimedOut);
    }
    bool cancelRequested() const {
        return (ownership_.load(std::memory_order_acquire) & kCancelRequested) != 0;
    }
    bool terminal() const { return isTerminal(phase()); }

    // Atomically transfers the one terminal-completion right away from the
    // Core worker. Cancellation and deadline state are checked at the commit
    // point; cancellation that races after this CAS belongs to the new owner.
    bool commitAsyncTransfer(uint32_t now, uint32_t deadline) {
        if (deadlineReached(now, deadline)) {
            timeout();
            return false;
        }
        uint8_t observed = ownership_.load(std::memory_order_acquire);
        for (;;) {
            if ((observed & kOwnerMask) != kWorkerOwner ||
                (observed & kCancelRequested) != 0 || terminal()) return false;
            if (ownership_.compare_exchange_weak(observed, kAsyncOwner,
                    std::memory_order_acq_rel, std::memory_order_acquire)) return true;
        }
    }

    bool workerOwnsTerminal() const {
        return (ownership_.load(std::memory_order_acquire) & kOwnerMask) == kWorkerOwner;
    }

    bool asyncOwnerCommitted() const {
        return (ownership_.load(std::memory_order_acquire) & kOwnerMask) == kAsyncOwner;
    }

    bool claimCompletion() {
        uint8_t observed = ownership_.load(std::memory_order_acquire);
        for (;;) {
            if ((observed & kOwnerMask) != kWorkerOwner) return false;
            const uint8_t completed = static_cast<uint8_t>((observed & kCancelRequested) | kCompletedOwner);
            if (ownership_.compare_exchange_weak(observed, completed,
                    std::memory_order_acq_rel, std::memory_order_acquire)) return true;
        }
    }

    bool accountBody(size_t bytes, size_t limit) { return bodyBytes_.tryAdd(bytes, limit); }
    bool accountResponse(size_t bytes, size_t limit) { return responseBytes_.tryAdd(bytes, limit); }
    size_t bodyBytes() const { return bodyBytes_.value(); }
    size_t responseBytes() const { return responseBytes_.value(); }

    static bool deadlineReached(uint32_t now, uint32_t deadline) {
        return static_cast<int32_t>(now - deadline) >= 0;
    }

private:
    static constexpr uint8_t kOwnerMask = 0x03;
    static constexpr uint8_t kWorkerOwner = 0x00;
    static constexpr uint8_t kAsyncOwner = 0x01;
    static constexpr uint8_t kCompletedOwner = 0x02;
    static constexpr uint8_t kCancelRequested = 0x04;

    bool transition(RequestPhase expected, RequestPhase desired) {
        uint8_t value = static_cast<uint8_t>(expected);
        return phase_.compare_exchange_strong(value, static_cast<uint8_t>(desired),
                                              std::memory_order_acq_rel,
                                              std::memory_order_acquire);
    }

    std::atomic<uint8_t> phase_;
    std::atomic<uint8_t> ownership_;
    ByteCounter bodyBytes_;
    ByteCounter responseBytes_;
};

enum class WorkerPostCallbackAction : uint8_t {
    ContinueWorkerOwnedCleanup = 0,
    RelinquishToAsyncOwner,
};

// This is the exact disposition branch consumed by AsyncHttpsServer::serve().
// Cancellation/deadline state must not restore worker ownership after commit.
inline WorkerPostCallbackAction workerPostCallbackAction(const RequestLifecycle& lifecycle) {
    return lifecycle.asyncOwnerCommitted()
        ? WorkerPostCallbackAction::RelinquishToAsyncOwner
        : WorkerPostCallbackAction::ContinueWorkerOwnedCleanup;
}

inline bool workerMayComplete(const RequestLifecycle& lifecycle) {
    return lifecycle.workerOwnsTerminal() && lifecycle.terminal();
}

// Shared Core gate that prevents shutdown from racing an asynchronous owner
// acquisition. A claimed stop rejects new leases and succeeds only at zero.
class AsyncOwnershipGate {
public:
    AsyncOwnershipGate() : state_(0) {}

    bool tryAcquire() {
        uint32_t observed = state_.load(std::memory_order_acquire);
        for (;;) {
            const uint32_t active = observed & kCountMask;
            if ((observed & kStopBit) != 0 || active == kCountMask) return false;
            if (state_.compare_exchange_weak(observed, observed + 1,
                    std::memory_order_acq_rel, std::memory_order_acquire)) return true;
        }
    }

    void release() { state_.fetch_sub(1, std::memory_order_acq_rel); }

    bool claimStop() {
        uint32_t expected = 0;
        if (state_.compare_exchange_strong(expected, kStopBit,
                std::memory_order_acq_rel, std::memory_order_acquire)) return true;
        return expected == kStopBit;
    }

    void reset() { state_.store(0, std::memory_order_release); }
    uint32_t activeLeases() const { return state_.load(std::memory_order_acquire) & kCountMask; }
    bool stopping() const { return (state_.load(std::memory_order_acquire) & kStopBit) != 0; }

private:
    static const uint32_t kStopBit = 0x80000000U;
    static const uint32_t kCountMask = 0x7FFFFFFFU;
    std::atomic<uint32_t> state_;
};

}  // namespace detail
}  // namespace async_https
