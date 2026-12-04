/** @file AsyncHttpsSseCore.h
 * @brief Public event-frame and SSE result data types.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace async_https {

/** @brief Maximum encoded length of an SSE resume ID (`client-stream-epoch`). */
static const size_t SSE_LAST_EVENT_ID_MAX_BYTES = 32;

/** @brief Compute a safe capacity for the largest SSE frame at `maxEventBytes`.
 * @param maxEventBytes Maximum raw event payload size.
 * @param outputBytes Receives the required frame-buffer capacity.
 * @return `false` when `outputBytes` is null or size arithmetic would overflow.
 */
inline bool sseFrameBufferBytes(size_t maxEventBytes, size_t* outputBytes) {
    if (outputBytes == nullptr || maxEventBytes > (SIZE_MAX - 84) / 7) return false;
    *outputBytes = 84 + maxEventBytes * 7;
    return true;
}

/** @brief Scheduling priority applied to queued SSE events. */
enum class SsePriority : uint8_t { Low = 0, Normal = 1, High = 2, Critical = 3 };
/** @brief Queue-overflow behavior for an SSE event. */
enum class SseDropPolicy : uint8_t { Replaceable = 0, Droppable = 1, NonDroppable = 2 };
/** @brief Queue-admission outcome from `AsyncHttpsSse::publish*()`. */
enum class SsePublishResult : uint8_t {
    Queued,      /**< Accepted into a client queue. */
    Coalesced,   /**< Replaced an older queued replaceable event. */
    Dropped,     /**< A droppable event was rejected by bounded queue policy. */
    Closed,      /**< Target stream is closed. */
    Invalid,     /**< Token or event specification is invalid. */
    NoMemory,    /**< Required bounded event storage could not be allocated. */
    Busy,        /**< Non-blocking synchronization could not acquire the manager lock. */
    Partial,     /**< Broadcast was accepted by some, but not all, active clients. */
};
/** @brief Application-ACK validation outcome. */
enum class SseAckResult : uint8_t {
    Accepted,    /**< ACK advanced the acknowledged sequence. */
    Invalid,     /**< Token or sequence is invalid. */
    WrongStream, /**< Token does not identify the current stream. */
    WrongContext,/**< Caller binding does not match the subscribed client. */
    Backward,    /**< ACK moves behind the current acknowledgement. */
    BeyondSent,  /**< ACK refers to an event not sent to the client. */
    Gap,         /**< ACK skips an unresolved sequence gap. */
    Closed,      /**< Stream is closed. */
    Disabled,    /**< Application ACK was not enabled in SseConfig. */
};
/** @brief Result of validating an SSE reconnect resume hint. */
enum class SseResumeResult : uint8_t {
    NewStream,      /**< No usable prior-event hint; start a new stream. */
    ResyncRequired, /**< Prior state cannot be resumed; application should send a fresh snapshot. */
    Invalid,        /**< Hint syntax or token is invalid. */
};

/** @brief Application-owned event description copied into bounded SSE storage. */
struct SseEventSpec {
    const char* name;             /**< Event name; must fit the configured event-name bound. */
    const char* data;             /**< UTF-8 payload bytes; each line is framed as an SSE data line. */
    size_t dataBytes;             /**< Payload length; data is not required to be NUL-terminated. */
    SsePriority priority;         /**< Sender scheduling priority. */
    SseDropPolicy dropPolicy;     /**< Queue-full policy for this event. */
    const char* coalescingKey;    /**< Optional key for replacing a queued replaceable event. */
    const char* dataKind;         /**< Optional application data-kind label included in frame metadata. */
    bool stateRelevant;           /**< Marks state events that require resynchronization after a gap. */
};

/** @brief Bounded framed event record used by the SSE queue and formatter. */
struct SseEventRecord {
    char name[32];                /**< Stored event name. */
    char key[32];                 /**< Stored coalescing key, if any. */
    char kind[32];                /**< Stored data-kind label, if any. */
    char* data;                   /**< Payload storage allocated by the configured SSE allocator. */
    size_t dataBytes;             /**< Payload byte length. */
    size_t accountedBytes;        /**< Queue budget charged for payload and framing. */
    uint32_t sequence;            /**< Sequence within a stream epoch. */
    SsePriority priority;          /**< Scheduling priority. */
    SseDropPolicy dropPolicy;      /**< Overflow policy. */
    bool stateRelevant;            /**< Whether a delivery gap requires a state resync. */
};

typedef void* (*SseAllocate)(void* context, size_t bytes);
typedef void (*SseRelease)(void* context, void* ptr);

