#pragma once

// Decision logic for low-speed circulation between heating cycles. It has no ESPHome dependencies
// so the native tests can run it on the host; circulation.yaml does the wiring.

#include <cmath>
#include <cstdint>

namespace circulation {

/// Same values as esphome::climate::ClimateMode, checked in circulation.yaml.
enum class Mode : uint8_t { OFF = 0, HEAT_COOL = 1, COOL = 2, HEAT = 3, FAN_ONLY = 4, DRY = 5, AUTO = 6 };

/// Outdoor power (W) below which the compressor counts as stopped. The unit idles near 39 W.
constexpr float COMPRESSOR_IDLE_MAX_W = 100.0f;
/// Heat strip power (W) below which the strips count as off.
constexpr float HEAT_STRIP_IDLE_MAX_W = 10.0f;
/// A unit reply older than this means communication is lost.
constexpr uint32_t REPLY_MAX_AGE_MS = 30000;
/// Time between attempts at a change the unit has not confirmed.
constexpr uint32_t RETRY_INTERVAL_MS = 15000;
/// Slower retry once a change has been flagged as failing. Retries never stop.
constexpr uint32_t FAULT_RETRY_INTERVAL_MS = 60000;
/// Unconfirmed attempts before giving up on circulation or flagging a change as failing.
constexpr uint8_t MAX_ATTEMPTS = 4;
/// An unexpected mode or setpoint counts as someone using another controller only after this many
/// separate replies agree, over at least the time below. The unit can report Off briefly while it
/// accepts a command, so the time is longer after one of ours.
constexpr uint8_t EXTERNAL_CHANGE_REPLIES = 5;
constexpr uint32_t EXTERNAL_CHANGE_MS = 8000;
constexpr uint32_t EXTERNAL_CHANGE_AFTER_COMMAND_MS = 30000;

/// What the controller is responsible for. Stored in flash.
enum class Phase : uint8_t {
  NONE = 0,
  CIRCULATING = 1,  ///< We put the unit in Fan Only
  PENDING = 2,      ///< The unit has not confirmed the change to `mode` yet
};

/// Survives a restart.
struct Saved {
  static constexpr uint8_t VERSION = 3;

  uint8_t version{VERSION};
  Phase phase{Phase::NONE};
  Mode mode{Mode::HEAT};     ///< Mode wanted while PENDING
  uint8_t fan{0};            ///< Fan speed wanted while PENDING
  uint8_t fan_override{0};   ///< 1 when the user chose a heating fan speed other than Auto
  uint8_t target{0};         ///< Heating setpoint in whole °C, as the unit receives it. 0: unknown
  uint8_t expected{0};       ///< While PENDING: modes an earlier command may have left, a bit per Mode
  uint8_t unverified{0};     ///< 1 when Heat was restored but not its setpoint or fan speed
  uint8_t check{0};

  /// State for a device that has never stored any.
  static Saved initial(uint8_t fan_auto) {
    Saved saved;
    saved.fan = fan_auto;
    saved.check = saved.checksum();
    return saved;
  }
  uint8_t checksum() const {
    uint8_t sum = 0x5A;
    for (uint8_t value : {this->version, static_cast<uint8_t>(this->phase), static_cast<uint8_t>(this->mode),
                          this->fan, this->fan_override, this->target, this->expected, this->unverified})
      sum = static_cast<uint8_t>(sum * 31 + value);
    return sum;
  }
  bool intact() const {
    return this->version == VERSION && this->check == this->checksum() && this->phase <= Phase::PENDING &&
           this->mode <= Mode::AUTO && this->fan_override <= 1 && this->unverified <= 1;
  }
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
  float reported_target{NAN};
  uint32_t reported_target_at{0};
  bool reported_fan_valid{false};
  uint8_t reported_fan{0};
  uint32_t reported_fan_at{0};
  bool defrost{false};
  bool fault{false};
  // Last command written to the bus
  bool sent{false};
  uint32_t sent_at{0};
};

enum class Command : uint8_t {
  NONE,
  CIRCULATE,  ///< Send Fan Only + Low at target()
  APPLY,      ///< Send mode() with fan() at target()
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
  bool mode{false};    ///< Add mode()
  bool fan{false};     ///< Add fan()
  bool target{false};  ///< Add target()
};

/// Counts how many separate replies in a row carry the same value.
struct Streak {
  int value{0};
  uint8_t count{0};
  uint32_t at{0};
  uint32_t since{0};

