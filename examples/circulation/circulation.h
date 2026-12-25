#pragma once

// Decision logic for low-speed circulation between heating cycles. It has no ESPHome dependencies
// so tests/native/test_circulation.cpp can run it on the host; circulation.yaml does the wiring.

#include <cmath>
#include <cstdint>

namespace circulation {

enum class Mode : uint8_t { OFF, HEAT, FAN_ONLY, OTHER };

/// Outdoor power (W) below which the compressor counts as stopped. The unit idles near 39 W.
constexpr float COMPRESSOR_IDLE_MAX_W = 100.0f;
/// Heat strip power (W) below which the strips count as off.
constexpr float HEAT_STRIP_IDLE_MAX_W = 10.0f;
/// Setpoint range accepted by the unit (°C).
constexpr float TARGET_MIN_C = 17.0f;
constexpr float TARGET_MAX_C = 30.0f;
/// A unit reply older than this means communication is lost.
constexpr uint32_t REPLY_MAX_AGE_MS = 30000;
/// Time between attempts at a mode change the unit has not confirmed.
constexpr uint32_t RETRY_INTERVAL_MS = 15000;
/// Slower retry once a restore has been flagged as failing. Retries never stop.
constexpr uint32_t FAULT_RETRY_INTERVAL_MS = 60000;
/// Unconfirmed attempts before giving up on circulation or flagging a restore as failing.
constexpr uint8_t MAX_ATTEMPTS = 4;
/// How long an unexpected mode must last to count as someone using another controller. The unit
/// can report OFF briefly while it accepts a command, so this is longer after our own command.
constexpr uint32_t EXTERNAL_CHANGE_MS = 10000;
constexpr uint32_t EXTERNAL_CHANGE_AFTER_COMMAND_MS = 30000;

inline bool valid_target(float target) { return target >= TARGET_MIN_C && target <= TARGET_MAX_C; }

/// Survives a restart. `owned` is true only while the controller is responsible for Fan Only.
struct Saved {
  bool owned{false};
  bool fan_override{false};  ///< The user chose a heating fan speed other than Auto
  uint8_t target{0};         ///< Heating setpoint in whole °C, as the unit receives it
};

struct Inputs {
  uint32_t now{0};
  bool enabled{false};
  bool modes_supported{true};  ///< Heat and Fan Only are both in supported_modes
  bool home{false};            ///< False when away or unknown
  float control{NAN};          ///< Home Assistant control temperature; NaN when missing
  float power{NAN};            ///< Outdoor unit power; negative or NaN when unknown
  float strips{NAN};           ///< Heat strip power; negative or NaN when unknown
  uint32_t idle_delay{600000};
  // Requested through the climate entity
  Mode climate_mode{Mode::OFF};
  bool fan_auto{true};
  float climate_target{NAN};
  // Reported by the unit
  bool reported{false};  ///< At least one valid reply since boot
  uint32_t reported_at{0};
  Mode reported_mode{Mode::OFF};
  bool defrost{false};
  bool fault{false};
};

enum class Command : uint8_t {
  NONE,
  CIRCULATE,  ///< Send Fan Only + Low at target()
  HEAT,       ///< Send Heat with restore_fan() at target()
  RELEASED,   ///< Someone else changed the unit: send nothing, forget our Low fan speed
};

struct UserCall {
  bool has_mode{false};
  Mode mode{Mode::OFF};
  bool has_fan{false};
  uint8_t fan{0};
  bool has_target{false};
  float target{NAN};
};

/// Changes to make to a user's command before it is sent.
struct Adjust {
  bool heat{false};
  bool fan_auto{false};
  bool target{false};  ///< Add target()
};

class Controller {
 public:
  /// Must write to flash before returning, and return false if that failed.
  using Persist = bool (*)(const Saved &);