/** @brief Snapshot of bounded queue, delivery, ACK, and resynchronization counters. */
struct SseQueueStats {
    size_t queuedEvents;        /**< Events currently queued. */
    size_t queuedBytes;         /**< Queue bytes currently charged. */
    size_t eventHighWater;      /**< Maximum queued event count observed. */
    size_t byteHighWater;       /**< Maximum queued bytes observed. */
    uint32_t lastSent;          /**< Most recently completed send sequence. */
    uint32_t lastAcknowledged;  /**< Most recently accepted application ACK. */
    uint32_t enqueued;          /**< Total accepted events. */
    uint32_t sent;              /**< Total successful sends. */
    uint32_t dropped;           /**< Total events dropped by queue policy. */
    uint32_t coalesced;         /**< Total queued events replaced by coalescing keys. */
    uint32_t evicted;           /**< Total older events evicted to satisfy queue policy. */
    uint32_t rejectedAcks;      /**< Total rejected ACK attempts. */
    bool resyncRequired;        /**< A state-relevant gap requires a fresh application snapshot. */
    bool closed;                /**< Whether the queue is closed. */
};

/** @brief Internal transport-neutral queue used by `AsyncHttpsSse`.
 *
 * Its storage and payload allocator are supplied by the manager. The type is
 * defined in this header for implementation and regression-test reuse; direct
 * application use is unsupported, and its member names are not part of the
 * stable application-level API.
 */
class SseClientQueue {
public:
    SseClientQueue()
        : slots_(nullptr), capacity_(0), maxBytes_(0), queued_(0), queuedBytes_(0),
          allocator_(nullptr), releaser_(nullptr), allocatorContext_(nullptr), inFlight_(nullptr),
          streamId_(0), epoch_(0), nextSequence_(1), lastSent_(0), lastAck_(0),
          binding_(nullptr), needsResync_(false), closed_(true), eventHighWater_(0),
          byteHighWater_(0), enqueued_(0), sent_(0), dropped_(0), coalesced_(0),
          evicted_(0), rejectedAcks_(0) {}

    static bool validEventSpec(const SseEventSpec& spec) { return validSpec(spec); }

    bool initialize(SseEventRecord** slots, size_t capacity, size_t maxBytes,
                    uint32_t streamId, uint32_t epoch, void* binding,
                    SseAllocate allocator, SseRelease releaser, void* allocatorContext) {
        if (slots == nullptr || capacity == 0 || maxBytes == 0 || streamId == 0 || epoch == 0 ||
            allocator == nullptr || releaser == nullptr) return false;
        slots_ = slots; capacity_ = capacity; maxBytes_ = maxBytes;
        streamId_ = streamId; epoch_ = epoch; binding_ = binding;
        allocator_ = allocator; releaser_ = releaser; allocatorContext_ = allocatorContext;
        queued_ = queuedBytes_ = 0; inFlight_ = nullptr; nextSequence_ = 1;
        lastSent_ = lastAck_ = 0; needsResync_ = false; closed_ = false;
        eventHighWater_ = byteHighWater_ = 0;
        enqueued_ = sent_ = dropped_ = coalesced_ = evicted_ = rejectedAcks_ = 0;
        return true;
    }

    SsePublishResult publish(const SseEventSpec& spec) {
        if (closed_) return SsePublishResult::Closed;
        if (!validSpec(spec)) return SsePublishResult::Invalid;
        const size_t nameBytes = strlen(spec.name);
        const size_t accounted = nameBytes + spec.dataBytes + 24; // SSE framing and id overhead.
        SseEventRecord* replace = findCoalescible(spec);
        SseEventRecord* fresh = allocateEvent(spec, accounted);
        if (fresh == nullptr) return SsePublishResult::NoMemory;

        if (replace != nullptr) {
            const size_t withoutOld = queuedBytes_ - replace->accountedBytes;
            if (accounted > maxBytes_ || withoutOld > maxBytes_ - accounted) {
                releaseEvent(fresh);
                return overflow(spec);
            }
            fresh->sequence = replace->sequence;
            const size_t index = indexOf(replace);
            releaseEvent(replace);
            slots_[index] = fresh;
            queuedBytes_ = withoutOld + accounted;
            ++coalesced_;
            updateHighWater();
            return SsePublishResult::Coalesced;
        }

        while ((queued_ >= capacity_ || accounted > maxBytes_ || queuedBytes_ > maxBytes_ - accounted) &&
               spec.dropPolicy == SseDropPolicy::Droppable) {
            const size_t victim = lowestLowerPriorityDroppable(spec.priority);
            if (victim == capacity_) break;
            evictAt(victim);
        }
        if (queued_ >= capacity_ || accounted > maxBytes_ || queuedBytes_ > maxBytes_ - accounted) {
            releaseEvent(fresh);
            return overflow(spec);
        }
        if (nextSequence_ == 0 || nextSequence_ == UINT32_MAX) {
            releaseEvent(fresh);
            needsResync_ = true;
            closed_ = true;
            return SsePublishResult::Closed;
        }
        fresh->sequence = nextSequence_++;
        slots_[queued_++] = fresh;
        queuedBytes_ += accounted;
        ++enqueued_;
        updateHighWater();
        return SsePublishResult::Queued;
    }