  void add(int reported, uint32_t reported_at) {
    if (this->count > 0 && reported_at == this->at)
      return;
    if (this->count == 0 || reported != this->value || reported_at - this->at >= REPLY_MAX_AGE_MS) {
      this->count = 0;
      this->since = reported_at;
    }
    this->value = reported;
    this->at = reported_at;
    if (this->count < UINT8_MAX)
      this->count++;
  }
  /// Reported often and long enough to be deliberate.
  bool settled(uint32_t hold) const {
    return this->count >= EXTERNAL_CHANGE_REPLIES && this->at - this->since >= hold;
  }
};

class Controller {
 public:
  /// Must write to flash before returning, and return false if that failed.
  using Persist = bool (*)(const Saved &);

  /// `saved` is null when no record could be loaded. `fan_auto` is the caller's value for the Auto
  /// fan speed. `min` and `max` limit the setpoint.
  void begin(const Saved *saved, uint8_t fan_auto, float min, float max, uint32_t now, Persist persist) {
    this->auto_ = fan_auto;
    this->min_ = min;
    this->max_ = max;
    this->persist_ = persist;
    this->started_at_ = this->ready_since_ = this->command_at_ = now;
    this->saved_ = saved != nullptr ? *saved : Saved::initial(fan_auto);
    if (saved == nullptr) {
      // Either a new installation or a lost record. What the unit is doing decides which.
      this->missing_ = true;
      return;
    }
    if (!saved->intact()) {
      // We may or may not have started a current Fan Only, so flag it and wait for the user.
      this->saved_ = Saved::initial(fan_auto);
      this->corrupt_ = true;
      return;
    }
    if (this->saved_.phase == Phase::NONE)
      return;
    this->last_change_ = "restarted before a mode change was confirmed";
    if (this->saved_.phase == Phase::CIRCULATING) {
      this->saved_.mode = Mode::HEAT;
      this->saved_.fan = fan_auto;
      this->saved_.expected = bits_(Mode::FAN_ONLY);
      this->last_change_ = "restarted during circulation";
    }
    this->saved_.phase = Phase::PENDING;
    this->state_ = State::APPLYING;
    this->reason_ = this->last_change_;
  }

  /// We want the unit to circulate. It may not have confirmed that yet.
  bool requested() const { return this->state_ == State::CIRCULATING; }
  /// The unit reports that it is circulating for us, at Low if it reports a fan speed.
  bool active() const {
    return this->requested() && this->reached_ && fresh_(this->last_) &&
           this->last_.reported_mode == Mode::FAN_ONLY &&
           (!this->last_.reported_fan_valid || this->last_.reported_fan == this->low_);
  }
  /// A return to heating or a mode chosen by the user is waiting for confirmation.
  bool pending() const { return this->state_ == State::APPLYING; }
  /// The unit's current mode is ours to change.
  bool owned() const { return this->state_ != State::IDLE; }
  /// Heat is on, but the unit did not take or report the setpoint or fan speed.
  bool settings_fault() const { return this->saved_.unverified != 0; }
  bool command_fault() const { return this->command_fault_; }
  bool communication_fault() const { return this->communication_fault_; }
  /// The recovery state in flash is missing, damaged or out of date.
  bool storage_fault() const { return this->corrupt_ || this->dirty_; }
  bool eligible() const { return this->eligible_; }
  bool fan_override() const { return this->saved_.fan_override != 0; }
  bool valid_target(float target) const { return target >= this->min_ && target <= this->max_; }
  bool has_target() const { return this->valid_target(this->saved_.target); }
  float target() const { return this->saved_.target; }
  /// Mode the user wants. Heat while circulating.
  Mode mode() const { return this->state_ == State::CIRCULATING ? Mode::HEAT : this->saved_.mode; }
  uint8_t fan() const { return this->saved_.fan; }
  /// What the controller is doing or waiting for now.
  const char *reason() const { return this->reason_; }
  /// Why circulation last started or stopped.
  const char *last_change() const { return this->last_change_; }

