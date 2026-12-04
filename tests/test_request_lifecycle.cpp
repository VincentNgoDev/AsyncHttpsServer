#include "RequestLifecycle.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": " #expr "\n"; \
    std::exit(1); \
} } while (0)

using async_https::detail::AdmissionCounter;
using async_https::detail::ByteCounter;
using async_https::detail::RequestLifecycle;
using async_https::detail::RequestPhase;
using async_https::detail::AsyncOwnershipGate;
using async_https::detail::WorkerPostCallbackAction;
using async_https::detail::workerMayComplete;
using async_https::detail::workerPostCallbackAction;

static void test_handler_timeout_range() {
    CHECK(!async_https::detail::validHandlerTimeoutMs(0));
    CHECK(async_https::detail::validHandlerTimeoutMs(10000));
    CHECK(async_https::detail::validHandlerTimeoutMs(static_cast<uint32_t>(INT32_MAX)));
    CHECK(!async_https::detail::validHandlerTimeoutMs(static_cast<uint32_t>(INT32_MAX) + 1U));
    CHECK(!async_https::detail::validHandlerTimeoutMs(UINT32_MAX));
}

static void test_bounded_admission() {
    AdmissionCounter slots;
    CHECK(slots.active() == 0);
    CHECK(slots.tryAcquire(3));
    CHECK(slots.tryAcquire(3));
    CHECK(slots.tryAcquire(3));
    CHECK(!slots.tryAcquire(3));
    CHECK(slots.active() == 3);
    CHECK(slots.release());
    CHECK(slots.tryAcquire(3));
    CHECK(slots.release()); // release one outstanding slot
    CHECK(slots.active() == 2);
    CHECK(slots.release());
    CHECK(slots.release());
    CHECK(!slots.release());
}

static void test_terminal_state_and_single_completion() {
    RequestLifecycle lifecycle;
    CHECK(lifecycle.phase() == RequestPhase::Received);
    CHECK(lifecycle.queue());
    CHECK(!lifecycle.queue());
    CHECK(lifecycle.start());
    CHECK(!lifecycle.queue());
    CHECK(lifecycle.beginResponse());
    CHECK(lifecycle.finish(RequestPhase::Completed));
    CHECK(!lifecycle.finish(RequestPhase::Cancelled));
    CHECK(lifecycle.phase() == RequestPhase::Completed);
    CHECK(lifecycle.terminal());
    CHECK(lifecycle.claimCompletion());
    CHECK(!lifecycle.claimCompletion());

    RequestLifecycle cancelled;
    CHECK(cancelled.queue());
    cancelled.requestCancel();
    CHECK(cancelled.cancelRequested());
    CHECK(cancelled.finish(RequestPhase::Cancelled));
    CHECK(!cancelled.finish(RequestPhase::TimedOut));
    CHECK(cancelled.phase() == RequestPhase::Cancelled);
}

static void test_exactly_one_terminal_winner_under_race() {
    RequestLifecycle lifecycle;
    CHECK(lifecycle.queue());
    CHECK(lifecycle.start());
    std::atomic<unsigned> winners(0);
    const RequestPhase terminals[] = {
        RequestPhase::Completed, RequestPhase::Cancelled,
        RequestPhase::TimedOut, RequestPhase::Failed
    };
    std::vector<std::thread> threads;
    for (size_t i = 0; i < sizeof(terminals) / sizeof(terminals[0]); ++i) {
        const RequestPhase terminal = terminals[i];
        threads.push_back(std::thread([&lifecycle, &winners, terminal]() {
            if (lifecycle.finish(terminal)) {
                winners.fetch_add(1, std::memory_order_relaxed);
            }
        }));
    }
    for (std::thread& thread : threads) thread.join();
    CHECK(winners.load(std::memory_order_relaxed) == 1);
    CHECK(lifecycle.terminal());
    CHECK(lifecycle.claimCompletion());
    CHECK(!lifecycle.claimCompletion());
}

