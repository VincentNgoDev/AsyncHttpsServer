#include "Arduino.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_memory_utils.h"
#include "esp_system.h"
#include "esp32-hal-psram.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#include <unordered_map>

namespace {
using Clock = std::chrono::steady_clock;
const Clock::time_point started = Clock::now();
std::mutex allocationMutex;
std::unordered_map<void*, std::pair<size_t, uint32_t>> allocations;
std::mutex semaphoreRegistryMutex;
HostSemaphoreState* activeSemaphores[128] = {};
size_t activeSemaphoreCount = 0;
std::atomic<uint32_t> randomValue{1000};
std::atomic<bool> failNextAllocation{false};
std::atomic<bool> useFakeMillis{false};
std::atomic<uint32_t> fakeMillis{0};
thread_local HostTaskControl* currentTask = nullptr;
}

struct HostTaskControl {
    std::mutex mutex;
    std::condition_variable changed;
    std::thread thread;
    bool suspended = false;
    bool terminate = false;
};

struct HostSemaphoreState {
    std::timed_mutex owner;
    std::mutex state;
    std::condition_variable changed;
    unsigned count = 0;
    unsigned maximum = 1;
    bool isMutex = false;
    bool valid = true;
    bool dynamicallyAllocated = false;
};
static_assert(sizeof(HostSemaphoreState) <= sizeof(StaticSemaphore_t),
              "StaticSemaphore_t is too small for host mutex state");

uint32_t millis() {
    if (useFakeMillis.load(std::memory_order_acquire))
        return fakeMillis.load(std::memory_order_relaxed);
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count());
}
int xPortGetCoreID() { return 0; }
void delay(uint32_t milliseconds) { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }
uint32_t esp_random() { return randomValue.fetch_add(1); }
bool psramFound() { return true; }

void* heap_caps_malloc(size_t bytes, uint32_t caps) {
    if (failNextAllocation.exchange(false)) return nullptr;
    void* ptr = std::malloc(bytes);
    if (ptr != nullptr) { std::lock_guard<std::mutex> lock(allocationMutex); allocations[ptr] = {bytes, caps}; }
    return ptr;
}
void* heap_caps_calloc(size_t count, size_t bytes, uint32_t caps) {
    if (failNextAllocation.exchange(false)) return nullptr;
    if (bytes != 0 && count > static_cast<size_t>(-1) / bytes) return nullptr;
    void* ptr = std::calloc(count, bytes);
    if (ptr != nullptr) { std::lock_guard<std::mutex> lock(allocationMutex); allocations[ptr] = {count * bytes, caps}; }
    return ptr;
}
void heap_caps_free(void* ptr) {
    if (ptr == nullptr) return;
    { std::lock_guard<std::mutex> lock(allocationMutex); allocations.erase(ptr); }
    std::free(ptr);
}
size_t heap_caps_get_allocated_size(void* ptr) {
    std::lock_guard<std::mutex> lock(allocationMutex);
    auto it = allocations.find(ptr);
    return it == allocations.end() ? 0 : it->second.first;
}
size_t heap_caps_get_free_size(uint32_t) { return 1024 * 1024; }
size_t heap_caps_get_minimum_free_size(uint32_t) { return 1024 * 1024; }
size_t heap_caps_get_largest_free_block(uint32_t) { return 1024 * 1024; }
bool esp_ptr_external_ram(const void* ptr) {
    std::lock_guard<std::mutex> lock(allocationMutex);
    auto it = allocations.find(const_cast<void*>(ptr));
    return it != allocations.end() && (it->second.second & MALLOC_CAP_SPIRAM) != 0;
}
bool esp_ptr_internal(const void* ptr) {
    std::lock_guard<std::mutex> lock(allocationMutex);
    auto it = allocations.find(const_cast<void*>(ptr));
    return it != allocations.end() && (it->second.second & MALLOC_CAP_INTERNAL) != 0;
}

void hostFailNextAllocation() { failNextAllocation.store(true); }
bool hostAllocationFailurePending() { return failNextAllocation.load(); }
void hostClearAllocationFailure() { failNextAllocation.store(false); }
void hostSetMillis(uint32_t value) {
    fakeMillis.store(value, std::memory_order_relaxed);
    useFakeMillis.store(true, std::memory_order_release);
}
void hostUseSteadyMillis() { useFakeMillis.store(false, std::memory_order_release); }

