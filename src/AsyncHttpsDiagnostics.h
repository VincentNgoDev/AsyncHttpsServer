#pragma once

#include <Arduino.h>

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <string.h>

namespace async_https {
namespace diagnostics {

struct Event {
    uint32_t sequence;
    uint32_t timestampMs;
    int16_t socket;
    int32_t code;
    uint32_t bytes;
    uint32_t aux;
    char stage[32];
    char detail[40];
};

struct EventRing {
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    Event events[64] = {};
    uint32_t writes = 0;
};

inline EventRing& eventRing() {
    static EventRing ring;
    return ring;
}

inline void copyText(char* target, size_t capacity, const char* source) {
    if (capacity == 0) return;
    size_t index = 0;
    if (source != nullptr) {
        while (source[index] != '\0' && index + 1 < capacity) {
            target[index] = source[index];
            ++index;
        }
    }
    target[index] = '\0';
}

inline void recordEvent(const char* stage, int socket, int code, size_t bytes, uint32_t aux,
                        const char* detail) {
    EventRing& ring = eventRing();
    portENTER_CRITICAL(&ring.mux);
    Event& event = ring.events[ring.writes % 64U];
    event.sequence = ring.writes;
    event.timestampMs = millis();
    event.socket = static_cast<int16_t>(socket);
    event.code = static_cast<int32_t>(code);
    event.bytes = static_cast<uint32_t>(bytes);
    event.aux = aux;
    copyText(event.stage, sizeof(event.stage), stage == nullptr ? "unknown" : stage);
    copyText(event.detail, sizeof(event.detail), detail);
    ++ring.writes;
    portEXIT_CRITICAL(&ring.mux);
}

inline size_t copyRecentEvents(Event* output, size_t capacity, uint32_t* totalWrites = nullptr) {
    if (output == nullptr || capacity == 0) return 0;
    EventRing& ring = eventRing();
    portENTER_CRITICAL(&ring.mux);
    const uint32_t total = ring.writes;
    if (totalWrites != nullptr) *totalWrites = total;
    size_t count = total < 64U ? static_cast<size_t>(total) : 64U;
    if (count > capacity) count = capacity;
    const uint32_t first = total - static_cast<uint32_t>(count);
    for (size_t index = 0; index < count; ++index) {
        output[index] = ring.events[(first + static_cast<uint32_t>(index)) % 64U];
    }
    portEXIT_CRITICAL(&ring.mux);
    return count;
}

inline void trace(const char* stage,
                  int socket,
                  int code = 0,
                  size_t bytes = 0,
                  uint32_t aux = 0,
                  const char* detail = nullptr) {
    recordEvent(stage, socket, code, bytes, aux, detail);
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const size_t freeInternal = heap_caps_get_free_size(internalCaps);
    const size_t minInternal = heap_caps_get_minimum_free_size(internalCaps);
    const size_t largestInternal = heap_caps_get_largest_free_block(internalCaps);
    const size_t freeDma = heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t largestDma = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t freePsram = heap_caps_get_free_size(psramCaps);
    const size_t largestPsram = heap_caps_get_largest_free_block(psramCaps);
    Serial.printf("AHTTPS_DIAG t_ms=%lu stage=%s fd=%d code=%d bytes=%u aux=%lu "
                  "free_int=%u min_int=%u largest_int=%u free_dma=%u largest_dma=%u "
                  "free_psram=%u largest_psram=%u detail=%s\n",
                  static_cast<unsigned long>(millis()), stage == nullptr ? "unknown" : stage,
                  socket, code, static_cast<unsigned>(bytes), static_cast<unsigned long>(aux),
                  static_cast<unsigned>(freeInternal), static_cast<unsigned>(minInternal),
                  static_cast<unsigned>(largestInternal), static_cast<unsigned>(freeDma),
                  static_cast<unsigned>(largestDma), static_cast<unsigned>(freePsram),
                  static_cast<unsigned>(largestPsram), detail == nullptr ? "-" : detail);
}

inline void traceAllocation(const char* name, size_t requested, const void* ptr, uint32_t caps) {
    const size_t actual = ptr == nullptr ? 0 : heap_caps_get_allocated_size(const_cast<void*>(ptr));
    const char* region = ptr == nullptr ? "none" :
        (esp_ptr_external_ram(ptr) ? "psram" : (esp_ptr_internal(ptr) ? "internal" : "other"));
    Serial.printf("AHTTPS_ALLOC t_ms=%lu name=%s requested=%u actual_block=%u caps=0x%lx region=%s\n",
                  static_cast<unsigned long>(millis()), name == nullptr ? "unknown" : name,
                  static_cast<unsigned>(requested), static_cast<unsigned>(actual),
                  static_cast<unsigned long>(caps), region);
}

inline void traceHeapDelta(const char* name, size_t freeBefore, size_t freeAfter, uint32_t caps) {
    const size_t delta = freeBefore >= freeAfter ? freeBefore - freeAfter : freeAfter - freeBefore;
    Serial.printf("AHTTPS_HEAP_DELTA t_ms=%lu name=%s free_before=%u free_after=%u absolute_delta=%u caps=0x%lx\n",
                  static_cast<unsigned long>(millis()), name == nullptr ? "unknown" : name,
                  static_cast<unsigned>(freeBefore), static_cast<unsigned>(freeAfter),
                  static_cast<unsigned>(delta), static_cast<unsigned long>(caps));
}

}  // namespace diagnostics
}  // namespace async_https

#else

namespace async_https {
namespace diagnostics {

struct Event {};
inline size_t copyRecentEvents(Event*, size_t, uint32_t* = nullptr) { return 0; }

inline void trace(const char*, int, int = 0, size_t = 0, uint32_t = 0, const char* = nullptr) {}
inline void traceAllocation(const char*, size_t, const void*, uint32_t) {}
inline void traceHeapDelta(const char*, size_t, size_t, uint32_t) {}

}  // namespace diagnostics
}  // namespace async_https

#endif
