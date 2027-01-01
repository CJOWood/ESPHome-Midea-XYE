#pragma once
// Minimal stub of esphome/core/component.h for host-side unit tests. Timeouts run from
// stub_run_timeouts(), which the test calls as it advances the clock.

#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "hal.h"

namespace esphome {

namespace setup_priority {
constexpr float BEFORE_CONNECTION = 250.0f;
}

class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }

  void stub_run_timeouts() {
    for (auto it = this->timeouts_.begin(); it != this->timeouts_.end();) {
      if (static_cast<int32_t>(millis() - it->second.at) < 0) {
        ++it;
        continue;
      }
      auto callback = it->second.callback;
      this->timeouts_.erase(it);
      callback();
      it = this->timeouts_.begin();
    }
  }

 protected:
  void set_timeout(const std::string &name, uint32_t delay, std::function<void()> callback) {
    this->timeouts_[name] = {millis() + delay, callback};
  }

 private:
  struct Timeout {
    uint32_t at;
    std::function<void()> callback;
  };
  std::map<std::string, Timeout> timeouts_;
};

class PollingComponent : public Component {
 public:
  explicit PollingComponent(uint32_t interval) : interval_(interval) {}
  virtual void update() = 0;
  void set_update_interval(uint32_t interval) { this->interval_ = interval; }
  uint32_t get_update_interval() const { return this->interval_; }

 private:
  uint32_t interval_;
};

}  // namespace esphome