    bool takeNext(SseEventRecord** event) {
        if (event == nullptr || closed_ || inFlight_ != nullptr || queued_ == 0) return false;
        inFlight_ = slots_[0];
        for (size_t i = 1; i < queued_; ++i) slots_[i - 1] = slots_[i];
        --queued_;
        queuedBytes_ -= inFlight_->accountedBytes;
        *event = inFlight_;
        return true;
    }

    bool completeSend(uint32_t sequence, bool success) {
        if (inFlight_ == nullptr || inFlight_->sequence != sequence) return false;
        if (success) {
            lastSent_ = sequence;
            ++sent_;
        } else {
            needsResync_ = true;
        }
        releaseEvent(inFlight_);
        inFlight_ = nullptr;
        if (!success) close();
        return success;
    }

    SseAckResult acknowledge(uint32_t streamId, uint32_t epoch, uint32_t sequence, void* binding) {
        if (closed_) return reject(SseAckResult::Closed);
        if (streamId != streamId_ || epoch != epoch_) return reject(SseAckResult::WrongStream);
        if (binding != binding_) return reject(SseAckResult::WrongContext);
        if (needsResync_) return reject(SseAckResult::Gap);
        if (sequence <= lastAck_) return reject(SseAckResult::Backward);
        if (sequence > lastSent_) return reject(SseAckResult::BeyondSent);
        lastAck_ = sequence;
        return SseAckResult::Accepted;
    }

    SseResumeResult validateResumeHint(const char* lastEventId) const {
        if (lastEventId == nullptr || lastEventId[0] == '\0') return SseResumeResult::NewStream;
        size_t length = strlen(lastEventId);
        if (length > SSE_LAST_EVENT_ID_MAX_BYTES) return SseResumeResult::Invalid;
        uint32_t values[3]{};
        size_t index = 0;
        for (size_t field = 0; field < 3; ++field) {
            const size_t start = index;
            uint32_t value = 0;
            while (index < length && lastEventId[index] >= '0' && lastEventId[index] <= '9') {
                const uint32_t digit = static_cast<uint32_t>(lastEventId[index] - '0');
                if (value > (UINT32_MAX - digit) / 10) return SseResumeResult::Invalid;
                value = value * 10 + digit;
                ++index;
            }
            if (index == start || index - start > 10 ||
                (index - start > 1 && lastEventId[start] == '0')) return SseResumeResult::Invalid;
            values[field] = value;
            if (field < 2) {
                if (index >= length || lastEventId[index] != '-') return SseResumeResult::Invalid;
                ++index;
            }
        }
        if (index != length || values[0] == 0 || values[1] == 0 || values[2] == 0)
            return SseResumeResult::Invalid;
        // No replay store is retained by this implementation. Any existing id
        // is a hint only and requires application snapshot recovery.
        return SseResumeResult::ResyncRequired;
    }

    void markResync() { needsResync_ = true; }

    void close() {
        closed_ = true;
        while (queued_ != 0) evictAt(queued_ - 1);
        if (inFlight_ != nullptr) { releaseEvent(inFlight_); inFlight_ = nullptr; }
    }

    uint32_t streamId() const { return streamId_; }
    uint32_t epoch() const { return epoch_; }
    bool needsResync() const { return needsResync_; }
    bool closed() const { return closed_; }
    SseQueueStats stats() const {
        SseQueueStats s{};
        s.queuedEvents = queued_; s.queuedBytes = queuedBytes_;
        s.eventHighWater = eventHighWater_; s.byteHighWater = byteHighWater_;
        s.lastSent = lastSent_; s.lastAcknowledged = lastAck_;
        s.enqueued = enqueued_; s.sent = sent_; s.dropped = dropped_;
        s.coalesced = coalesced_; s.evicted = evicted_; s.rejectedAcks = rejectedAcks_;
        s.resyncRequired = needsResync_; s.closed = closed_;
        return s;
    }

private:
    static bool validSpec(const SseEventSpec& s) {
        if (s.name == nullptr || s.data == nullptr || s.dataBytes == 0 || strlen(s.name) == 0 ||
            strlen(s.name) >= 32 || s.dataBytes > UINT16_MAX ||
            static_cast<uint8_t>(s.priority) > static_cast<uint8_t>(SsePriority::Critical) ||
            static_cast<uint8_t>(s.dropPolicy) > static_cast<uint8_t>(SseDropPolicy::NonDroppable)) return false;
        for (const char* p = s.name; *p != '\0'; ++p) if (*p == '\r' || *p == '\n') return false;
        if (s.coalescingKey != nullptr && strlen(s.coalescingKey) >= 32) return false;
        if (s.dataKind != nullptr && strlen(s.dataKind) >= 32) return false;
        if ((s.coalescingKey == nullptr) != (s.dataKind == nullptr)) return false;
        return true;
    }

