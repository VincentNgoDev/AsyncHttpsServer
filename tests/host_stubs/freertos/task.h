#pragma once
#include "FreeRTOS.h"
#include <cstddef>
struct HostTaskControl;
struct StaticTask_t { alignas(std::max_align_t) unsigned char storage[512]; };
using TaskHandle_t = HostTaskControl*;
using TaskFunction_t = void (*)(void*);
enum eTaskState { eRunning, eReady, eBlocked, eSuspended, eDeleted };
TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t entry, const char* name, uint32_t stackDepth,
                                           void* argument, UBaseType_t priority, StackType_t* stack,
                                           StaticTask_t* storage, BaseType_t core);
TaskHandle_t xTaskGetCurrentTaskHandle();
void vTaskSuspend(TaskHandle_t task);
eTaskState eTaskGetState(TaskHandle_t task);
void vTaskDelete(TaskHandle_t task);
void vTaskDelay(TickType_t ticks);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task);
