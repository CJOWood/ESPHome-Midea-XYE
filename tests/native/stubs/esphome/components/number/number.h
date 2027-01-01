#pragma once
// Minimal stub of esphome/components/number/number.h for host-side unit tests.

#include <cmath>

namespace esphome {
namespace number {

class Number {
 public:
  virtual ~Number() = default;
  void publish_state(float value) {
    this->state = value;
    this->has_state_ = true;
  }
  bool has_state() const { return this->has_state_; }

  float state{NAN};

 protected:
  virtual void control(float value) = 0;
  bool has_state_{false};
};

}  // namespace number
}  // namespace esphome