  /// `fan_auto` is the caller's value for the Auto fan speed.
  void begin(const Saved &saved, uint8_t fan_auto, uint32_t now, Persist persist) {
    this->saved_ = saved;
    this->auto_ = this->restore_fan_ = fan_auto;
    this->persist_ = persist;
    this->ready_since_ = this->command_at_ = now;
    if (saved.owned) {
      this->state_ = State::RESTORING;
      this->reason_ = this->last_change_ = "restarted during circulation";
    }
  }

  bool active() const { return this->state_ == State::CIRCULATING; }
  bool owned() const { return this->saved_.owned; }
  bool restore_fault() const { return this->fault_; }
  bool eligible() const { return this->eligible_; }
  bool fan_override() const { return this->saved_.fan_override; }
  float target() const { return this->saved_.target; }
  uint8_t restore_fan() const { return this->restore_fan_; }
  /// What the controller is doing or waiting for now.
  const char *reason() const { return this->reason_; }
  /// Why circulation last started or stopped.
  const char *last_change() const { return this->last_change_; }

  /// Call about once a second.
  Command step(const Inputs &in) {
    if (!this->saved_.owned && in.reported && in.reported_mode == Mode::HEAT && valid_target(in.climate_target))
      this->saved_.target = static_cast<uint8_t>(in.climate_target);
    switch (this->state_) {
      case State::CIRCULATING:
        return this->step_circulating_(in);
      case State::RESTORING:
        return this->step_restoring_(in);
      default:
        return this->step_idle_(in);
    }
  }

  /// Call for every command from Home Assistant or the dashboard, before it is sent.
  Adjust on_user_call(const UserCall &call, bool enabled, Mode climate_mode, uint32_t now) {
    Adjust adjust;
    if (call.has_target && valid_target(call.target))
      this->saved_.target = static_cast<uint8_t>(call.target);
    if (call.has_mode || call.has_fan)
      this->ready_since_ = now;
    const Mode mode = call.has_mode ? call.mode : (this->saved_.owned ? Mode::HEAT : climate_mode);
    if (call.has_fan && mode == Mode::HEAT)
      this->saved_.fan_override = call.fan != this->auto_;

    if (!this->saved_.owned) {
      // Leaving Fan Only or Off for Heat starts from Auto unless the user chose a speed.
      adjust.fan_auto = enabled && call.has_mode && mode == Mode::HEAT && !call.has_fan && !this->saved_.fan_override;
      this->save_();
      return adjust;
    }

    // The unit may not report the heating setpoint in Fan Only, so always send ours.
    adjust.target = !call.has_target || !valid_target(call.target);
    if (mode != Mode::HEAT) {
      // Off, Cool, Dry, Auto or an explicit Fan Only: the user has taken over.
      adjust.fan_auto = !call.has_fan && mode != Mode::FAN_ONLY;
      this->last_change_ = "mode changed by the user";
      this->release_(now);
      return adjust;
    }
    if (call.has_mode || call.has_fan) {
      // Heat, or a fan speed for heating. The user's command is the first restore attempt, and the
      // controller stays responsible until the unit confirms Heat.
      if (call.has_fan || !this->saved_.fan_override)
        this->restore_fan_ = call.has_fan ? call.fan : this->auto_;
      this->start_restore_(call.has_mode ? "heat selected" : "fan speed changed", now);
      this->attempts_ = 1;
    }
    if (this->state_ == State::RESTORING) {
      adjust.heat = !call.has_mode;
      adjust.fan_auto = !call.has_fan && this->restore_fan_ == this->auto_;
    }
    this->save_();
    return adjust;
  }

  /// "Resume" button: return to Heat + Auto from any manual setting.
  Command resume(uint32_t now) {
    this->saved_.fan_override = false;
    this->saved_.owned = true;
    this->restore_fan_ = this->auto_;
    this->ready_since_ = now;
    this->start_restore_("resumed", now);
    // The unit may be off or cooling here, which is what the user is asking to change.
    this->resuming_ = true;
    this->save_();
    return this->send_(Command::HEAT, now);
  }

