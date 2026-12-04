// Host-test shim for esp_random (PC unit tests only): deterministic.
#pragma once
#include <stdint.h>
static inline uint32_t esp_random(void) { return 0xC0FFEE42u; }
