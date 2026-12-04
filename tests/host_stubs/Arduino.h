#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
uint32_t millis();
void delay(uint32_t milliseconds);
struct HostSerialStub {
    template <typename... Args>
    int printf(const char*, Args...) { return 0; }
};
inline HostSerialStub Serial;
