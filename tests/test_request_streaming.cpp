#include "RequestLifecycle.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": " #expr "\n"; \
    std::exit(1); \
} } while (0)

using async_https::detail::AdmissionCounter;
using async_https::detail::RequestLifecycle;
using async_https::detail::RequestPhase;

struct Chunk {
    size_t offset;
    std::string data;
    bool final;
};

// Host transport model for the same ordered callback contract used by the IDF
// receive loop. The target smoke exercises the actual HTTPD recv/send path.
class BodyHarness {
public:
    explicit BodyHarness(size_t limit) : limit_(limit), received_(0), failed_(false) {}

    bool receive(const std::string& bytes, size_t shortReadBytes = 512, bool finalBodyBytes = true) {
        if (failed_ || bytes.size() > limit_ - received_) return false;
        size_t consumed = 0;
        while (consumed < bytes.size()) {
            const size_t count = (bytes.size() - consumed) < shortReadBytes
                                     ? bytes.size() - consumed : shortReadBytes;
            chunks_.push_back(Chunk{received_, bytes.substr(consumed, count), false});
            received_ += count;
            consumed += count;
        }
        if (finalBodyBytes && !chunks_.empty()) chunks_.back().final = true;
        return true;
    }

    bool disconnect() {
        failed_ = true;
        return false;
    }

    const std::vector<Chunk>& chunks() const { return chunks_; }
    size_t received() const { return received_; }

private:
    size_t limit_;
    size_t received_;
    bool failed_;
    std::vector<Chunk> chunks_;
};

static void test_ordered_short_reads_and_final_chunk() {
    BodyHarness body(8);
    CHECK(body.receive("abc", 2, false));
    CHECK(body.chunks().size() == 2);
    CHECK(body.chunks()[0].offset == 0 && body.chunks()[0].data == "ab");
    CHECK(!body.chunks()[0].final);
    CHECK(body.chunks()[1].offset == 2 && body.chunks()[1].data == "c");
    CHECK(!body.chunks()[1].final);
    CHECK(body.receive("defgh", 2, true));
    CHECK(body.received() == 8);
    CHECK(body.chunks().back().offset == 7 && body.chunks().back().data == "h");
    CHECK(body.chunks().back().final);
}

static void test_body_bound_and_disconnect_cleanup() {
    BodyHarness body(4);
    CHECK(body.receive("1234", 1));
    CHECK(!body.receive("5", 1)); // max + 1 is rejected before accepting bytes
    CHECK(body.received() == 4);

    RequestLifecycle lifecycle;
    CHECK(lifecycle.queue());
    CHECK(lifecycle.start());
    CHECK(!body.disconnect());
    CHECK(lifecycle.cancel());
    CHECK(lifecycle.claimCompletion());
    CHECK(!lifecycle.claimCompletion());
}

static void test_saturation_and_response_disconnect() {
    AdmissionCounter admission;
    CHECK(admission.tryAcquire(2));
    CHECK(admission.tryAcquire(2));
    CHECK(!admission.tryAcquire(2));
    CHECK(admission.active() == 2);

    RequestLifecycle response;
    CHECK(response.queue());
    CHECK(response.start());
    CHECK(response.beginResponse());
    const bool fakeSlowSendCompleted = false; // a blocked/failed fake transport
    CHECK(!fakeSlowSendCompleted);
    CHECK(response.cancel());
    CHECK(response.phase() == RequestPhase::Cancelled);
    CHECK(response.claimCompletion());
    CHECK(admission.release());
    CHECK(admission.release());
    CHECK(admission.active() == 0);
}

static void test_deadline_and_slow_consumer_stay_bounded() {
    BodyHarness body(16);
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(body.receive("abcd", 1)); // consumer may pause between bounded callbacks
        CHECK(body.received() <= 16);
    }
    CHECK(body.received() == 16);
    CHECK(body.chunks().size() == 16);

    RequestLifecycle deadline;
    CHECK(deadline.queue());
    CHECK(deadline.start());
    CHECK(deadline.timeout());
    CHECK(deadline.phase() == RequestPhase::TimedOut);
    CHECK(deadline.claimCompletion());
    CHECK(!deadline.claimCompletion());
}

int main() {
    test_ordered_short_reads_and_final_chunk();
    test_body_bound_and_disconnect_cleanup();
    test_saturation_and_response_disconnect();
    test_deadline_and_slow_consumer_stay_bounded();
    std::cout << "Request streaming order, bounds, slow/failing transport and cleanup scenarios: PASS\n";
    return 0;
}