    SseEventRecord* allocateEvent(const SseEventSpec& s, size_t accounted) {
        SseEventRecord* e = static_cast<SseEventRecord*>(allocator_(allocatorContext_, sizeof(SseEventRecord)));
        if (e == nullptr) return nullptr;
        memset(e, 0, sizeof(*e));
        e->data = static_cast<char*>(allocator_(allocatorContext_, s.dataBytes));
        if (e->data == nullptr) { releaser_(allocatorContext_, e); return nullptr; }
        memcpy(e->name, s.name, strlen(s.name) + 1);
        if (s.coalescingKey != nullptr) memcpy(e->key, s.coalescingKey, strlen(s.coalescingKey) + 1);
        if (s.dataKind != nullptr) memcpy(e->kind, s.dataKind, strlen(s.dataKind) + 1);
        memcpy(e->data, s.data, s.dataBytes);
        e->dataBytes = s.dataBytes; e->accountedBytes = accounted;
        e->priority = s.priority; e->dropPolicy = s.dropPolicy; e->stateRelevant = s.stateRelevant;
        return e;
    }

    void releaseEvent(SseEventRecord* e) {
        if (e == nullptr) return;
        releaser_(allocatorContext_, e->data);
        releaser_(allocatorContext_, e);
    }

    SseEventRecord* findCoalescible(const SseEventSpec& s) const {
        if (s.dropPolicy != SseDropPolicy::Replaceable || s.coalescingKey == nullptr) return nullptr;
        for (size_t i = 0; i < queued_; ++i) {
            SseEventRecord* e = slots_[i];
            if (e->dropPolicy == SseDropPolicy::Replaceable && strcmp(e->key, s.coalescingKey) == 0 &&
                strcmp(e->kind, s.dataKind) == 0) return e;
        }
        return nullptr;
    }

    size_t indexOf(const SseEventRecord* event) const {
        for (size_t i = 0; i < queued_; ++i) if (slots_[i] == event) return i;
        return capacity_;
    }

    size_t lowestLowerPriorityDroppable(SsePriority incoming) const {
        size_t victim = capacity_;
        for (size_t i = 0; i < queued_; ++i) {
            const SseEventRecord* e = slots_[i];
            if (e->dropPolicy != SseDropPolicy::Droppable || e->priority >= incoming) continue;
            if (victim == capacity_ || e->priority < slots_[victim]->priority) victim = i;
        }
        return victim;
    }

    void evictAt(size_t index) {
        SseEventRecord* e = slots_[index];
        queuedBytes_ -= e->accountedBytes;
        needsResync_ = true; // Removing an admitted sequence creates a gap.
        releaseEvent(e);
        for (size_t i = index + 1; i < queued_; ++i) slots_[i - 1] = slots_[i];
        --queued_;
        ++evicted_;
    }

    SsePublishResult overflow(const SseEventSpec& spec) {
        if (spec.dropPolicy == SseDropPolicy::Droppable) {
            ++dropped_;
            if (spec.stateRelevant) needsResync_ = true;
            return SsePublishResult::Dropped;
        }
        if (spec.dropPolicy == SseDropPolicy::Replaceable || spec.dropPolicy == SseDropPolicy::NonDroppable) {
            if (spec.stateRelevant) needsResync_ = true;
            close();
            return SsePublishResult::Closed;
        }
        return SsePublishResult::Invalid;
    }

    SseAckResult reject(SseAckResult result) { ++rejectedAcks_; return result; }
    void updateHighWater() {
        if (queued_ > eventHighWater_) eventHighWater_ = queued_;
        if (queuedBytes_ > byteHighWater_) byteHighWater_ = queuedBytes_;
    }

    SseEventRecord** slots_;
    size_t capacity_;
    size_t maxBytes_;
    size_t queued_;
    size_t queuedBytes_;
    SseAllocate allocator_;
    SseRelease releaser_;
    void* allocatorContext_;
    SseEventRecord* inFlight_;
    uint32_t streamId_;
    uint32_t epoch_;
    uint32_t nextSequence_;
    uint32_t lastSent_;
    uint32_t lastAck_;
    void* binding_;
    bool needsResync_;
    bool closed_;
    size_t eventHighWater_;
    size_t byteHighWater_;
    uint32_t enqueued_;
    uint32_t sent_;
    uint32_t dropped_;
    uint32_t coalesced_;
    uint32_t evicted_;
    uint32_t rejectedAcks_;
};

}  // namespace async_https