 protected:
  enum class State : uint8_t { IDLE, CIRCULATING, RESTORING };

  static bool fresh_(const Inputs &in) { return in.reported && in.now - in.reported_at < REPLY_MAX_AGE_MS; }
  /// The unit reported `mode` after our last command.
  bool confirmed_(const Inputs &in, Mode mode) const {
    return in.reported && in.reported_mode == mode && static_cast<int32_t>(in.reported_at - this->command_at_) > 0;
  }

  const char *blocked_(const Inputs &in) const {
    if (!in.modes_supported)
      return "heat and fan only must both be supported modes";
    if (in.climate_mode != Mode::HEAT)
      return "not in heat mode";
    if (this->saved_.fan_override || !in.fan_auto)
      return "heating fan speed set manually";
    if (!fresh_(in))
      return "no reply from the unit";
    if (in.reported_mode != Mode::HEAT)
      return "unit has not confirmed heat";
    if (in.fault)
      return "unit reports a fault";
    if (in.defrost)
      return "defrosting";
    if (std::isnan(in.control))
      return "no temperature from home assistant";
    if (!valid_target(in.climate_target))
      return "no heating setpoint";
    if (!in.home)
      return "away or presence unknown";
    if (in.control <= this->saved_.target)
      return "heating needed";
    if (!(in.power >= 0) || !(in.strips >= 0))
      return "power reading missing";
    if (in.power >= COMPRESSOR_IDLE_MAX_W)
      return "compressor running";
    if (in.strips >= HEAT_STRIP_IDLE_MAX_W)
      return "heat strips on";
    return nullptr;
  }

  const char *stop_reason_(const Inputs &in) const {
    if (!in.enabled)
      return "circulation disabled";
    if (!fresh_(in))
      return "no reply from the unit";
    if (in.fault)
      return "unit reports a fault";
    if (std::isnan(in.control))
      return "no temperature from home assistant";
    if (!in.home)
      return "away or presence unknown";
    if (in.control <= this->saved_.target)
      return "heating needed";
    return nullptr;
  }

  Command step_idle_(const Inputs &in) {
    const char *blocked = this->blocked_(in);
    if (blocked != nullptr) {
      this->ready_since_ = in.now;
      this->eligible_ = false;
      this->reason_ = blocked;
      return Command::NONE;
    }
    if (in.now - this->ready_since_ < in.idle_delay) {
      this->eligible_ = false;
      this->reason_ = "waiting for idle time";
      return Command::NONE;
    }
    this->eligible_ = true;
    if (!in.enabled) {
      this->reason_ = "ready, but circulation is disabled";
      return Command::NONE;
    }
    // Record ownership first, so a restart at any later point restores heating.
    this->saved_.owned = true;
    if (!this->save_()) {
      this->saved_.owned = false;
      this->ready_since_ = in.now;
      this->reason_ = "could not save recovery state";
      return Command::NONE;
    }
    this->state_ = State::CIRCULATING;
    this->reached_ = this->mismatch_ = this->eligible_ = false;
    this->attempts_ = 0;
    this->restore_fan_ = this->auto_;
    this->reason_ = this->last_change_ = "heating satisfied";
    return this->send_(Command::CIRCULATE, in.now);
  }

  Command step_circulating_(const Inputs &in) {
    if (this->confirmed_(in, Mode::FAN_ONLY))
      this->reached_ = true;

    // Another controller may have changed the unit. Settle that before sending anything.
    const bool changed = fresh_(in) && in.reported_mode != Mode::FAN_ONLY &&
                         (this->reached_ || in.reported_mode != Mode::HEAT);
    if (changed) {
      if (this->external_change_(in, this->reached_ ? EXTERNAL_CHANGE_MS : EXTERNAL_CHANGE_AFTER_COMMAND_MS))
        return Command::RELEASED;
      return Command::NONE;
    }
    this->mismatch_ = false;

    const char *stop = this->stop_reason_(in);
    if (stop == nullptr && !this->reached_ && in.now - this->command_at_ >= RETRY_INTERVAL_MS) {
      if (this->attempts_ < MAX_ATTEMPTS)
        return this->send_(Command::CIRCULATE, in.now);
      stop = "unit did not confirm fan only";
    }
    if (stop == nullptr)
      return Command::NONE;
    this->start_restore_(stop, in.now);
    return this->send_(Command::HEAT, in.now);
  }

