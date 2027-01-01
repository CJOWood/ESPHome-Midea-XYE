#pragma once
// Minimal stub of esphome/components/climate/climate.h for host-side unit tests.
// Only what the component uses is defined. Enumerator values mirror upstream ESPHome;
// exact values are not load-bearing for the tests because the component and the tests
// are compiled against this same header.

#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

namespace esphome {
namespace climate {

enum ClimateMode : uint8_t {
  CLIMATE_MODE_OFF = 0,
  CLIMATE_MODE_HEAT_COOL = 1,
  CLIMATE_MODE_COOL = 2,
  CLIMATE_MODE_HEAT = 3,
  CLIMATE_MODE_FAN_ONLY = 4,
  CLIMATE_MODE_DRY = 5,
  CLIMATE_MODE_AUTO = 6,
};

enum ClimateAction : uint8_t {
  CLIMATE_ACTION_OFF = 0,
  CLIMATE_ACTION_IDLE = 1,
  CLIMATE_ACTION_COOLING = 2,
  CLIMATE_ACTION_HEATING = 3,
  CLIMATE_ACTION_DRYING = 5,
  CLIMATE_ACTION_FAN = 6,
};

enum ClimateFanMode : uint8_t {
  CLIMATE_FAN_ON = 0,
  CLIMATE_FAN_OFF = 1,
  CLIMATE_FAN_AUTO = 2,
  CLIMATE_FAN_LOW = 3,
  CLIMATE_FAN_MEDIUM = 4,
  CLIMATE_FAN_HIGH = 5,
  CLIMATE_FAN_MIDDLE = 6,
  CLIMATE_FAN_FOCUS = 7,
  CLIMATE_FAN_DIFFUSE = 8,
  CLIMATE_FAN_QUIET = 9,
};

enum ClimatePreset : uint8_t {
  CLIMATE_PRESET_NONE = 0,
  CLIMATE_PRESET_HOME = 1,
  CLIMATE_PRESET_AWAY = 2,
  CLIMATE_PRESET_BOOST = 3,
  CLIMATE_PRESET_COMFORT = 4,
  CLIMATE_PRESET_ECO = 5,
  CLIMATE_PRESET_SLEEP = 6,
  CLIMATE_PRESET_ACTIVITY = 7,
};

enum ClimateSwingMode : uint8_t {
  CLIMATE_SWING_OFF = 0,
  CLIMATE_SWING_BOTH = 1,
  CLIMATE_SWING_VERTICAL = 2,
  CLIMATE_SWING_HORIZONTAL = 3,
};

using ClimateModeMask = std::set<ClimateMode>;
using ClimateFanModeMask = std::set<ClimateFanMode>;
using ClimateSwingModeMask = std::set<ClimateSwingMode>;
using ClimatePresetMask = std::set<ClimatePreset>;

constexpr uint32_t CLIMATE_SUPPORTS_CURRENT_TEMPERATURE = 1 << 0;
constexpr uint32_t CLIMATE_SUPPORTS_ACTION = 1 << 1;

class ClimateTraits {
 public:
  void add_feature_flags(uint32_t) {}
  void set_visual_min_temperature(float) {}
  void set_visual_max_temperature(float) {}
  void set_visual_temperature_step(float) {}
  void set_visual_current_temperature_step(float) {}
  void set_supported_modes(ClimateModeMask modes) { this->modes_ = modes; }
  void add_supported_mode(ClimateMode mode) { this->modes_.insert(mode); }
  const ClimateModeMask &get_supported_modes() const { return this->modes_; }
  void set_supported_swing_modes(ClimateSwingModeMask modes) { this->swing_modes_ = modes; }
  void add_supported_swing_mode(ClimateSwingMode mode) { this->swing_modes_.insert(mode); }
  const ClimateSwingModeMask &get_supported_swing_modes() const { return this->swing_modes_; }
  void set_supported_presets(ClimatePresetMask presets) { this->presets_ = presets; }
  void add_supported_preset(ClimatePreset preset) { this->presets_.insert(preset); }
  const ClimatePresetMask &get_supported_presets() const { return this->presets_; }
  void add_supported_fan_mode(ClimateFanMode) {}

 protected:
  ClimateModeMask modes_;
  ClimateSwingModeMask swing_modes_;
  ClimatePresetMask presets_;
};

class Climate;

class ClimateCall {
 public:
  explicit ClimateCall(Climate *parent) : parent_(parent) {}
  ClimateCall &set_mode(ClimateMode mode) { this->mode_ = mode; return *this; }
  ClimateCall &set_fan_mode(ClimateFanMode fan) { this->fan_ = fan; return *this; }
  ClimateCall &set_target_temperature(float target) { this->target_ = target; return *this; }
  const std::optional<ClimateMode> &get_mode() const { return this->mode_; }
  const std::optional<ClimateFanMode> &get_fan_mode() const { return this->fan_; }
  const std::optional<float> &get_target_temperature() const { return this->target_; }
  const std::optional<ClimateSwingMode> &get_swing_mode() const { return this->swing_; }
  const std::optional<ClimatePreset> &get_preset() const { return this->preset_; }
  void perform();

 protected:
  Climate *parent_;
  std::optional<ClimateMode> mode_;
  std::optional<ClimateFanMode> fan_;
  std::optional<float> target_;
  std::optional<ClimateSwingMode> swing_;
  std::optional<ClimatePreset> preset_;
};

class Climate {
 public:
  virtual ~Climate() = default;
  ClimateCall make_call() { return ClimateCall(this); }
  void publish_state() {}

  ClimateMode mode{CLIMATE_MODE_OFF};
  ClimateAction action{CLIMATE_ACTION_OFF};
  std::optional<ClimateFanMode> fan_mode;
  std::optional<ClimatePreset> preset;
  ClimateSwingMode swing_mode{CLIMATE_SWING_OFF};
  float current_temperature{NAN};
  float target_temperature{NAN};

 protected:
  friend ClimateCall;
  virtual void control(const ClimateCall &call) = 0;
  virtual ClimateTraits traits() = 0;
  void set_supported_custom_presets(const std::vector<const char *> &) {}
  void set_supported_custom_fan_modes(const std::vector<const char *> &) {}
  void dump_traits_(const char *) {}
};

inline void ClimateCall::perform() { this->parent_->control(*this); }

}  // namespace climate
}  // namespace esphome
