#pragma once
#include <stdint.h>
void hostFailNextAllocation();
bool hostAllocationFailurePending();
void hostClearAllocationFailure();
void hostSetMillis(uint32_t value);
void hostUseSteadyMillis();