static void test_bounded_body_and_response_accounting() {
    RequestLifecycle lifecycle;
    CHECK(lifecycle.accountBody(4, 8));
    CHECK(lifecycle.accountBody(4, 8));
    CHECK(!lifecycle.accountBody(1, 8));
    CHECK(lifecycle.bodyBytes() == 8);
    CHECK(lifecycle.accountResponse(3, 5));
    CHECK(!lifecycle.accountResponse(3, 5));
    CHECK(lifecycle.responseBytes() == 3);

    ByteCounter overflow;
    CHECK(overflow.tryAdd(SIZE_MAX - 1, SIZE_MAX));
    CHECK(!overflow.tryAdd(2, SIZE_MAX));
    CHECK(overflow.value() == SIZE_MAX - 1);
}

static void test_concurrent_byte_budget_never_exceeds_limit() {
    ByteCounter bytes;
    std::atomic<unsigned> accepted(0);
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 20; ++i) {
        threads.push_back(std::thread([&bytes, &accepted]() {
            for (unsigned j = 0; j < 100; ++j) {
                if (bytes.tryAdd(1, 500)) accepted.fetch_add(1, std::memory_order_relaxed);
            }
        }));
    }
    for (std::thread& thread : threads) thread.join();
    CHECK(accepted.load(std::memory_order_relaxed) == 500);
    CHECK(bytes.value() == 500);
    CHECK(!bytes.tryAdd(1, 500));
}

static void test_wrap_safe_deadline() {
    CHECK(!RequestLifecycle::deadlineReached(0xFFFFFFEFU, 0xFFFFFFF0U));
    CHECK(RequestLifecycle::deadlineReached(0xFFFFFFF0U, 0xFFFFFFF0U));
    CHECK(RequestLifecycle::deadlineReached(0x00000010U, 0xFFFFFFF0U));
    CHECK(!RequestLifecycle::deadlineReached(0xFFFFFFF0U, 0x00000010U));
}

static void test_cancel_timeout_and_completion_are_terminal_once() {
    RequestLifecycle timedOut;
    CHECK(timedOut.queue());
    CHECK(timedOut.start());
    CHECK(timedOut.timeout());
    CHECK(timedOut.cancelRequested());
    CHECK(timedOut.phase() == RequestPhase::TimedOut);
    CHECK(!timedOut.cancel());
    CHECK(!timedOut.finish(RequestPhase::Completed));
    CHECK(timedOut.claimCompletion());
    CHECK(!timedOut.claimCompletion());

    RequestLifecycle disconnected;
    CHECK(disconnected.queue());
    CHECK(disconnected.start());
    CHECK(disconnected.cancel());
    CHECK(disconnected.phase() == RequestPhase::Cancelled);
    CHECK(!disconnected.timeout());
    CHECK(disconnected.claimCompletion());
}

static void test_terminal_failure_paths_release_one_admission_slot() {
    AdmissionCounter slots;
    CHECK(slots.tryAcquire(1)); // request accepted
    RequestLifecycle handoff;
    CHECK(handoff.finish(RequestPhase::Failed)); // async handoff/body setup failure
    CHECK(handoff.claimCompletion());
    CHECK(!handoff.claimCompletion());
    CHECK(slots.release());
    CHECK(!slots.release()); // no second owner can release the same slot
    CHECK(slots.active() == 0);
}

struct OwnershipHarness {
    RequestLifecycle lifecycle;
    AsyncOwnershipGate gate;
    unsigned workerCompletions = 0;
    unsigned asyncCompletions = 0;
    unsigned leaseReleases = 0;
    unsigned releaseCalls = 0;
    unsigned workerSocketCloses = 0;

    OwnershipHarness() {
        CHECK(lifecycle.queue());
        CHECK(lifecycle.start());
        CHECK(lifecycle.beginResponse());
    }

    bool workerComplete() {
        if (!workerMayComplete(lifecycle) || !lifecycle.claimCompletion()) return false;
        ++workerCompletions;
        return true;
    }

