#pragma once
// Minimal stub of esphome/components/uart/uart.h for host-side unit tests.

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace uart {

class UARTComponent {
 public:
  virtual ~UARTComponent() = default;
  virtual void write_array(const uint8_t *data, size_t length) = 0;
  virtual size_t available() = 0;
  virtual bool read_byte(uint8_t *byte) = 0;
  void flush() {}
};

}  // namespace uart
}  // namespace esphome
