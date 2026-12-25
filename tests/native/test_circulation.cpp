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

// The unit, the climate entity and the glue in circulation.yaml.
struct House {
  Controller controller;
  Inputs in;
  Mode unit{Mode::HEAT};
  uint8_t unit_fan{FAN_AUTO};
  float unit_target{20};
  uint8_t fan{FAN_AUTO};
  bool replies{true};
  int drop{0};  // Commands to lose before one gets through
  int sent{0};

  House() {
    g_flash = Saved{};
    g_flash_works = true;
    in.now = 1000;
    in.enabled = in.home = true;
    in.control = 21;
    in.power = 39;
    in.strips = 0;
    in.climate_mode = Mode::HEAT;
    in.climate_target = 20;
    controller.begin(g_flash, FAN_AUTO, in.now, persist);
  }

  void transmit() {
    sent++;
    if (!replies || drop > 0) {
      if (drop > 0)
        drop--;
      return;
    }
    unit = in.climate_mode;
    unit_fan = fan;
    unit_target = in.climate_target;
  }

  void apply(Command command) {
    if (command == Command::NONE)
      return;
    if (command == Command::RELEASED) {
      fan = FAN_AUTO;
      return;
    }
    in.climate_mode = command == Command::HEAT ? Mode::HEAT : Mode::FAN_ONLY;
    fan = command == Command::HEAT ? controller.restore_fan() : FAN_LOW;
    in.climate_target = controller.target();
    transmit();
  }

  void user(UserCall call) {
    const Adjust adjust = controller.on_user_call(call, in.enabled, in.climate_mode, in.now);
    if (call.has_mode || adjust.heat)
      in.climate_mode = adjust.heat ? Mode::HEAT : call.mode;
    if (call.has_fan || adjust.fan_auto)
      fan = adjust.fan_auto ? FAN_AUTO : call.fan;
    if (call.has_target || adjust.target)
      in.climate_target = adjust.target ? controller.target() : call.target;
    transmit();
  }
  void user_mode(Mode mode) { UserCall c; c.has_mode = true; c.mode = mode; user(c); }
  void user_fan(uint8_t speed) { UserCall c; c.has_fan = true; c.fan = speed; user(c); }
  void user_target(float target) { UserCall c; c.has_target = true; c.target = target; user(c); }

  void run(uint32_t seconds) {
    for (uint32_t i = 0; i < seconds; i++) {
      in.now += 1000;
      if (replies) {
        in.reported = true;
        in.reported_at = in.now;
        in.reported_mode = unit;
        in.climate_mode = unit;
      }
      in.fan_auto = fan == FAN_AUTO;
      apply(controller.step(in));
    }
  }

  void circulate() {
    run(10 * MINUTE + 5);
    CHECK(controller.active() && unit == Mode::FAN_ONLY && unit_fan == FAN_LOW);
  }

  void reboot() {
    controller = Controller();
    in.reported = false;
    in.climate_mode = Mode::OFF;
    in.climate_target = NAN;
    in.control = NAN;
    in.home = false;
    fan = FAN_AUTO;
    controller.begin(g_flash, FAN_AUTO, in.now, persist);
  }