    void releaseLease() {
        ++releaseCalls;
        if (gate.activeLeases() == 0) return;
        gate.release();
        ++leaseReleases;
    }
};

static void own001_handoff_success_without_cancellation() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    CHECK(workerPostCallbackAction(h.lifecycle) == WorkerPostCallbackAction::RelinquishToAsyncOwner);
    CHECK(!h.workerComplete());
    ++h.asyncCompletions;
    h.releaseLease();
    CHECK(h.workerCompletions == 0 && h.asyncCompletions == 1 && h.leaseReleases == 1);
}

static void own002_deadline_before_commit_keeps_worker_owner() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(!h.lifecycle.commitAsyncTransfer(200, 200));
    CHECK(!h.lifecycle.asyncOwnerCommitted() && h.lifecycle.workerOwnsTerminal());
    CHECK(h.lifecycle.phase() == RequestPhase::TimedOut);
    h.releaseLease();
    CHECK(h.workerComplete());
    CHECK(!h.workerComplete());
    CHECK(h.workerCompletions == 1 && h.asyncCompletions == 0 && h.leaseReleases == 1);
}

static void own003_deadline_after_commit_does_not_restore_worker_owner() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(199, 200));
    CHECK(h.lifecycle.timeout());
    CHECK(workerPostCallbackAction(h.lifecycle) == WorkerPostCallbackAction::RelinquishToAsyncOwner);
    CHECK(!workerMayComplete(h.lifecycle) && !h.workerComplete());
    ++h.asyncCompletions;
    h.releaseLease();
    CHECK(h.workerCompletions == 0 && h.asyncCompletions == 1);
}

static void own004_cancellation_after_commit_stays_with_async_owner() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    h.lifecycle.requestCancel();
    CHECK(h.lifecycle.cancelRequested());
    CHECK(h.lifecycle.asyncOwnerCommitted());
    CHECK(!h.workerComplete());
    ++h.asyncCompletions;
    h.releaseLease();
    CHECK(h.workerCompletions == 0 && h.asyncCompletions == 1);
}

static void own005_async_terminal_before_worker_cleanup_is_safe() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    ++h.asyncCompletions; // Sender wins before the worker returns from callback.
    h.releaseLease();
    CHECK(workerPostCallbackAction(h.lifecycle) == WorkerPostCallbackAction::RelinquishToAsyncOwner);
    CHECK(!h.workerComplete());
    CHECK(h.asyncCompletions == 1 && h.workerCompletions == 0 && h.leaseReleases == 1);
}

static void own006_revoke_before_commit_keeps_worker_owner() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    h.lifecycle.requestCancel(); // Represents candidate revoke/cancel before commit.
    CHECK(!h.lifecycle.commitAsyncTransfer(100, 200));
    h.releaseLease();
    CHECK(h.lifecycle.workerOwnsTerminal());
    CHECK(!h.workerComplete());
    CHECK(h.lifecycle.cancel());
    CHECK(h.workerComplete());
    CHECK(h.workerCompletions == 1 && h.asyncCompletions == 0 && h.leaseReleases == 1);
}

static void own007_lease_acquisition_failure_keeps_worker_owner() {
    OwnershipHarness h;
    CHECK(h.gate.claimStop()); // No active lease: stop claims the gate.
    CHECK(!h.gate.tryAcquire());
    CHECK(!h.lifecycle.asyncOwnerCommitted());
    CHECK(h.lifecycle.finish(RequestPhase::Failed));
    CHECK(h.workerComplete());
    CHECK(h.workerCompletions == 1 && h.asyncCompletions == 0);
}

static void own008_defer_failure_releases_provisional_lease() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire()); // SSE acquired a provisional lease.
    h.lifecycle.requestCancel(); // deferCompletion observes cancellation before commit.
    CHECK(!h.lifecycle.commitAsyncTransfer(100, 200));
    h.releaseLease();
    CHECK(h.lifecycle.cancel());
    CHECK(h.workerComplete());
    CHECK(h.workerCompletions == 1 && h.asyncCompletions == 0 && h.leaseReleases == 1);
}