  /// Call about once a second.
  Command step(const Inputs &in) {
    this->last_ = in;
    this->communication_fault_ =
        in.reported ? !fresh_(in) : in.now - this->started_at_ >= FAULT_RETRY_INTERVAL_MS;
    this->track_replies_(in);
    if (this->state_ == State::IDLE && !this->settings_fault() && in.reported && in.reported_mode == Mode::HEAT &&
        this->valid_target(in.climate_target))
      this->saved_.target = static_cast<uint8_t>(in.climate_target);
    this->save_();  // Also retries an earlier failed write
    if (this->resume_pending_) {
      if (!this->has_target() && this->valid_target(in.reported_target))
        this->saved_.target = std::lround(in.reported_target);
      if (this->has_target())
        return this->start_resume_(in);
    }
    switch (this->state_) {
      case State::CIRCULATING:
        return this->step_circulating_(in);
      case State::APPLYING:
        return this->step_applying_(in);
      default:
        return this->step_idle_(in);
    }
  }

  /// Call for every command from Home Assistant or the dashboard, before it is sent.
  Adjust on_user_call(const UserCall &call, uint32_t now) {
    Adjust adjust;
    Inputs in = this->last_;
    in.now = now;
    this->resume_pending_ = false;
    const bool changing = this->saved_.phase != Phase::NONE;
    const uint8_t old_target = this->saved_.target;
    const uint8_t old_fan = this->saved_.fan;
    const bool target_given = call.has_target && this->valid_target(call.target);
    if (target_given) {
      this->saved_.target = static_cast<uint8_t>(call.target);
      this->target_confirmed_ = false;
    } else if (!this->owned() && !this->settings_fault() && this->valid_target(in.climate_target)) {
      this->saved_.target = static_cast<uint8_t>(in.climate_target);
    }
    if (call.has_mode || call.has_fan)
      this->ready_since_ = in.now;
    if (call.has_mode)
      this->corrupt_ = this->missing_ = false;

    const Mode wanted = call.has_mode ? call.mode : (this->owned() ? this->mode() : in.climate_mode);
    if (call.has_fan && wanted == Mode::HEAT) {
      this->saved_.fan = call.fan;
      this->saved_.fan_override = call.fan != this->auto_;
    }

    // Every mode change is followed up, unless the package is turned off.
    const bool follow = this->owned() || (call.has_mode && (in.enabled || this->settings_fault()));
    if (!follow) {
      this->expect_settings_(old_target, old_fan);
      this->command_at_ = in.now;
      this->attempts_ = 1;
      this->save_();
      return adjust;
    }

    // The entity may show no usable setpoint in Fan Only or just after a restart.
    adjust.target = !target_given && this->has_target() && (changing || !this->valid_target(in.climate_target));
    if (call.has_mode || call.has_fan) {
      // The user's command is the first attempt. Keep their choice until the unit confirms it.
      if (call.has_fan)
        this->saved_.fan = call.fan;
      else if (wanted != Mode::HEAT || !this->fan_override())
        this->saved_.fan = wanted == Mode::FAN_ONLY ? this->low_ : this->auto_;
      this->start_applying_(wanted, call.has_mode ? "mode selected by the user" : "fan speed changed by the user", in);
      this->attempts_ = 1;
    }
    if (this->state_ == State::APPLYING) {
      adjust.mode = !call.has_mode;
      adjust.fan = !call.has_fan;
      this->command_at_ = in.now;
      if (this->attempts_ == 0)
        this->attempts_ = 1;
    }
    this->expect_settings_(old_target, old_fan);
    this->save_();
    return adjust;
  }

  /// "Resume" button: return to Heat + Auto from any manual setting, once a setpoint is known.
  void resume() {
    this->corrupt_ = this->missing_ = false;
    this->resume_pending_ = true;
    this->reason_ = "waiting for a heating setpoint";
  }

