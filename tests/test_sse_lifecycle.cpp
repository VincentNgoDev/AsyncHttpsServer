#include "AsyncHttpsSseCore.h"

#include <cstdlib>
#include <iostream>
#include <new>
#include <string>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": " #expr "\n"; \
    std::exit(1); \
} } while (0)

using namespace async_https;

static void* testAllocate(void*, size_t bytes) { return malloc(bytes); }
static void testRelease(void*, void* p) { free(p); }

struct Fixture {
    SseClientQueue queue;
    SseEventRecord* slots[3]{};
    Fixture(uint32_t id, uint32_t epoch, void* binding, size_t maxBytes = 256) {
        CHECK(queue.initialize(slots, 3, maxBytes, id, epoch, binding, testAllocate, testRelease, nullptr));
    }
    ~Fixture() { queue.close(); }
};

static SseEventSpec event(const char* name, const char* data, SsePriority priority,
                          SseDropPolicy policy, bool stateRelevant = false,
                          const char* key = nullptr, const char* kind = nullptr) {
    SseEventSpec e{}; e.name = name; e.data = data; e.dataBytes = strlen(data);
    e.priority = priority; e.dropPolicy = policy; e.stateRelevant = stateRelevant;
    e.coalescingKey = key; e.dataKind = kind; return e;
}

static uint32_t sendNext(SseClientQueue& q, const char* expected) {
    SseEventRecord* e = nullptr;
    CHECK(q.takeNext(&e));
    CHECK(std::string(e->data, e->dataBytes) == expected);
    const uint32_t seq = e->sequence;
    CHECK(q.completeSend(seq, true));
    return seq;
}