static void own009_core_stop_during_handoff_waits_for_provisional_lease() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(!h.gate.claimStop());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    h.releaseLease();
    CHECK(h.gate.claimStop());
    CHECK(!h.workerComplete());
}

static void own010_core_stop_after_sse_transfer_waits_for_owner_release() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    CHECK(!h.gate.claimStop());
    ++h.asyncCompletions;
    h.releaseLease();
    CHECK(h.gate.claimStop());
    CHECK(!h.workerComplete());
    CHECK(h.asyncCompletions == 1);
}

static void own011_callback_failure_after_commit_cannot_reclaim_request() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    // An application callback may fail/revoke after openStream committed.
    // The production worker disposition is based on owner state, not writer status.
    const bool workerWouldCloseSocket = workerPostCallbackAction(h.lifecycle) !=
        WorkerPostCallbackAction::RelinquishToAsyncOwner;
    CHECK(!workerWouldCloseSocket && !h.workerComplete());
    ++h.asyncCompletions;
    h.releaseLease();
    CHECK(h.asyncCompletions == 1 && h.workerCompletions == 0);
}

static void own012_completion_and_lease_cleanup_are_exactly_once() {
    OwnershipHarness h;
    CHECK(h.gate.tryAcquire());
    CHECK(h.lifecycle.commitAsyncTransfer(100, 200));
    ++h.asyncCompletions;
    h.releaseLease();
    h.releaseLease();
    CHECK(!h.workerComplete());
    CHECK(h.asyncCompletions == 1 && h.leaseReleases == 1 && h.releaseCalls == 2 &&
          h.workerCompletions == 0);
}

static void test_transfer_and_cancel_race_has_one_owner() {
    for (unsigned iteration = 0; iteration < 250; ++iteration) {
        RequestLifecycle lifecycle;
        CHECK(lifecycle.queue() && lifecycle.start() && lifecycle.beginResponse());
        std::atomic<bool> start(false);
        bool transferred = false;
        std::thread committer([&] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            transferred = lifecycle.commitAsyncTransfer(100, 200);
        });
        std::thread canceller([&] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            lifecycle.requestCancel();
        });
        start.store(true, std::memory_order_release);
        committer.join();
        canceller.join();
        CHECK(transferred == lifecycle.asyncOwnerCommitted());
        CHECK(!(lifecycle.workerOwnsTerminal() && lifecycle.asyncOwnerCommitted()));
    }
}

int main() {
    test_handler_timeout_range();
    test_bounded_admission();
    test_terminal_state_and_single_completion();
    test_exactly_one_terminal_winner_under_race();
    test_bounded_body_and_response_accounting();
    test_concurrent_byte_budget_never_exceeds_limit();
    test_wrap_safe_deadline();
    test_cancel_timeout_and_completion_are_terminal_once();
    test_terminal_failure_paths_release_one_admission_slot();
    own001_handoff_success_without_cancellation();
    own002_deadline_before_commit_keeps_worker_owner();
    own003_deadline_after_commit_does_not_restore_worker_owner();
    own004_cancellation_after_commit_stays_with_async_owner();
    own005_async_terminal_before_worker_cleanup_is_safe();
    own006_revoke_before_commit_keeps_worker_owner();
    own007_lease_acquisition_failure_keeps_worker_owner();
    own008_defer_failure_releases_provisional_lease();
    own009_core_stop_during_handoff_waits_for_provisional_lease();
    own010_core_stop_after_sse_transfer_waits_for_owner_release();
    own011_callback_failure_after_commit_cannot_reclaim_request();
    own012_completion_and_lease_cleanup_are_exactly_once();
    test_transfer_and_cancel_race_has_one_owner();
    std::cout << "Request lifecycle and OWN-001..012 terminal ownership handoff: PASS\n";
    return 0;
}
