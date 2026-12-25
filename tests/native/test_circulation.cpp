// Host-side tests for examples/circulation/circulation.h, run against a simulated unit.
//
// Build & run (from the repository root):
//   g++ -std=c++17 -Wall -Werror -Iexamples/circulation tests/native/test_circulation.cpp -o /tmp/t && /tmp/t

#include <cstdio>
#include <initializer_list>

#include "circulation.h"

using namespace circulation;

namespace {

constexpr uint8_t FAN_AUTO = 2, FAN_LOW = 3, FAN_MEDIUM = 4;
constexpr uint32_t MINUTE = 60;

int g_checks = 0, g_failures = 0;
#define CHECK(condition) \
  do { \
    g_checks++; \
    if (!(condition)) { \
      g_failures++; \
      std::printf("FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
    } \
  } while (0)

Saved g_flash;
bool g_flash_works = true;
bool persist(const Saved &saved) {
  if (g_flash_works)
    g_flash = saved;
  return g_flash_works;
}

// The unit, the climate entity, the command queue and the glue in circulation.yaml.
struct House {
  Controller controller;
  Inputs in;
  // Unit
  Mode unit{Mode::HEAT};
  uint8_t unit_fan{FAN_AUTO};
  float unit_target{20};
  bool replies{true};
  bool reports_details{true};  // Setpoint and fan speed
  int drop{0};                 // Commands to lose before one gets through
  int wrong_target{0};         // Commands whose setpoint is ignored
  int wrong_fan{0};            // Commands whose fan speed is ignored
  // Climate entity
  uint8_t fan{FAN_AUTO};
  bool queued{false};
  bool record_found{true};
  int queue_delay{0};  // Seconds a command waits before it is written to the bus
  int waited{0};
  int sent{0};

  House() {
    g_flash = Saved::initial(FAN_AUTO);
    g_flash_works = true;
    in.now = 1000;
    in.enabled = in.home = true;
    in.control = 21;
    in.power = 39;
    in.strips = 0;
    in.climate_mode = Mode::HEAT;
    in.climate_target = 20;
    begin();
  }
  void begin() {
    controller = Controller();
    controller.set_low_fan(FAN_LOW);
    controller.begin(record_found ? &g_flash : nullptr, FAN_AUTO, 16, 28, in.now, persist);
  }

  void request() {
    queued = true;
    waited = 0;
  }
  void transmit() {
    queued = false;
    sent++;
    in.sent = true;
    in.sent_at = in.now;
    if (!replies || drop > 0) {
      if (drop > 0)
        drop--;
      return;
    }
    unit = in.climate_mode;
    if (wrong_fan > 0)
      wrong_fan--;
    else
      unit_fan = fan;
    if (wrong_target > 0)
      wrong_target--;
    else
      unit_target = static_cast<int>(in.climate_target);
  }

  void apply(Command command) {
    if (command == Command::NONE)
      return;
    if (command == Command::RELEASED) {
      fan = FAN_AUTO;
      return;
    }
    in.climate_mode = command == Command::APPLY ? controller.mode() : Mode::FAN_ONLY;
    fan = command == Command::APPLY ? controller.fan() : FAN_LOW;
    if (controller.has_target())
      in.climate_target = controller.target();
    request();
  }

  void user(UserCall call) {
    const Adjust adjust = controller.on_user_call(call, in.now);
    if (call.has_mode || adjust.mode)
      in.climate_mode = adjust.mode ? controller.mode() : call.mode;
    if (call.has_fan || adjust.fan)
      fan = adjust.fan ? controller.fan() : call.fan;
    if (call.has_target || adjust.target)
      in.climate_target = adjust.target ? controller.target() : call.target;
    request();
  }
  void user_mode(Mode mode) { UserCall c; c.has_mode = true; c.mode = mode; user(c); }
  void user_fan(uint8_t speed) { UserCall c; c.has_fan = true; c.fan = speed; user(c); }
  void user_target(float target) { UserCall c; c.has_target = true; c.target = target; user(c); }

  void run(uint32_t seconds) {
    for (uint32_t i = 0; i < seconds; i++) {
      in.now += 1000;
      if (queued && waited++ >= queue_delay) {
        transmit();
      } else if (replies && in.now / 1000 % 2 == 0) {
        in.reported = true;
        in.reported_at = in.now;
        in.reported_mode = unit;
        if (!queued && in.now - in.sent_at > 3000)
          in.climate_mode = unit;
      } else if (replies && reports_details) {
        in.reported_target = unit_target;
        in.reported_target_at = in.reported_fan_at = in.now;
        in.reported_fan_valid = true;
        in.reported_fan = unit_fan;
        if (!queued && in.now - in.sent_at > 3000 && unit != Mode::OFF)
          in.climate_target = unit_target;
      }
      in.fan_auto = fan == FAN_AUTO;
      apply(controller.step(in));
    }
  }

  void circulate() {
    run(10 * MINUTE + 15);
    CHECK(controller.requested() && unit == Mode::FAN_ONLY && unit_fan == FAN_LOW);
  }

  void reboot() {
    in.reported = in.reported_fan_valid = in.sent = queued = false;
    in.reported_target = NAN;
    in.climate_mode = Mode::OFF;
    in.climate_target = NAN;
    in.control = NAN;
    in.home = false;
    fan = FAN_AUTO;
    begin();
  }

  bool heating(float target) const {
    return unit == Mode::HEAT && unit_fan == FAN_AUTO && unit_target == target && !controller.owned() &&
           !controller.command_fault() && g_flash.phase == Phase::NONE;
  }
};

void test_entry() {
  House h;
  h.run(9 * MINUTE);
  CHECK(h.unit == Mode::HEAT && h.sent == 0);
  h.in.power = 900;  // A compressor start restarts the idle time
  h.run(1);
  h.in.power = 39;
  h.run(9 * MINUTE);
  CHECK(h.unit == Mode::HEAT);
  h.run(MINUTE + 15);
  CHECK(h.controller.requested() && h.unit == Mode::FAN_ONLY && h.unit_fan == FAN_LOW && h.unit_target == 20);
  h.run(12 * 60 * MINUTE);
  CHECK(h.controller.requested() && h.sent == 1);
}

void test_entry_blocked() {
  auto blocked = [](void (*change)(House &)) {
    House h;
    change(h);
    h.run(30 * MINUTE);
    CHECK(h.sent == 0 && h.unit != Mode::FAN_ONLY && !h.controller.owned());
  };
  blocked([](House &h) { h.in.enabled = false; });
  blocked([](House &h) { h.in.modes_supported = false; });
  blocked([](House &h) { h.in.home = false; });
  blocked([](House &h) { h.in.control = 20; });
  blocked([](House &h) { h.in.control = NAN; });
  blocked([](House &h) { h.in.power = 100; });
  blocked([](House &h) { h.in.power = NAN; });
  blocked([](House &h) { h.in.power = -1; });
  blocked([](House &h) { h.in.strips = 10; });
  blocked([](House &h) { h.in.strips = -1; });
  blocked([](House &h) { h.in.defrost = true; });
  blocked([](House &h) { h.in.fault = true; });
  blocked([](House &h) { h.replies = false; });
  blocked([](House &h) { h.unit = Mode::OFF; });
  blocked([](House &h) { h.unit = Mode::COOL; });
  blocked([](House &h) { h.in.climate_target = h.unit_target = 191; });
  blocked([](House &h) { h.fan = FAN_MEDIUM; });
  blocked([](House &) { g_flash_works = false; });
}

void test_monitoring_only() {
  House h;
  h.in.enabled = false;
  h.run(10 * MINUTE + 5);
  CHECK(h.controller.eligible() && h.sent == 0);
}

void test_returns_to_heat() {
  auto returns = [](void (*change)(House &)) {
    House h;
    h.circulate();
    change(h);
    h.run(10);
    CHECK(h.heating(20));
    CHECK(g_flash.phase == Phase::NONE);
  };
  returns([](House &h) { h.in.control = 20; });
  returns([](House &h) { h.in.control = NAN; });
  returns([](House &h) { h.in.home = false; });
  returns([](House &h) { h.in.enabled = false; });
  returns([](House &h) { h.in.fault = true; });
  // Power only gates entry.
  House h;
  h.circulate();
  h.in.power = h.in.strips = NAN;
  h.run(MINUTE);
  CHECK(h.controller.requested());
}

void test_setpoint_changes() {
  House h;
  h.circulate();
  h.user_target(19);
  h.run(MINUTE);
  CHECK(h.controller.requested() && h.unit == Mode::FAN_ONLY && h.controller.target() == 19);
  h.user_target(21);  // Equal to the control temperature
  h.run(10);
  CHECK(h.heating(21));

  House raised;
  raised.circulate();
  raised.user_target(22);
  raised.run(10);
  CHECK(raised.heating(22));

  House fraction;  // The unit receives whole degrees
  fraction.circulate();
  fraction.user_target(20.5f);
  fraction.run(MINUTE);
  CHECK(fraction.controller.requested() && fraction.controller.target() == 20);
}

void test_user_selects_heat() {
  House h;
  h.circulate();
  h.in.climate_target = 191;  // Whatever the entity shows, the saved setpoint is sent
  h.user_mode(Mode::HEAT);
  h.run(5);
  CHECK(h.unit == Mode::HEAT && h.unit_fan == FAN_AUTO && h.unit_target == 20);
  h.run(9 * MINUTE);
  CHECK(h.heating(20));
  h.run(2 * MINUTE);
  CHECK(h.controller.requested());

  House lost;  // The user's own command is dropped
  lost.circulate();
  lost.drop = 1;
  lost.user_mode(Mode::HEAT);
  lost.run(20);
  CHECK(lost.heating(20));
}

void test_user_takes_over() {
  for (Mode mode : {Mode::OFF, Mode::COOL, Mode::FAN_ONLY}) {
    House h;
    h.circulate();
    h.user_mode(mode);
    CHECK(g_flash.phase == Phase::PENDING && g_flash.mode == mode);
    h.run(10);
    CHECK(g_flash.phase == Phase::NONE);
    h.in.control = 18;
    h.run(60 * MINUTE);
    CHECK(h.unit == mode && !h.controller.owned());
    CHECK(h.unit_fan == (mode == Mode::FAN_ONLY ? FAN_LOW : FAN_AUTO));
    h.reboot();
    h.run(60 * MINUTE);
    CHECK(h.unit == mode);
    h.user_mode(Mode::HEAT);  // Low from circulation must not carry into heating
    h.run(5);
    CHECK(h.unit == Mode::HEAT && h.unit_fan == FAN_AUTO);
  }
}

void test_user_fan_speed() {
  House h;
  h.circulate();
  h.user_fan(FAN_MEDIUM);
  h.run(60 * MINUTE);
  CHECK(h.unit == Mode::HEAT && h.unit_fan == FAN_MEDIUM && !h.controller.owned() && h.controller.fan_override());
  h.reboot();  // The override survives a restart
  h.in.control = 21;
  h.in.home = true;
  h.run(60 * MINUTE);
  CHECK(h.unit == Mode::HEAT && h.controller.fan_override());
  h.user_fan(FAN_AUTO);
  h.circulate();

  House dropped;
  dropped.circulate();
  dropped.drop = 2;
  dropped.user_fan(FAN_MEDIUM);
  dropped.run(40);
  CHECK(dropped.unit == Mode::HEAT && dropped.unit_fan == FAN_MEDIUM);
}

void test_resume() {
  for (Mode mode : {Mode::OFF, Mode::COOL, Mode::FAN_ONLY}) {
    House h;
    h.circulate();
    h.user_mode(mode);
    h.run(MINUTE);
    h.drop = 1;
    h.controller.resume();
    h.run(20);
    CHECK(h.heating(20));
    h.circulate();
  }
  House h;
  h.user_fan(FAN_MEDIUM);
  h.run(MINUTE);
  h.controller.resume();
  h.run(10);
  CHECK(h.heating(20) && !h.controller.fan_override());
}

void test_other_controller() {
  for (Mode mode : {Mode::OFF, Mode::COOL, Mode::HEAT}) {
    House h;
    h.circulate();
    const int sent = h.sent;
    h.unit = mode;
    h.run(5);
    h.in.control = 20;  // A heating call must not undo it either
    h.run(5 * MINUTE);
    CHECK(h.unit == mode && h.sent == sent && !h.controller.owned() && h.fan == FAN_AUTO);
  }
}

void test_transient_off_report() {
  House h;
  h.circulate();
  h.in.control = 20;
  h.drop = 1;
  h.run(1);
  h.unit = Mode::OFF;  // Reported briefly while the unit accepts the change
  h.run(5);
  h.unit = Mode::FAN_ONLY;
  h.run(20);
  CHECK(h.heating(20));
}

void test_dropped_commands() {
  House h;
  h.drop = 2;
  h.run(11 * MINUTE);
  CHECK(h.controller.requested() && h.unit == Mode::FAN_ONLY);
  h.in.control = 20;
  h.drop = 3;
  h.run(MINUTE);
  CHECK(h.heating(20) && !h.controller.command_fault());

  h.in.control = 21;
  h.circulate();
  h.in.control = 20;
  h.drop = 10;  // Long failure: flagged, and still retried until it works
  h.run(2 * MINUTE);
  CHECK(h.controller.command_fault() && h.unit == Mode::FAN_ONLY);
  h.run(10 * MINUTE);
  CHECK(h.heating(20) && !h.controller.command_fault());

  House never;  // Fan Only is never accepted: settle on Heat
  never.drop = 4;
  never.run(12 * MINUTE);
  CHECK(never.heating(20));
}

void test_lost_communication() {
  House h;
  h.circulate();
  h.replies = false;
  h.run(3 * MINUTE);
  CHECK(h.controller.command_fault() && h.controller.owned() && g_flash.phase == Phase::PENDING);
  h.replies = true;
  h.run(MINUTE + 5);
  CHECK(h.heating(20) && !h.controller.command_fault());
}

void test_restart() {
  House h;
  h.circulate();
  h.user_target(19);
  h.reboot();
  h.run(10);  // No Home Assistant yet
  CHECK(h.heating(19));

  House entering;  // Restart right after the command was sent
  entering.run(10 * MINUTE);
  while (entering.sent == 0)
    entering.run(1);
  entering.reboot();
  entering.run(10);
  CHECK(entering.heating(20));

  House off;  // Switched off elsewhere while the ESP32 was down
  off.circulate();
  off.unit = Mode::OFF;
  const int sent = off.sent;
  off.reboot();
  off.run(5 * MINUTE);
  CHECK(off.unit == Mode::OFF && off.sent == sent && !off.controller.owned());

  House silent;  // The unit does not answer after a restart
  silent.circulate();
  silent.replies = false;
  silent.reboot();
  silent.run(2 * MINUTE);
  CHECK(silent.controller.communication_fault());
  silent.replies = true;
  silent.run(10);
  CHECK(silent.heating(20));
}

// The user's own command is lost: keep trying for the mode they chose, never Heat.
void test_dropped_takeover() {
  for (Mode mode : {Mode::OFF, Mode::COOL, Mode::DRY, Mode::HEAT_COOL}) {
    House h;
    h.circulate();
    h.drop = 6;
    h.user_mode(mode);
    h.run(80);
    CHECK(h.controller.command_fault() && h.unit == Mode::FAN_ONLY && h.controller.mode() == mode);
    h.run(5 * MINUTE);
    CHECK(h.unit == mode && !h.controller.owned() && !h.controller.command_fault());
  }
  House h;  // Before the unit has accepted Fan Only
  h.drop = 2;
  h.run(10 * MINUTE + 8);
  CHECK(h.controller.requested() && h.unit == Mode::HEAT);
  h.user_mode(Mode::OFF);
  h.run(MINUTE);
  CHECK(h.unit == Mode::OFF && !h.controller.owned());
}

void test_changed_mind() {
  for (int wait = 1; wait <= 4; wait++) {
    House h;
    h.circulate();
    h.user_mode(Mode::COOL);
    h.run(wait);
    h.drop = h.unit == Mode::COOL;
    h.user_mode(Mode::HEAT);
    h.run(25);
    CHECK(h.heating(20));
  }
  House h;  // Switched off just after Fan Only was sent, before the unit reported it
  while (h.sent == 0)
    h.run(1);
  h.drop = 1;
  h.user_mode(Mode::OFF);
  h.run(25);
  CHECK(h.unit == Mode::OFF && !h.controller.owned());
}

void test_takeover_survives_restart() {
  for (Mode mode : {Mode::OFF, Mode::COOL}) {
    House h;
    h.circulate();
    h.drop = 1;
    h.user_mode(mode);
    h.run(2);
    h.reboot();
    h.run(MINUTE);
    CHECK(h.unit == mode && !h.controller.owned());
  }
}

void test_heat_with_wrong_settings() {
  House target;
  target.circulate();
  target.user_target(21);
  target.wrong_target = 2;
  target.run(MINUTE);
  CHECK(target.heating(21));

  House fan;
  fan.circulate();
  fan.in.control = 20;
  fan.wrong_fan = 2;
  fan.run(MINUTE);
  CHECK(fan.heating(20));

  House stuck;
  stuck.circulate();
  stuck.in.control = 20;
  stuck.wrong_fan = 1000;
  stuck.run(3 * MINUTE);  // Stop repeating the command, keep heating and say so
  CHECK(stuck.unit == Mode::HEAT && stuck.controller.settings_fault() && !stuck.controller.owned());
  const int sent = stuck.sent;
  stuck.in.control = 21;
  stuck.run(30 * MINUTE);
  CHECK(stuck.sent == sent && stuck.unit == Mode::HEAT && !stuck.controller.command_fault());
  stuck.reboot();  // Still known after a restart
  stuck.run(MINUTE);
  CHECK(stuck.controller.settings_fault() && stuck.sent == sent);
  stuck.wrong_fan = 0;
  stuck.controller.resume();
  stuck.run(10);
  CHECK(stuck.heating(20) && !stuck.controller.settings_fault());

  House late;  // Readback that arrives later clears the fault by itself
  late.circulate();
  late.reports_details = false;
  late.in.reported_fan_valid = false;
  late.in.reported_target = NAN;
  late.in.control = 20;
  late.run(2 * MINUTE);
  CHECK(late.unit == Mode::HEAT && late.controller.settings_fault());
  late.reports_details = true;
  late.run(10);
  CHECK(late.heating(20) && !late.controller.settings_fault());

  House accepted;  // Accept what the unit has by choosing the same setpoint
  accepted.circulate();
  accepted.user_target(22);
  accepted.wrong_target = 1000;
  accepted.run(3 * MINUTE);
  CHECK(accepted.controller.settings_fault() && accepted.controller.target() == 22);
  accepted.user_target(20);
  accepted.run(10);
  CHECK(!accepted.controller.settings_fault());

  House unreported;  // Heat is accepted when told that the unit never reports the rest
  unreported.controller.set_require_readback(false);
  unreported.reports_details = false;
  unreported.circulate();
  unreported.in.control = 20;
  unreported.run(2 * MINUTE);
  CHECK(unreported.unit == Mode::HEAT && !unreported.controller.owned() && !unreported.controller.settings_fault());
}

// Replies that arrive while our command is still queued say nothing about it.
void test_old_reply_before_queued_command() {
  House h;
  h.user_mode(Mode::OFF);
  h.run(10);
  h.queue_delay = 6;
  h.drop = 1;
  h.unit = Mode::HEAT;  // Already in Heat, but with old settings
  h.unit_target = 18;
  h.unit_fan = FAN_LOW;
  h.run(4);
  h.user_target(20);
  h.controller.resume();
  h.run(5);
  CHECK(h.controller.owned());
  h.run(MINUTE);
  CHECK(h.heating(20));

  House same;  // The unit already reports the mode being requested
  same.circulate();
  same.queue_delay = 6;
  same.user_mode(Mode::FAN_ONLY);
  same.run(5);
  CHECK(same.controller.owned());
  same.run(10);
  CHECK(!same.controller.owned());
}

void test_retry_rechecks_entry() {
  auto aborts = [](void (*change)(House &)) {
    House h;
    h.drop = 1;
    h.run(10 * MINUTE + 5);
    CHECK(h.controller.requested() && h.unit == Mode::HEAT);
    change(h);
    h.run(MINUTE);
    CHECK(h.heating(20) && !h.controller.requested());
  };
  aborts([](House &h) { h.in.power = 900; });
  aborts([](House &h) { h.in.power = NAN; });
  aborts([](House &h) { h.in.strips = 5000; });
  aborts([](House &h) { h.in.strips = -1; });
  aborts([](House &h) { h.in.defrost = true; });
}

void test_single_off_then_silence() {
  House h;
  h.circulate();
  const int sent = h.sent;
  h.unit = Mode::OFF;
  h.run(2);
  h.replies = false;
  h.in.control = 20;
  h.run(10 * MINUTE);
  CHECK(h.sent == sent && h.controller.communication_fault() && h.controller.owned());
  h.replies = true;
  h.unit = Mode::FAN_ONLY;  // It was a glitch
  h.run(MINUTE);
  CHECK(h.heating(20) && !h.controller.communication_fault());
}

void test_few_wrong_reports() {
  House h;
  h.circulate();
  for (int i = 0; i < 3; i++) {
    h.unit = Mode::OFF;
    h.run(2);
    h.replies = false;
    h.run(12);
    h.replies = true;
  }
  h.unit = Mode::FAN_ONLY;
  h.run(5);
  CHECK(h.controller.requested());
}

void test_external_setpoint() {
  House h;
  h.circulate();
  h.unit_target = 19;
  h.run(MINUTE);
  CHECK(h.controller.requested() && h.controller.target() == 19);
  h.unit_target = 22;
  h.run(MINUTE);
  CHECK(h.heating(22));

  House ignored;  // The unit reports something else in Fan Only
  ignored.wrong_target = 1;
  ignored.unit_target = 20;
  ignored.run(10 * MINUTE);
  while (!ignored.controller.requested())
    ignored.run(1);
  ignored.run(3);
  ignored.unit_target = 26;
  ignored.run(1);
  CHECK(ignored.controller.requested());
}

void test_storage_failure() {
  House entry;
  entry.run(5 * MINUTE);
  g_flash_works = false;
  entry.run(30 * MINUTE);
  CHECK(entry.unit == Mode::HEAT && entry.sent == 0 && entry.controller.storage_fault());
  g_flash_works = true;
  entry.circulate();
  CHECK(!entry.controller.storage_fault());

  House release;  // Returned to Heat, but flash still says we are leaving circulation
  release.circulate();
  g_flash_works = false;
  release.in.control = 20;
  release.run(10);
  CHECK(release.unit == Mode::HEAT && release.controller.storage_fault());
  release.in.control = 21;
  release.run(30 * MINUTE);
  CHECK(release.unit == Mode::HEAT);
  g_flash_works = true;
  release.run(1);
  CHECK(!release.controller.storage_fault() && g_flash.phase == Phase::NONE);
}

void test_corrupt_storage() {
  House h;
  h.circulate();
  g_flash.target ^= 1;
  h.reboot();
  h.in.control = 21;
  h.in.home = true;
  const int sent = h.sent;
  h.run(30 * MINUTE);
  CHECK(h.sent == sent && h.controller.storage_fault());
  h.controller.resume();
  h.run(MINUTE);
  CHECK(h.unit == Mode::HEAT && !h.controller.storage_fault());
}

void test_resume_after_restart() {
  House h;
  h.circulate();
  h.user_mode(Mode::OFF);
  h.run(10);
  h.reboot();
  h.controller.resume();  // Before any reply: the saved setpoint is used
  h.run(MINUTE);
  CHECK(h.heating(20));

  House fresh;  // No saved setpoint: wait for one instead of sending a wrong one
  fresh.unit = Mode::OFF;
  fresh.reports_details = false;
  fresh.in.climate_target = NAN;
  fresh.reboot();
  fresh.controller.resume();
  fresh.run(MINUTE);
  CHECK(fresh.sent == 0 && fresh.unit == Mode::OFF);
  fresh.user_target(21);
  fresh.controller.resume();
  fresh.run(2 * MINUTE);
  CHECK(fresh.heating(21));
}

void test_setpoint_limits() {
  House h;
  h.user_target(16);  // Setback below the component's default minimum of 17
  h.circulate();
  CHECK(h.controller.target() == 16 && h.unit_target == 16);
  h.in.control = 16;
  h.run(10);
  CHECK(h.heating(16));
  CHECK(!h.controller.valid_target(29) && !h.controller.valid_target(NAN));
}

void test_repeated_restarts() {
  House h;
  h.circulate();
  for (int i = 0; i < 5; i++) {
    h.in.control = NAN;  // Home Assistant restarts
    h.run(10);
    CHECK(h.heating(20));
    h.in.control = 21;
    h.run(5 * MINUTE);
    CHECK(h.unit == Mode::HEAT);
  }
  h.run(6 * MINUTE);
  CHECK(h.controller.requested());
}

// Someone uses the wall controller before the return to heating is confirmed.
void test_adjustment_during_recovery() {
  for (bool fan : {false, true}) {
    House h;
    h.circulate();
    h.in.control = 20;
    h.wrong_fan = 1;  // Keeps the recovery open
    h.run(4);
    CHECK(h.unit == Mode::HEAT && h.controller.pending());
    if (fan)
      h.unit_fan = FAN_MEDIUM;
    else
      h.unit_target = 19;
    h.run(5 * MINUTE);
    CHECK(h.unit == Mode::HEAT && !h.controller.owned() && !h.controller.settings_fault());
    CHECK(fan ? h.unit_fan == FAN_MEDIUM : h.unit_target == 19);
    CHECK(h.sent <= 3);
    h.in.control = 21;
    h.run(30 * MINUTE);
    CHECK(h.controller.requested() != fan);  // A manual fan speed blocks circulation
  }

  House off;  // Also when the unit was off before
  off.user_mode(Mode::OFF);
  off.run(10);
  off.user_mode(Mode::HEAT);
  off.wrong_fan = 1;
  off.unit_fan = FAN_LOW;
  off.run(5);
  CHECK(off.unit == Mode::HEAT && off.controller.pending());
  off.unit = Mode::OFF;
  off.run(5 * MINUTE);
  CHECK(off.unit == Mode::OFF && !off.controller.owned());
}

void test_adjustment_after_fault() {
  House h;
  h.circulate();
  h.user_target(22);
  h.wrong_target = 1000;
  h.run(3 * MINUTE);
  CHECK(h.controller.settings_fault());
  h.in.control = 23;
  h.run(30 * MINUTE);
  CHECK(h.controller.settings_fault() && !h.controller.requested());
  h.unit_target = 18;
  h.run(20);
  CHECK(!h.controller.settings_fault() && h.controller.target() == 18);
}

// Values left by our own earlier commands are not someone else's.
void test_own_settings_not_adopted() {
  for (uint32_t offset : {0, 1000}) {  // The next reply carries the mode, or the setpoint and fan
    House low;  // Heat is needed just after Fan Only + Low was sent
    low.in.idle_delay += offset;
    while (low.sent == 0)
      low.run(1);
    low.in.control = 20;
    low.wrong_fan = 1;
    low.run(MINUTE);
    CHECK(low.heating(20));

    House twice;
    twice.circulate();
    twice.run(offset / 1000);
    twice.user_target(22);
    while (twice.unit != Mode::HEAT)
      twice.run(1);
    twice.user_target(23);
    twice.run(1);
    twice.wrong_target = 1;
    twice.user_target(24);
    twice.run(MINUTE);
    CHECK(twice.heating(24));
  }

  House restarted;
  restarted.circulate();
  restarted.drop = 2;
  restarted.user_target(22);
  restarted.run(3);
  restarted.reboot();
  restarted.drop = 0;
  restarted.wrong_target = 1;
  restarted.run(MINUTE);
  CHECK(restarted.heating(22));

  House slow;  // The settings get their own attempts once Heat is confirmed
  slow.circulate();
  slow.in.control = 20;
  slow.drop = 3;
  slow.wrong_fan = 2;
  slow.run(3 * MINUTE);
  CHECK(slow.heating(20) && !slow.controller.settings_fault());
}

void test_missing_record() {
  House h;
  h.circulate();
  h.record_found = false;
  h.reboot();
  h.in.control = 21;
  h.in.home = true;
  const int sent = h.sent;
  h.run(2);
  h.record_found = true;  // The missing record was not replaced by a clean one yet
  CHECK(g_flash.phase == Phase::CIRCULATING);
  h.run(30 * MINUTE);
  CHECK(h.sent == sent && h.controller.storage_fault() && h.unit == Mode::FAN_ONLY);
  h.user_mode(Mode::HEAT);
  h.run(10);
  CHECK(h.unit == Mode::HEAT && !h.controller.storage_fault());

  House fresh;  // First installation
  fresh.record_found = false;
  fresh.begin();
  fresh.circulate();
  CHECK(!fresh.controller.storage_fault());
}

// Outside circulation, a lost command is also repeated, across a restart.
void test_pending_from_idle() {
  for (Mode from : {Mode::OFF, Mode::COOL}) {
    House h;
    h.user_mode(from);
    h.run(10);
    h.drop = 1;
    h.controller.resume();
    h.run(2);
    CHECK(h.unit == from && g_flash.phase == Phase::PENDING);
    h.reboot();
    h.run(2 * MINUTE);
    CHECK(h.heating(20));
  }
  House h;
  h.run(10);
  h.drop = 1;
  h.user_mode(Mode::OFF);
  h.run(MINUTE);
  CHECK(h.unit == Mode::OFF && !h.controller.owned());

  House disabled;  // Turned off, the package leaves commands alone
  disabled.in.enabled = false;
  disabled.run(10);
  disabled.drop = 1;
  disabled.user_mode(Mode::OFF);
  disabled.run(MINUTE);
  CHECK(disabled.unit == Mode::HEAT && disabled.sent == 1 && !disabled.controller.owned());
}

void test_requested_and_active() {
  House h;
  h.drop = 1;
  while (!h.controller.requested())
    h.run(1);
  h.run(10);
  CHECK(h.controller.requested() && !h.controller.active());
  h.run(20);
  CHECK(h.controller.active());
  h.unit_fan = FAN_AUTO;
  h.run(4);
  CHECK(h.controller.requested() && !h.controller.active());
  h.unit_fan = FAN_LOW;
  h.run(4);
  h.in.control = 20;
  h.drop = 1;
  h.run(5);
  CHECK(!h.controller.requested() && !h.controller.active() && h.controller.pending());
}

void test_clock_wrap() {
  House h;
  h.in.now = UINT32_MAX - 5 * MINUTE * 1000;
  h.begin();
  h.circulate();
  h.in.control = 20;
  h.run(10);
  CHECK(h.heating(20));
}

}  // namespace

int main() {
  test_entry();
  test_entry_blocked();
  test_monitoring_only();
  test_returns_to_heat();
  test_setpoint_changes();
  test_user_selects_heat();
  test_user_takes_over();
  test_user_fan_speed();
  test_resume();
  test_other_controller();
  test_transient_off_report();
  test_dropped_commands();
  test_lost_communication();
  test_restart();
  test_dropped_takeover();
  test_changed_mind();
  test_takeover_survives_restart();
  test_heat_with_wrong_settings();
  test_old_reply_before_queued_command();
  test_retry_rechecks_entry();
  test_single_off_then_silence();
  test_few_wrong_reports();
  test_external_setpoint();
  test_storage_failure();
  test_corrupt_storage();
  test_resume_after_restart();
  test_setpoint_limits();
  test_repeated_restarts();
  test_adjustment_during_recovery();
  test_adjustment_after_fault();
  test_own_settings_not_adopted();
  test_missing_record();
  test_pending_from_idle();
  test_requested_and_active();
  test_clock_wrap();
  std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
