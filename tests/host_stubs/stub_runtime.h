#pragma once
#include <stdint.h>
#include <stdbool.h>
void hostFailNextAllocation();
bool hostAllocationFailurePending();
void hostClearAllocationFailure();
void hostSetMillis(uint32_t value);
void hostUseSteadyMillis();
void hostSetSocketAddress(int fd, bool peer, const char* address);
void hostInvalidateSocket(int fd);
