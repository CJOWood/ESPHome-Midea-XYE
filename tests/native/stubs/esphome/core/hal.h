#pragma once
// Minimal stub of esphome/core/hal.h for host-side unit tests. Tests advance the clock.

#include <cstdint>

namespace esphome {

inline uint32_t stub_millis = 0;
inline uint32_t millis() { return stub_millis; }

}  // namespace esphome