  /// The caller's value for the Low fan speed.
  void set_low_fan(uint8_t fan) { this->low_ = fan; }
  /// Whether Heat is only fully restored once the unit reports the right setpoint and fan speed.
  /// Turn it off for units that never report them.
  void set_require_readback(bool require) { this->require_readback_ = require; }

 protected:
  enum class State : uint8_t { IDLE, CIRCULATING, APPLYING };
  enum class Settings : uint8_t { OK, WRONG, UNKNOWN, CHANGING };

  static bool fresh_(const Inputs &in) { return in.reported && in.now - in.reported_at < REPLY_MAX_AGE_MS; }
  static bool newer_(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) > 0; }
  /// Our last command has left the queue.
  bool transmitted_(const Inputs &in) const { return in.sent && !newer_(this->command_at_, in.sent_at); }
  /// A value received at `at` reflects our last command. After a restart nothing has been sent yet.
  bool answers_(const Inputs &in, uint32_t at) const {
    return this->attempts_ == 0 || (this->transmitted_(in) && newer_(at, in.sent_at));
  }

  static uint8_t bits_(Mode mode) {
    uint8_t bits = 1 << static_cast<uint8_t>(mode);
    if (mode == Mode::HEAT_COOL || mode == Mode::AUTO)
      bits |= bits_(Mode::HEAT) | bits_(Mode::COOL);
    return bits;
  }

  static bool mode_matches_(Mode wanted, Mode reported) {
    // The unit reports Heat or Cool, not Heat/Cool.
    if (wanted == Mode::HEAT_COOL || wanted == Mode::AUTO)
      return reported != Mode::OFF && reported != Mode::FAN_ONLY && reported != Mode::DRY;
    return wanted == reported;
  }

  void track_replies_(const Inputs &in) {
    if (in.reported)
      this->mode_seen_.add(static_cast<int>(in.reported_mode), in.reported_at);
    if (this->valid_target(in.reported_target)) {
      const int target = std::lround(in.reported_target);
      this->target_seen_.add(target, in.reported_target_at);
      if (this->first_target_)
        this->expected_targets_ |= bit_(target);
      this->first_target_ = false;
    }
    if (in.reported_fan_valid) {
      this->fan_seen_.add(in.reported_fan, in.reported_fan_at);
      if (this->first_fan_)
        this->expected_fans_ |= bit_(in.reported_fan);
      this->first_fan_ = false;
    }
    // Without a record, a unit in Fan Only may have been left there by us.
    if (this->missing_ && this->mode_seen_.count >= EXTERNAL_CHANGE_REPLIES) {
      this->missing_ = false;
      this->corrupt_ = in.reported_mode == Mode::FAN_ONLY;
    }
  }

  static uint64_t bit_(int value) { return value >= 0 && value < 64 ? uint64_t{1} << value : 0; }
  /// The unit may still show these from before, or from an earlier command of ours.
  void expect_settings_(uint8_t target, uint8_t fan) {
    this->expected_targets_ |= bit_(target);
    this->expected_fans_ |= bit_(fan);
  }

  /// Compare the reported setpoint and fan speed with the wanted ones. A value that neither we nor
  /// the unit had before was set on another controller, and is adopted.
  Settings check_settings_(const Inputs &in) {
    const bool target_known = this->valid_target(in.reported_target) && this->answers_(in, in.reported_target_at);
    const bool fan_known = in.reported_fan_valid && this->answers_(in, in.reported_fan_at);
    const int target = target_known ? std::lround(in.reported_target) : 0;
    bool target_ok = !this->has_target() || (target_known && target == this->saved_.target);
    bool fan_ok = fan_known && in.reported_fan == this->saved_.fan;
    if (target_known && !target_ok && (this->expected_targets_ & bit_(target)) == 0) {
      if (!this->target_seen_.settled(EXTERNAL_CHANGE_MS))
        return Settings::CHANGING;
      this->saved_.target = target;
      this->last_change_ = "setpoint changed by another controller";
      target_ok = true;
    }
    if (fan_known && !fan_ok && (this->expected_fans_ & bit_(in.reported_fan)) == 0) {
      if (!this->fan_seen_.settled(EXTERNAL_CHANGE_MS))
        return Settings::CHANGING;
      this->saved_.fan = in.reported_fan;
      this->last_change_ = "fan speed changed by another controller";
      fan_ok = true;
    }
    if (target_ok && fan_ok)
      return Settings::OK;
    return (target_known && !target_ok) || (fan_known && !fan_ok) ? Settings::WRONG : Settings::UNKNOWN;
  }