static void test_slow_fast_client_isolation_and_fifo() {
    int bindingA = 1, bindingB = 2;
    Fixture slow(10, 100, &bindingA), fast(11, 101, &bindingB);
    CHECK(slow.queue.publish(event("update", "a", SsePriority::Normal, SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    CHECK(slow.queue.publish(event("update", "b", SsePriority::Normal, SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    CHECK(fast.queue.publish(event("update", "fast", SsePriority::Normal, SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    CHECK(sendNext(fast.queue, "fast") == 1); // Slow client does not hold the fast queue.
    CHECK(sendNext(slow.queue, "a") == 1);
    CHECK(sendNext(slow.queue, "b") == 2);
    CHECK(slow.queue.acknowledge(10, 100, 2, &bindingA) == SseAckResult::Accepted);
    CHECK(slow.queue.stats().queuedBytes == 0);
}

static void test_same_key_coalescing_preserves_sequence_and_fifo() {
    int binding = 1;
    Fixture f(20, 200, &binding);
    CHECK(f.queue.publish(event("state", "first", SsePriority::Normal,
                                SseDropPolicy::Replaceable, true, "relay", "state")) == SsePublishResult::Queued);
    CHECK(f.queue.publish(event("other", "middle", SsePriority::Normal,
                                SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    CHECK(f.queue.publish(event("state", "new", SsePriority::High,
                                SseDropPolicy::Replaceable, true, "relay", "state")) == SsePublishResult::Coalesced);
    SseEventRecord* e = nullptr;
    CHECK(f.queue.takeNext(&e));
    CHECK(e->sequence == 1 && std::string(e->data, e->dataBytes) == "new");
    CHECK(f.queue.completeSend(1, true));
    CHECK(sendNext(f.queue, "middle") == 2);
    CHECK(f.queue.stats().coalesced == 1);
}

static void test_priority_eviction_retains_fifo_and_never_evicts_inflight() {
    int binding = 1;
    Fixture f(30, 300, &binding, 84);
    CHECK(f.queue.publish(event("evt", "a", SsePriority::Low, SseDropPolicy::Droppable)) == SsePublishResult::Queued);
    CHECK(f.queue.publish(event("evt", "b", SsePriority::Low, SseDropPolicy::Droppable)) == SsePublishResult::Queued);
    CHECK(f.queue.publish(event("evt", "c", SsePriority::Normal, SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    SseEventRecord* inFlight = nullptr;
    CHECK(f.queue.takeNext(&inFlight));
    CHECK(inFlight->sequence == 1);
    CHECK(f.queue.publish(event("evt", "urgent", SsePriority::Critical,
                                SseDropPolicy::Droppable)) == SsePublishResult::Queued);
    CHECK(std::string(inFlight->data, inFlight->dataBytes) == "a");
    CHECK(f.queue.completeSend(1, true));
    CHECK(f.queue.stats().evicted == 1); // low-priority queued b yields, but in-flight a stays immutable
    CHECK(sendNext(f.queue, "c") == 3);
    CHECK(sendNext(f.queue, "urgent") == 4);
    CHECK(f.queue.needsResync());
}

static void test_event_and_byte_saturation_priority_policy() {
    int binding = 1;
    Fixture f(40, 400, &binding, 70);
    CHECK(f.queue.publish(event("x", "1234567890", SsePriority::Low,
                                SseDropPolicy::Droppable)) == SsePublishResult::Queued);
    CHECK(f.queue.publish(event("x", "abcdefghij", SsePriority::Normal,
                                SseDropPolicy::Droppable)) == SsePublishResult::Queued);
    CHECK(f.queue.publish(event("x", "drop", SsePriority::Low,
                                SseDropPolicy::Droppable, true)) == SsePublishResult::Dropped);
    CHECK(f.queue.needsResync()); // loss of final state-relevant event still marks a gap
    CHECK(f.queue.stats().queuedEvents == 2);
    CHECK(f.queue.stats().queuedBytes <= 70);
    CHECK(f.queue.acknowledge(40, 400, 1, &binding) == SseAckResult::Gap);
}

static void test_replacement_failure_and_non_droppable_overflow_close_client() {
    int binding = 1;
    Fixture replaceable(50, 500, &binding, 40);
    CHECK(replaceable.queue.publish(event("s", "a", SsePriority::Normal,
                                         SseDropPolicy::Replaceable, true, "k", "state")) == SsePublishResult::Queued);
    CHECK(replaceable.queue.publish(event("s", "a payload too large to fit", SsePriority::Normal,
                                         SseDropPolicy::Replaceable, true, "k", "state")) == SsePublishResult::Closed);
    CHECK(replaceable.queue.closed() && replaceable.queue.needsResync());

    Fixture critical(51, 501, &binding, 40);
    CHECK(critical.queue.publish(event("control", "first", SsePriority::Critical,
                                       SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    CHECK(critical.queue.publish(event("control", "second", SsePriority::Critical,
                                       SseDropPolicy::NonDroppable, true)) == SsePublishResult::Closed);
    CHECK(critical.queue.closed() && critical.queue.stats().queuedEvents == 0);
}

static void test_ack_binding_epoch_gap_and_reconnect_hint() {
    int correct = 1, wrong = 2;
    Fixture f(60, 600, &correct);
    CHECK(f.queue.publish(event("control", "one", SsePriority::Critical,
                                SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    CHECK(f.queue.acknowledge(60, 600, 1, &wrong) == SseAckResult::WrongContext);
    CHECK(f.queue.acknowledge(60, 599, 1, &correct) == SseAckResult::WrongStream);
    CHECK(f.queue.acknowledge(60, 600, 1, &correct) == SseAckResult::BeyondSent);
    CHECK(sendNext(f.queue, "one") == 1);
    CHECK(f.queue.acknowledge(60, 600, 1, &correct) == SseAckResult::Accepted);
    CHECK(f.queue.acknowledge(60, 600, 1, &correct) == SseAckResult::Backward);
    CHECK(f.queue.validateResumeHint(nullptr) == SseResumeResult::NewStream);
    CHECK(f.queue.validateResumeHint("600-1-1") == SseResumeResult::ResyncRequired);
    CHECK(f.queue.validateResumeHint("4294967295-4294967295-4294967295") == SseResumeResult::ResyncRequired);
    CHECK(f.queue.validateResumeHint("600-1-4294967296") == SseResumeResult::Invalid);
    CHECK(f.queue.validateResumeHint("600-x-1") == SseResumeResult::Invalid);
    CHECK(f.queue.validateResumeHint("0-1-1") == SseResumeResult::Invalid);
    CHECK(f.queue.validateResumeHint("this-id-is-way-too-long-for-this-contract") == SseResumeResult::Invalid);
}

static void test_frame_bound_covers_multiline_payloads_and_overflow() {
    size_t bytes = 0;
    CHECK(sseFrameBufferBytes(0, &bytes) && bytes == 84);
    CHECK(sseFrameBufferBytes(65535, &bytes) && bytes == 458829);
    CHECK(!sseFrameBufferBytes(SIZE_MAX, &bytes));
}

static void test_send_failure_closes_and_releases_client_queue() {
    int binding = 1;
    Fixture f(70, 700, &binding);
    CHECK(f.queue.publish(event("x", "queued", SsePriority::Normal,
                                SseDropPolicy::NonDroppable)) == SsePublishResult::Queued);
    SseEventRecord* inFlight = nullptr;
    CHECK(f.queue.takeNext(&inFlight));
    CHECK(!f.queue.completeSend(inFlight->sequence, false));
    CHECK(f.queue.closed() && f.queue.needsResync());
    CHECK(f.queue.stats().queuedBytes == 0);
}

int main() {
    test_slow_fast_client_isolation_and_fifo();
    test_same_key_coalescing_preserves_sequence_and_fifo();
    test_priority_eviction_retains_fifo_and_never_evicts_inflight();
    test_event_and_byte_saturation_priority_policy();
    test_replacement_failure_and_non_droppable_overflow_close_client();
    test_ack_binding_epoch_gap_and_reconnect_hint();
    test_frame_bound_covers_multiline_payloads_and_overflow();
    test_send_failure_closes_and_releases_client_queue();
    std::cout << "SSE isolated queues, overflow policy, sequence/ACK/resync and cleanup: PASS\n";
    return 0;
}