  bool heating(float target) const {
    return unit == Mode::HEAT && unit_fan == FAN_AUTO && unit_target == target && !controller.owned();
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
  h.run(MINUTE + 5);
  CHECK(h.controller.active() && h.unit == Mode::FAN_ONLY && h.unit_fan == FAN_LOW && h.unit_target == 20);
  h.run(12 * 60 * MINUTE);
  CHECK(h.controller.active() && h.sent == 1);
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
  blocked([](House &h) { h.unit = Mode::OTHER; });
  blocked([](House &h) { h.in.climate_target = 191; });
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
    h.run(3);
    CHECK(h.heating(20));
    CHECK(!g_flash.owned);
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
  CHECK(h.controller.active());
}

void test_setpoint_changes() {
  House h;
  h.circulate();
  h.user_target(19);
  h.run(MINUTE);
  CHECK(h.controller.active() && h.unit == Mode::FAN_ONLY && h.controller.target() == 19);
  h.user_target(21);  // Equal to the control temperature
  h.run(3);
  CHECK(h.heating(21));

  House raised;
  raised.circulate();
  raised.user_target(22);
  raised.run(3);
  CHECK(raised.heating(22));

  House fraction;  // The unit receives whole degrees
  fraction.circulate();
  fraction.user_target(20.5f);
  fraction.run(MINUTE);
  CHECK(fraction.controller.active() && fraction.controller.target() == 20);
}

void test_user_selects_heat() {
  House h;
  h.circulate();
  h.in.climate_target = 191;  // Whatever the entity shows, the saved setpoint is sent
  h.user_mode(Mode::HEAT);
  CHECK(h.unit == Mode::HEAT && h.unit_fan == FAN_AUTO && h.unit_target == 20);
  h.run(9 * MINUTE);
  CHECK(h.heating(20));
  h.run(2 * MINUTE);
  CHECK(h.controller.active());

  House lost;  // The user's own command is dropped
  lost.circulate();
  lost.drop = 1;
  lost.user_mode(Mode::HEAT);
  lost.run(20);
  CHECK(lost.heating(20));
}

void test_user_takes_over() {
  for (Mode mode : {Mode::OFF, Mode::OTHER, Mode::FAN_ONLY}) {
    House h;
    h.circulate();
    h.user_mode(mode);
    CHECK(!g_flash.owned);
    h.in.control = 18;
    h.run(60 * MINUTE);
    CHECK(h.unit == mode && !h.controller.owned());
    CHECK(h.unit_fan == (mode == Mode::FAN_ONLY ? FAN_LOW : FAN_AUTO));
    h.reboot();
    h.run(60 * MINUTE);
    CHECK(h.unit == mode);
    h.user_mode(Mode::HEAT);  // Low from circulation must not carry into heating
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
  h.in.climate_target = 20;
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
  for (Mode mode : {Mode::OFF, Mode::OTHER, Mode::FAN_ONLY}) {
    House h;
    h.circulate();
    h.user_mode(mode);
    h.run(MINUTE);
    h.drop = 1;
    h.apply(h.controller.resume(h.in.now));
    h.run(20);
    CHECK(h.heating(20));
    h.circulate();
  }
  House h;
  h.user_fan(FAN_MEDIUM);
  h.run(MINUTE);
  h.apply(h.controller.resume(h.in.now));
  h.run(3);
  CHECK(h.heating(20) && !h.controller.fan_override());
}

void test_other_controller() {
  for (Mode mode : {Mode::OFF, Mode::OTHER, Mode::HEAT}) {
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
  CHECK(h.controller.active() && h.unit == Mode::FAN_ONLY);
  h.in.control = 20;
  h.drop = 3;
  h.run(MINUTE);
  CHECK(h.heating(20) && !h.controller.restore_fault());

  h.in.control = 21;
  h.circulate();
  h.in.control = 20;
  h.drop = 10;  // Long failure: flagged, and still retried until it works
  h.run(2 * MINUTE);
  CHECK(h.controller.restore_fault() && h.unit == Mode::FAN_ONLY);
  h.run(10 * MINUTE);
  CHECK(h.heating(20) && !h.controller.restore_fault());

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
  CHECK(h.controller.restore_fault() && h.controller.owned() && g_flash.owned);
  h.replies = true;
  h.run(MINUTE + 5);
  CHECK(h.heating(20) && !h.controller.restore_fault());
}

void test_restart() {
  House h;
  h.circulate();
  h.user_target(19);
  h.reboot();
  h.run(3);  // No Home Assistant yet
  CHECK(h.heating(19));

  House entering;  // Restart right after the command was sent
  entering.run(10 * MINUTE);
  while (entering.sent == 0)
    entering.run(1);
  entering.reboot();
  entering.run(5);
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
  CHECK(silent.controller.restore_fault());
  silent.replies = true;
  silent.run(5);
  CHECK(silent.heating(20));
}

void test_clock_wrap() {
  House h;
  h.in.now = UINT32_MAX - 5 * MINUTE * 1000;
  h.controller.begin(Saved{}, FAN_AUTO, h.in.now, persist);
  h.circulate();
  h.in.control = 20;
  h.run(3);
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
  test_clock_wrap();
  std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
