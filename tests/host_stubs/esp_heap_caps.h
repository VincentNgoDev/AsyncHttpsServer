#pragma once
#include <stddef.h>
#include <stdint.h>
static const uint32_t MALLOC_CAP_INTERNAL = 1u << 0;
static const uint32_t MALLOC_CAP_8BIT = 1u << 1;
static const uint32_t MALLOC_CAP_SPIRAM = 1u << 2;
static const uint32_t MALLOC_CAP_DMA = 1u << 3;
void* heap_caps_malloc(size_t bytes, uint32_t capabilities);
void* heap_caps_calloc(size_t count, size_t bytes, uint32_t capabilities);
void heap_caps_free(void* ptr);
size_t heap_caps_get_allocated_size(void* ptr);
size_t heap_caps_get_free_size(uint32_t capabilities);
size_t heap_caps_get_minimum_free_size(uint32_t capabilities);
size_t heap_caps_get_largest_free_block(uint32_t capabilities);