namespace {
void registerSemaphore(HostSemaphoreState* sem) {
    std::lock_guard<std::mutex> lock(semaphoreRegistryMutex);
    if (activeSemaphoreCount < sizeof(activeSemaphores) / sizeof(activeSemaphores[0]))
        activeSemaphores[activeSemaphoreCount++] = sem;
}
void unregisterSemaphore(HostSemaphoreState* sem) {
    std::lock_guard<std::mutex> lock(semaphoreRegistryMutex);
    for (size_t i = 0; i < activeSemaphoreCount; ++i) {
        if (activeSemaphores[i] == sem) {
            activeSemaphores[i] = activeSemaphores[--activeSemaphoreCount];
            activeSemaphores[activeSemaphoreCount] = nullptr;
            return;
        }
    }
}
}
size_t hostActiveSemaphoreCount() {
    std::lock_guard<std::mutex> lock(semaphoreRegistryMutex);
    return activeSemaphoreCount;
}
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* storage) {
    if (storage == nullptr) return nullptr;
    HostSemaphoreState* sem = new (storage->storage) HostSemaphoreState{};
    sem->isMutex = true; sem->count = 1; sem->maximum = 1; sem->dynamicallyAllocated = false;
    registerSemaphore(sem);
    return sem;
}
SemaphoreHandle_t xSemaphoreCreateCountingWithCaps(UBaseType_t maximum, UBaseType_t initial, uint32_t) {
    if (maximum == 0 || initial > maximum) return nullptr;
    HostSemaphoreState* sem = new (std::nothrow) HostSemaphoreState;
    if (sem == nullptr) return nullptr;
    sem->count = initial; sem->maximum = maximum; sem->valid = true; sem->dynamicallyAllocated = true;
    registerSemaphore(sem);
    return sem;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t timeout) {
    if (sem == nullptr || !sem->valid) return pdFALSE;
    if (sem->isMutex) {
        if (timeout == portMAX_DELAY) { sem->owner.lock(); return pdTRUE; }
        if (timeout == 0) return sem->owner.try_lock() ? pdTRUE : pdFALSE;
        return sem->owner.try_lock_for(std::chrono::milliseconds(timeout)) ? pdTRUE : pdFALSE;
    }
    std::unique_lock<std::mutex> lock(sem->state);
    const auto ready = [&] { return !sem->valid || sem->count != 0; };
    if (timeout == portMAX_DELAY) sem->changed.wait(lock, ready);
    else if (timeout == 0) { if (!ready()) return pdFALSE; }
    else if (!sem->changed.wait_for(lock, std::chrono::milliseconds(timeout), ready)) return pdFALSE;
    if (!sem->valid || sem->count == 0) return pdFALSE;
    --sem->count;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem) {
    if (sem == nullptr || !sem->valid) return pdFALSE;
    if (sem->isMutex) { sem->owner.unlock(); return pdTRUE; }
    { std::lock_guard<std::mutex> lock(sem->state); if (sem->count >= sem->maximum) return pdFALSE; ++sem->count; }
    sem->changed.notify_one();
    return pdTRUE;
}
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t* woken) {
    if (woken != nullptr) *woken = pdFALSE;
    return xSemaphoreGive(sem);
}
void vSemaphoreDelete(SemaphoreHandle_t sem) {
    if (sem == nullptr) return;
    unregisterSemaphore(sem);
    if (sem->dynamicallyAllocated) delete sem;
    else sem->~HostSemaphoreState();
}
void vSemaphoreDeleteWithCaps(SemaphoreHandle_t sem) { vSemaphoreDelete(sem); }

TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t entry, const char*, uint32_t, void* argument,
                                           UBaseType_t, StackType_t*, StaticTask_t* storage, BaseType_t) {
    if (entry == nullptr || storage == nullptr) return nullptr;
    HostTaskControl* task = new (storage->storage) HostTaskControl{};
    task->thread = std::thread([task, entry, argument] { currentTask = task; entry(argument); currentTask = nullptr; });
    return task;
}
TaskHandle_t xTaskGetCurrentTaskHandle() { return currentTask; }
void vTaskSuspend(TaskHandle_t task) {
    if (task == nullptr) task = currentTask;
    if (task == nullptr) return;
    std::unique_lock<std::mutex> lock(task->mutex);
    task->suspended = true;
    task->changed.notify_all();
    task->changed.wait(lock, [&] { return task->terminate; });
}
eTaskState eTaskGetState(TaskHandle_t task) {
    if (task == nullptr) return eDeleted;
    std::lock_guard<std::mutex> lock(task->mutex);
    return task->suspended ? eSuspended : eRunning;
}
void vTaskDelete(TaskHandle_t task) {
    if (task == nullptr) return;
    { std::lock_guard<std::mutex> lock(task->mutex); task->terminate = true; }
    task->changed.notify_all();
    if (task->thread.joinable()) task->thread.join();
    task->~HostTaskControl();
}
void vTaskDelay(TickType_t ticks) { delay(ticks == 0 ? 1 : ticks); }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 1024; }

