#pragma once
// Minimal stub of esphome/components/sensor/sensor.h for host-side unit tests.

#include <cmath>
#include <functional>
#include <vector>

namespace esphome {
namespace sensor {

class Sensor {
 public:
  void publish_state(float value) {
    this->state = value;
    this->has_state_ = true;
    for (auto &callback : this->callbacks_)
      callback(value);
  }
  bool has_state() const { return this->has_state_; }
  float get_raw_state() const { return this->state; }
  void add_on_state_callback(std::function<void(float)> callback) { this->callbacks_.push_back(callback); }

  float state{NAN};

 protected:
  bool has_state_{false};
  std::vector<std::function<void(float)>> callbacks_;
};

}  // namespace sensor
}  // namespace esphome