  Command step_restoring_(const Inputs &in) {
    if (this->confirmed_(in, Mode::HEAT)) {
      this->release_(in.now);
      return Command::NONE;
    }
    if (!in.reported) {
      // After a restart, wait to learn what the unit is doing before changing it.
      if (in.now - this->command_at_ >= FAULT_RETRY_INTERVAL_MS)
        this->fault_ = true;
      return Command::NONE;
    }
    if (fresh_(in) && in.reported_mode != Mode::FAN_ONLY && in.reported_mode != Mode::HEAT && !this->resuming_) {
      if (this->external_change_(in, EXTERNAL_CHANGE_AFTER_COMMAND_MS))
        return Command::RELEASED;
      return Command::NONE;
    }
    this->mismatch_ = false;
    if (this->attempts_ > 0 &&
        in.now - this->command_at_ < (this->fault_ ? FAULT_RETRY_INTERVAL_MS : RETRY_INTERVAL_MS))
      return Command::NONE;
    if (this->attempts_ >= MAX_ATTEMPTS)
      this->fault_ = true;
    return this->send_(Command::HEAT, in.now);
  }

  bool external_change_(const Inputs &in, uint32_t hold) {
    if (!this->mismatch_) {
      this->mismatch_ = true;
      this->mismatch_since_ = in.now;
    }
    if (in.now - this->mismatch_since_ < hold)
      return false;
    this->last_change_ = "unit changed by another controller";
    this->release_(in.now);
    return true;
  }

  void start_restore_(const char *reason, uint32_t now) {
    this->state_ = State::RESTORING;
    this->mismatch_ = this->fault_ = this->eligible_ = this->resuming_ = false;
    this->attempts_ = 0;
    this->command_at_ = now;
    this->reason_ = this->last_change_ = reason;
  }

  void release_(uint32_t now) {
    this->state_ = State::IDLE;
    this->mismatch_ = this->fault_ = this->eligible_ = this->resuming_ = false;
    this->ready_since_ = now;
    this->saved_.owned = false;
    this->save_();
  }

  Command send_(Command command, uint32_t now) {
    this->command_at_ = now;
    if (this->attempts_ < MAX_ATTEMPTS)
      this->attempts_++;
    return command;
  }

  bool save_() {
    if (this->saved_.owned == this->stored_.owned && this->saved_.fan_override == this->stored_.fan_override &&
        (!this->saved_.owned || this->saved_.target == this->stored_.target) && this->has_stored_)
      return true;
    if (this->persist_ == nullptr || !this->persist_(this->saved_))
      return false;
    this->stored_ = this->saved_;
    this->has_stored_ = true;
    return true;
  }

  State state_{State::IDLE};
  Saved saved_{};
  Saved stored_{};
  bool has_stored_{false};
  Persist persist_{nullptr};
  uint8_t auto_{0};
  uint8_t restore_fan_{0};
  uint8_t attempts_{0};
  bool reached_{false};
  bool eligible_{false};
  bool fault_{false};
  bool resuming_{false};
  bool mismatch_{false};
  uint32_t mismatch_since_{0};
  uint32_t ready_since_{0};
  uint32_t command_at_{0};
  const char *reason_{"starting"};
  const char *last_change_{"none since restart"};
};

/// Defined here because ESPHome declares globals: before it includes this file.
inline Controller controller;

}  // namespace circulation