size_t httpd_req_get_hdr_value_len(httpd_req_t* req, const char* name) {
    if (req != nullptr) ++req->headerReads;
    if (req == nullptr || name == nullptr) return 0;
    if (std::strcmp(name, "Last-Event-ID") == 0) return req->lastEventId.size();
    if (std::strcmp(name, "Content-Type") == 0) return req->contentType.size();
    const auto value = req->requestHeaders.find(name);
    return value == req->requestHeaders.end() ? 0 : value->second.size();
}
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t* req, const char* name, char* output, size_t bytes) {
    if (req != nullptr) ++req->headerReads;
    if (req == nullptr || name == nullptr || output == nullptr) return ESP_ERR_NOT_FOUND;
    const std::string* value = nullptr;
    if (std::strcmp(name, "Last-Event-ID") == 0) value = &req->lastEventId;
    else if (std::strcmp(name, "Content-Type") == 0) value = &req->contentType;
    else {
        const auto found = req->requestHeaders.find(name);
        if (found != req->requestHeaders.end()) value = &found->second;
    }
    if (value == nullptr || value->empty()) return ESP_ERR_NOT_FOUND;
    if (value->size() + 1 > bytes) return ESP_ERR_HTTPD_RESULT_TRUNC;
    std::memcpy(output, value->c_str(), value->size() + 1);
    return ESP_OK;
}
size_t httpd_req_get_url_query_len(httpd_req_t* req) {
    if (req == nullptr) return 0;
    ++req->queryReads;
    return req->query.size();
}
esp_err_t httpd_req_get_url_query_str(httpd_req_t* req, char* output, size_t bytes) {
    if (req == nullptr || output == nullptr) return ESP_FAIL;
    ++req->queryReads;
    if (req->query.size() + 1 > bytes) return ESP_ERR_HTTPD_RESULT_TRUNC;
    std::memcpy(output, req->query.c_str(), req->query.size() + 1);
    return ESP_OK;
}
esp_err_t httpd_query_key_value(const char* query, const char* key, char* output, size_t bytes) {
    if (query == nullptr || key == nullptr || output == nullptr || bytes == 0) return ESP_FAIL;
    const std::string all(query), needle = std::string(key) + "=";
    const size_t start = all.find(needle);
    if (start == std::string::npos) return ESP_ERR_NOT_FOUND;
    const size_t valueStart = start + needle.size();
    const size_t end = all.find('&', valueStart);
    const size_t length = (end == std::string::npos ? all.size() : end) - valueStart;
    if (length + 1 > bytes) return ESP_ERR_HTTPD_RESULT_TRUNC;
    std::memcpy(output, all.data() + valueStart, length);
    output[length] = '\0';
    return ESP_OK;
}
esp_err_t httpd_resp_set_status(httpd_req_t* req, const char* status) {
    if (req == nullptr || status == nullptr) return ESP_FAIL;
    ++req->responseCalls; req->responseStatus = status; return ESP_OK;
}
esp_err_t httpd_resp_set_type(httpd_req_t* req, const char* contentType) {
    if (req == nullptr || contentType == nullptr) return ESP_FAIL;
    ++req->responseCalls; req->responseType = contentType; return ESP_OK;
}
esp_err_t httpd_resp_set_hdr(httpd_req_t* req, const char* name, const char* value) {
    if (req == nullptr || name == nullptr || value == nullptr) return ESP_FAIL;
    ++req->responseCalls; req->responseHeaders[name] = value; return ESP_OK;
}
esp_err_t httpd_resp_send(httpd_req_t* req, const char* data, ssize_t bytes) {
    if (req == nullptr) return ESP_FAIL;
    ++req->responseCalls;
    if (data != nullptr && bytes > 0) { std::lock_guard<std::mutex> lock(req->mutex); req->responseBody.append(data, static_cast<size_t>(bytes)); }
    return ESP_OK;
}
esp_err_t httpd_resp_send_chunk(httpd_req_t* req, const char* data, ssize_t bytes) {
    if (req == nullptr) return ESP_FAIL;
    ++req->responseCalls;
    if (data == nullptr || bytes == 0)
        return req->failResponseChunks ? req->responseChunkError : req->terminalChunkError;
    if (req->failResponseChunks) return req->responseChunkError;
    {
        std::unique_lock<std::mutex> lock(req->mutex);
        const std::string chunk(data, static_cast<size_t>(bytes));
        if (chunk.find("id: ") != std::string::npos) {
            ++req->eventChunks;
            if (req->holdNextEventSend) {
                req->eventSendEntered = true; req->changed.notify_all();
                req->changed.wait(lock, [&] { return req->releaseHeldSend; });
                req->holdNextEventSend = false; req->releaseHeldSend = false;
            }
            if (req->failEventSends) return req->eventSendError;
        }
        req->responseBody.append(chunk); req->changed.notify_all();
    }
    if (req->afterResponseChunk != nullptr)
        req->afterResponseChunk(req, req->afterResponseChunkContext);
    return ESP_OK;
}
esp_err_t httpd_req_async_handler_complete(httpd_req_t* req) {
    if (req == nullptr) return ESP_FAIL;
    ++req->asyncCompletions; req->changed.notify_all();
    return req->asyncCompleteError;
}
int httpd_req_to_sockfd(httpd_req_t* req) { return req == nullptr ? -1 : req->socket; }
