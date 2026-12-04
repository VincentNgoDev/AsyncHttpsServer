#pragma once
#include <stdint.h>
#include <mutex>
using BaseType_t = int;
using UBaseType_t = unsigned int;
using TickType_t = uint32_t;
using StackType_t = uint8_t;
static const BaseType_t pdTRUE = 1;
static const BaseType_t pdFALSE = 0;
static const TickType_t portMAX_DELAY = UINT32_MAX;
static const BaseType_t tskNO_AFFINITY = -1;
int xPortGetCoreID();
#define portMUX_TYPE std::mutex
#define portMUX_INITIALIZER_UNLOCKED {}
#define portENTER_CRITICAL(mux) (mux)->lock()
#define portEXIT_CRITICAL(mux) (mux)->unlock()
#define pdMS_TO_TICKS(ms) static_cast<TickType_t>(ms)
