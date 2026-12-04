#pragma once

#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp32-hal-psram.h>

#include <new>
#include <stddef.h>

namespace async_https {
namespace memory {

#if defined(ASYNC_HTTPS_ENABLE_DIAGNOSTICS)
inline int& psramFailureCountdown() { static int remaining = -1; return remaining; }
inline int& requestContextFailureCountdown() { static int remaining = -1; return remaining; }
inline int& requestBodyFailureCountdown() { static int remaining = -1; return remaining; }
inline int& internalFailureCountdown() { static int remaining = -1; return remaining; }
inline int& psramAvailableOverride() { static int value = -1; return value; }
inline void failNextPsramAllocation() { psramFailureCountdown() = 0; }
inline void failNextRequestContextAllocation() { requestContextFailureCountdown() = 0; }
inline void failNextRequestBodyAllocation() { requestBodyFailureCountdown() = 0; }
inline void failPsramAllocationAfter(int successfulAllocations) {
    psramFailureCountdown() = successfulAllocations < 0 ? -1 : successfulAllocations;
}
inline void failInternalAllocationAfter(int successfulAllocations) {
    internalFailureCountdown() = successfulAllocations < 0 ? -1 : successfulAllocations;
}
inline void overridePsramAvailableForTest(bool available) { psramAvailableOverride() = available ? 1 : 0; }
inline void clearPsramAvailableOverrideForTest() { psramAvailableOverride() = -1; }
inline bool shouldFailPsramAllocation() {
    int& remaining = psramFailureCountdown();
    if (remaining < 0) return false;
    if (remaining == 0) { remaining = -1; return true; }
    --remaining;
    return false;
}
inline bool shouldFailRequestContextAllocation() {
    int& remaining = requestContextFailureCountdown();
    if (remaining < 0) return false;
    if (remaining == 0) { remaining = -1; return true; }
    --remaining;
    return false;
}
inline bool shouldFailRequestBodyAllocation() {
    int& remaining = requestBodyFailureCountdown();
    if (remaining < 0) return false;
    if (remaining == 0) { remaining = -1; return true; }
    --remaining;
    return false;
}
inline bool shouldFailInternalAllocation() {
    int& remaining = internalFailureCountdown();
    if (remaining < 0) return false;
    if (remaining == 0) { remaining = -1; return true; }
    --remaining;
    return false;
}
inline bool isPsramAvailable() {
    return psramAvailableOverride() < 0 ? psramFound() : psramAvailableOverride() != 0;
}
#else
inline bool shouldFailPsramAllocation() { return false; }
inline bool shouldFailRequestContextAllocation() { return false; }
inline bool shouldFailRequestBodyAllocation() { return false; }
inline bool shouldFailInternalAllocation() { return false; }
inline bool isPsramAvailable() { return psramFound(); }
#endif

inline void* allocatePsram(size_t bytes, bool clear = false) {
    if (bytes == 0 || !isPsramAvailable() || shouldFailPsramAllocation()) return nullptr;
    void* ptr = clear ? heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                      : heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != nullptr && !esp_ptr_external_ram(ptr)) {
        heap_caps_free(ptr);
        return nullptr;
    }
    return ptr;
}

inline void releasePsram(void* ptr) {
    heap_caps_free(ptr);
}

inline void releaseInternal(void* ptr) {
    heap_caps_free(ptr);
}

inline void* allocateInternal(size_t bytes, bool clear = false) {
    if (bytes == 0 || shouldFailInternalAllocation()) return nullptr;
    void* ptr = clear ? heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
                      : heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ptr != nullptr && !esp_ptr_internal(ptr)) {
        heap_caps_free(ptr);
        return nullptr;
    }
    return ptr;
}

}  // namespace memory
}  // namespace async_https