  /// Conditions that must hold for every Fan Only command, including retries.
  const char *unsafe_(const Inputs &in) const {
    if (!in.enabled)
      return "circulation disabled";
    if (!fresh_(in))
      return "no reply from the unit";
    if (in.fault)
      return "unit reports a fault";
    if (in.defrost)
      return "defrosting";
    if (std::isnan(in.control))
      return "no temperature from home assistant";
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

  /// Conditions that end circulation once the unit is in Fan Only. Power only matters before that.
  const char *stop_(const Inputs &in) const {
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

  const char *blocked_(const Inputs &in) const {
    if (this->corrupt_)
      return "recovery state was lost or damaged, select a mode";
    if (this->dirty_)
      return "could not save recovery state";
    if (this->settings_fault())
      return "heating setpoint or fan speed not verified";
    if (!in.modes_supported)
      return "heat and fan only must both be supported modes";
    if (in.climate_mode != Mode::HEAT)
      return "not in heat mode";
    if (this->fan_override() || !in.fan_auto || (in.reported_fan_valid && in.reported_fan != this->auto_))
      return "heating fan speed set manually";
    if (!fresh_(in))
      return "no reply from the unit";
    if (in.reported_mode != Mode::HEAT)
      return "unit has not confirmed heat";
    if (!this->has_target() || !this->valid_target(in.climate_target))
      return "no heating setpoint";
    Inputs enabled = in;
    enabled.enabled = true;  // Monitoring reports readiness while disabled
    return this->unsafe_(enabled);
  }

  Command step_idle_(const Inputs &in) {
    this->eligible_ = false;
    if (this->settings_fault() && fresh_(in)) {
      if (in.reported_mode == Mode::HEAT ? this->check_settings_(in) == Settings::OK
                                         : this->mode_seen_.settled(EXTERNAL_CHANGE_MS))
        this->saved_.unverified = 0;
      this->save_();
    }
    const char *blocked = this->blocked_(in);
    if (blocked != nullptr) {
      this->ready_since_ = in.now;
      this->reason_ = this->resume_pending_ ? "waiting for a heating setpoint" : blocked;
      return Command::NONE;
    }
    if (in.now - this->ready_since_ < in.idle_delay) {
      this->reason_ = "waiting for idle time";
      return Command::NONE;
    }
    if (!in.enabled) {
      this->eligible_ = true;
      this->reason_ = "ready, but circulation is disabled";
      return Command::NONE;
    }
    // Record ownership first, so a restart at any later point restores heating.
    this->saved_.phase = Phase::CIRCULATING;
    this->saved_.mode = Mode::HEAT;
    this->saved_.fan = this->auto_;
    if (!this->save_()) {
      this->saved_.phase = Phase::NONE;
      this->ready_since_ = in.now;
      return Command::NONE;
    }
    this->state_ = State::CIRCULATING;
    this->reached_ = this->target_confirmed_ = false;
    this->expected_targets_ = bit_(this->saved_.target);
    this->expected_fans_ = bit_(this->auto_);
    this->attempts_ = 0;
    this->reason_ = this->last_change_ = "heating satisfied";
    return this->send_(Command::CIRCULATE, in.now);
  }

  Command step_circulating_(const Inputs &in) {
    const bool answered = in.reported && this->answers_(in, in.reported_at);
    if (answered && in.reported_mode == Mode::FAN_ONLY)
      this->reached_ = true;

    // Another controller may have changed the unit. Settle that before sending anything. If the
    // unit stops answering meanwhile, only a communication fault is raised.
    if (in.reported && in.reported_mode != Mode::FAN_ONLY && (this->reached_ || in.reported_mode != Mode::HEAT)) {
      if (!this->mode_seen_.settled(this->reached_ ? EXTERNAL_CHANGE_MS : EXTERNAL_CHANGE_AFTER_COMMAND_MS))
        return Command::NONE;
      return this->external_change_(in);
    }
    this->follow_external_target_(in);

    const char *stop = this->reached_ ? this->stop_(in) : this->unsafe_(in);
    if (stop == nullptr && !this->reached_ && in.now - this->command_at_ >= RETRY_INTERVAL_MS) {
      if (this->attempts_ < MAX_ATTEMPTS)
        return this->send_(Command::CIRCULATE, in.now);
      stop = "unit did not confirm fan only";
    }
    if (stop == nullptr)
      return Command::NONE;
    this->saved_.fan = this->auto_;
    this->start_applying_(Mode::HEAT, stop, in);
    this->expect_settings_(this->saved_.target, this->low_);
    this->save_();
    return this->send_(Command::APPLY, in.now);
  }

  Command step_applying_(const Inputs &in) {
    // After a restart, wait to learn what the unit is doing before changing it.
    if (!in.reported)
      return Command::NONE;

    const Mode wanted = this->saved_.mode;
    const bool mode_ok = this->answers_(in, in.reported_at) && mode_matches_(wanted, in.reported_mode);
    if (mode_ok) {
      if (wanted != Mode::HEAT)
        return this->finish_(in);
      if (!this->mode_confirmed_) {
        // Heat is on. From here only a limited number of attempts at its settings remain.
        this->mode_confirmed_ = true;
        this->command_fault_ = false;
        if (this->attempts_ > 1)
          this->attempts_ = 1;
      }
      const Settings settings = this->check_settings_(in);
      if (settings == Settings::OK)
        return this->finish_(in);
      if (settings == Settings::CHANGING)
        return Command::NONE;
      if (this->attempts_ >= MAX_ATTEMPTS && in.now - this->command_at_ >= RETRY_INTERVAL_MS) {
        this->saved_.unverified = settings == Settings::WRONG || this->require_readback_;
        this->last_change_ = "heat confirmed, but not its setpoint or fan speed";
        return this->finish_(in);
      }
    } else if (!mode_matches_(wanted, in.reported_mode) &&
               (this->mode_confirmed_ || (this->saved_.expected & bits_(in.reported_mode)) == 0)) {
      if (!this->mode_seen_.settled(EXTERNAL_CHANGE_AFTER_COMMAND_MS))
        return Command::NONE;
      return this->external_change_(in);
    }

    if (this->attempts_ > 0 &&
        in.now - this->command_at_ < (this->command_fault_ ? FAULT_RETRY_INTERVAL_MS : RETRY_INTERVAL_MS))
      return Command::NONE;
    if (this->attempts_ >= MAX_ATTEMPTS) {
      this->command_fault_ = true;
      this->reason_ = "unit has not confirmed the mode, retrying";
    }
    return this->send_(Command::APPLY, in.now);
  }

  /// A setpoint changed on another controller during circulation. Only trusted once the unit has
  /// shown our own setpoint in Fan Only, because some units report something else there.
  void follow_external_target_(const Inputs &in) {
    if (!this->reached_ || !this->answers_(in, in.reported_target_at) || !this->valid_target(in.reported_target))
      return;
    const uint8_t reported = std::lround(in.reported_target);
    if (reported == this->saved_.target) {
      this->target_confirmed_ = true;
    } else if (this->target_confirmed_ && this->target_seen_.settled(EXTERNAL_CHANGE_MS)) {
      this->saved_.target = reported;
      this->save_();
    }
  }

  Command start_resume_(const Inputs &in) {
    this->resume_pending_ = false;
    this->saved_.fan_override = 0;
    this->saved_.fan = this->auto_;
    this->start_applying_(Mode::HEAT, "resumed", in);
    this->save_();
    return this->send_(Command::APPLY, in.now);
  }

  void start_applying_(Mode mode, const char *reason, const Inputs &in) {
    // Modes the unit may still be in because an earlier command was lost or came late. Any other
    // mode was set by someone else.
    uint8_t expected = in.reported ? bits_(in.reported_mode) : 0;
    if (this->saved_.phase != Phase::NONE)
      expected |= bits_(Mode::FAN_ONLY);
    if (this->state_ == State::APPLYING)
      expected |= this->saved_.expected | bits_(this->saved_.mode);
    if (this->state_ == State::IDLE)
      this->expected_targets_ = this->expected_fans_ = 0;
    this->first_target_ = !this->valid_target(in.reported_target);
    if (!this->first_target_)
      this->expected_targets_ |= bit_(std::lround(in.reported_target));
    this->first_fan_ = !in.reported_fan_valid;
    if (!this->first_fan_)
      this->expected_fans_ |= bit_(in.reported_fan);
    this->mode_seen_.count = 0;
    this->state_ = State::APPLYING;
    this->mode_confirmed_ = false;
    this->saved_.mode = mode;
    this->saved_.phase = Phase::PENDING;
    this->saved_.expected = expected;
    this->saved_.unverified = 0;
    this->command_fault_ = this->eligible_ = false;
    this->attempts_ = 0;
    this->command_at_ = in.now;
    this->reason_ = this->last_change_ = reason;
  }

  Command finish_(const Inputs &in) {
    this->release_(in.now);
    return Command::NONE;
  }

  Command external_change_(const Inputs &in) {
    this->last_change_ = "unit changed by another controller";
    this->release_(in.now);
    return Command::RELEASED;
  }

  void release_(uint32_t now) {
    this->state_ = State::IDLE;
    this->command_fault_ = this->eligible_ = false;
    this->ready_since_ = now;
    this->saved_.phase = Phase::NONE;
    this->saved_.expected = 0;
    this->save_();
  }

  Command send_(Command command, uint32_t now) {
    this->command_at_ = now;
    if (this->attempts_ < MAX_ATTEMPTS)
      this->attempts_++;
    return command;
  }

  bool save_() {
    if (this->corrupt_ || this->missing_)
      return false;  // Nothing trustworthy to store yet
    this->saved_.check = this->saved_.checksum();
    if (this->stored_ && this->same_(this->stored_state_))
      return true;
    this->stored_ = this->persist_ != nullptr && this->persist_(this->saved_);
    this->dirty_ = !this->stored_;
    if (this->stored_)
      this->stored_state_ = this->saved_;
    return this->stored_;
  }

  bool same_(const Saved &other) const {
    return this->saved_.phase == other.phase && this->saved_.mode == other.mode && this->saved_.fan == other.fan &&
           this->saved_.fan_override == other.fan_override && this->saved_.target == other.target &&
           this->saved_.expected == other.expected && this->saved_.unverified == other.unverified;
  }

  State state_{State::IDLE};
  Inputs last_{};
  Saved saved_{};
  Saved stored_state_{};
  bool stored_{false};
  Persist persist_{nullptr};
  uint8_t auto_{0};
  uint8_t low_{0};
  float min_{0};
  float max_{0};
  bool require_readback_{true};
  uint64_t expected_targets_{0};  ///< Bit per °C
  uint64_t expected_fans_{0};     ///< Bit per fan speed
  bool first_target_{true};       ///< The next reported value is what the unit had before
  bool first_fan_{true};
  uint8_t attempts_{0};
  bool reached_{false};
  bool eligible_{false};
  bool command_fault_{false};
  bool communication_fault_{false};
  bool corrupt_{false};
  bool dirty_{false};
  bool resume_pending_{false};
  bool missing_{false};
  bool mode_confirmed_{false};
  bool target_confirmed_{false};
  Streak mode_seen_{};
  Streak target_seen_{};
  Streak fan_seen_{};
  uint32_t started_at_{0};
  uint32_t ready_since_{0};
  uint32_t command_at_{0};
  const char *reason_{"starting"};
  const char *last_change_{"none since restart"};
};

/// Defined here because ESPHome declares globals: before it includes this file.
inline Controller controller;

}  // namespace circulation
