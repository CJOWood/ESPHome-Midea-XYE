// Host-side tests of the real component's command queue and frames, with the circulation
// controller on top and a byte-level unit on the bus. The replies are frames captured from a real
// unit with the mode, fan and setpoint replaced.
//
// Build & run (from the repository root):
//   g++ -std=c++17 -Wall -Werror -DUSE_ARDUINO -Itests/native/stubs -Iesphome/components/midea_xye
//     -Iexamples/circulation tests/native/test_circulation_bus.cpp esphome/components/midea_xye/*.cpp
//     -o /tmp/t && /tmp/t

#include <cstdio>
#include <deque>
#include <initializer_list>
#include <vector>

#include "circulation.h"
#include "climate_midea_xye.h"

using namespace esphome;
using namespace esphome::climate;
using namespace esphome::midea::xye;
using circulation::Mode;

namespace {

int g_checks = 0, g_failures = 0;
#define CHECK(condition) \
  do { \
    g_checks++; \
    if (!(condition)) { \
      g_failures++; \
      std::printf("FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
    } \
  } while (0)

using Frame = std::vector<uint8_t>;
const Frame C0_IDLE = {0xAA, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x30, 0x14, 0x84, 0x80, 0x14, 0x52, 0x4E, 0x50, 0x28, 0xFF,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0xE0, 0x01, 0xD8, 0x55};
const Frame C4_IDLE = {0xAA, 0xC4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x88, 0x00, 0x00, 0x00, 0x01, 0x20,
                       0x84, 0x80, 0x54, 0xBC, 0xD6, 0x2A, 0x00, 0x00, 0x00, 0x00, 0x80, 0x80, 0x80, 0x80, 0x4F, 0x55};

struct Unit : uart::UARTComponent {
  uint8_t mode{OP_MODE_HEAT};
  uint8_t fan{FAN_MODE_AUTO};
  uint8_t target{20};
  uint8_t fixed_fan{0};  // Reported in C4 instead of the real speed
  bool silent{false};
  int drop_sets{0};
  int sets{0};
  bool split{false};  // Deliver the last two bytes late, as seen on the real bus
  std::deque<uint8_t> rx;
  std::deque<uint8_t> tail;

  void write_array(const uint8_t *data, size_t) override {
    this->rx.clear();
    this->tail.clear();
    const uint8_t command = data[1];
    if (command == CLIENT_COMMAND_SET) {
      this->sets++;
      if (this->drop_sets > 0) {
        this->drop_sets--;
        return;
      }
    }
    if (this->silent)
      return;
    if (command == CLIENT_COMMAND_SET) {
      this->mode = data[6];
      this->fan = data[7];
      this->target = data[8];
    }
    Frame reply = command == CLIENT_COMMAND_QUERY ? C0_IDLE : C4_IDLE;
    reply[1] = command;
    if (command == CLIENT_COMMAND_QUERY) {
      reply[8] = this->mode;
      reply[9] = this->fan;
      reply[10] = this->target;
    } else {
      reply[16] = this->mode;
      reply[17] = this->fixed_fan != 0 ? this->fixed_fan : this->fan;
      reply[18] = this->target | 0x40;
    }
    reply[30] = 0;
    reply[30] = compute_protocol_crc(reply.data(), reply.size());
    const size_t now = this->split ? reply.size() - 2 : reply.size();
    this->rx.assign(reply.begin(), reply.begin() + now);
    this->tail.assign(reply.begin() + now, reply.end());
  }
  size_t available() override { return this->rx.size(); }
  bool read_byte(uint8_t *byte) override {
    if (this->rx.empty())
      return false;
    *byte = this->rx.front();
    this->rx.pop_front();
    if (this->rx.empty())
      this->rx.swap(this->tail);  // Arrives after this read
    return true;
  }
};

circulation::Saved g_flash;
bool persist(const circulation::Saved &saved) {
  g_flash = saved;
  return true;
}

struct Device {
  Unit unit;
  ClimateMideaXYE climate;
  circulation::Controller controller;
  bool home{true};
  float control{21};
  float power{39};

  Device() {
    this->climate.set_uart_parent(&this->unit);
    this->climate.set_use_fahrenheit(false);
    this->climate.set_supported_modes(
        {CLIMATE_MODE_HEAT, CLIMATE_MODE_COOL, CLIMATE_MODE_DRY, CLIMATE_MODE_FAN_ONLY});
    this->climate.setup();
    g_flash = circulation::Saved::initial(CLIMATE_FAN_AUTO);
    this->controller.set_low_fan(CLIMATE_FAN_LOW);
    this->controller.begin(&g_flash, CLIMATE_FAN_AUTO, 16, 28, millis(), persist);
  }

  // The same steps as the lambdas in circulation.yaml.
  void step() {
    const auto &status = this->climate.get_unit_status();
    circulation::Inputs in;
    in.now = millis();
    in.enabled = true;
    in.home = this->home;
    in.control = this->control;
    in.power = this->power;
    in.strips = 0;
    in.climate_mode = static_cast<Mode>(this->climate.mode);
    in.fan_auto = this->climate.fan_mode.value_or(CLIMATE_FAN_AUTO) == CLIMATE_FAN_AUTO;
    in.climate_target = this->climate.target_temperature;
    in.reported = status.valid;
    in.reported_at = status.received_at;
    in.reported_mode = static_cast<Mode>(status.mode);
    in.reported_target = status.target;
    in.reported_target_at = status.target_received_at;
    in.reported_fan_valid = status.fan_valid;
    in.reported_fan = status.fan;
    in.reported_fan_at = status.fan_received_at;
    in.defrost = status.defrost;
    in.fault = status.error_flags != 0;
    in.sent = status.sent;
    in.sent_at = status.sent_at;
    const auto command = this->controller.step(in);
    if (command == circulation::Command::NONE)
      return;
    if (command == circulation::Command::RELEASED) {
      this->climate.fan_mode = CLIMATE_FAN_AUTO;
      return;
    }
    const bool circulate = command == circulation::Command::CIRCULATE;
    auto call = this->climate.make_call();
    call.set_mode(circulate ? CLIMATE_MODE_FAN_ONLY : static_cast<ClimateMode>(this->controller.mode()));
    call.set_fan_mode(circulate ? CLIMATE_FAN_LOW : static_cast<ClimateFanMode>(this->controller.fan()));
    call.set_target_temperature(this->controller.target());
    call.perform();
  }

  void user_mode(ClimateMode mode) {
    circulation::UserCall call;
    call.has_mode = true;
    call.mode = static_cast<Mode>(mode);
    const auto adjust = this->controller.on_user_call(call, millis());
    auto request = this->climate.make_call();
    request.set_mode(mode);
    if (adjust.fan)
      request.set_fan_mode(static_cast<ClimateFanMode>(this->controller.fan()));
    if (adjust.target)
      request.set_target_temperature(this->controller.target());
    request.perform();
  }

  void run(uint32_t seconds) {
    const uint32_t end = stub_millis + seconds * 1000;
    while (stub_millis != end) {
      stub_millis += 20;
      this->climate.stub_run_timeouts();
      if (stub_millis % 1000 == 0)
        this->climate.update();
      if (stub_millis % 1000 == 500)
        this->step();
    }
  }

  void circulate() {
    this->run(11 * 60);
    CHECK(this->controller.active() && this->unit.mode == OP_MODE_FAN && this->unit.fan == FAN_MODE_LOW);
  }
  bool heating() const {
    return this->unit.mode == OP_MODE_HEAT && this->unit.fan == FAN_MODE_AUTO && this->unit.target == 20 &&
           !this->controller.owned();
  }
};

void test_status_follows_the_unit() {
  Device d;
  d.run(5);
  const auto &status = d.climate.get_unit_status();
  CHECK(status.valid && status.mode == CLIMATE_MODE_HEAT && status.target == 20);
  CHECK(status.fan_valid && status.fan == CLIMATE_FAN_AUTO && !status.sent);

  // Queued but not yet sent: neither sent_at nor the reported state may change.
  auto call = d.climate.make_call();
  call.set_mode(CLIMATE_MODE_FAN_ONLY).set_fan_mode(CLIMATE_FAN_LOW).perform();
  CHECK(d.climate.mode == CLIMATE_MODE_FAN_ONLY && status.mode == CLIMATE_MODE_HEAT && !status.sent);
  d.run(5);
  CHECK(status.sent && status.mode == CLIMATE_MODE_FAN_ONLY && status.fan == CLIMATE_FAN_LOW);
  CHECK(status.received_at > status.sent_at && status.fan_received_at > status.sent_at);

  d.unit.target = 0xFF & ~0x40;
  d.run(5);
  CHECK(std::isnan(status.target));

  d.unit.fan = 0x07;  // An unknown fan value must not pass for Auto
  d.run(5);
  CHECK(!status.fan_valid);
  d.unit.fan = FAN_MODE_LOW;

  // A lost SET shows as a newer reply with the old mode.
  d.unit.target = 20;
  d.unit.drop_sets = 1;
  d.climate.make_call().set_mode(CLIMATE_MODE_HEAT).perform();
  d.run(5);
  CHECK(status.mode == CLIMATE_MODE_FAN_ONLY && status.received_at > status.sent_at);
}

void test_cycle() {
  for (bool split : {false, true}) {
    Device d;
    d.unit.split = split;
    d.circulate();
    CHECK(d.unit.target == 20 && d.unit.sets == 1);
    d.run(3600);
    CHECK(d.controller.active() && d.unit.sets == 1);
    d.control = 20;
    d.run(10);
    CHECK(d.heating() && d.unit.sets == 2);
  }
}

void test_dropped_sets() {
  Device d;
  d.unit.drop_sets = 2;
  d.circulate();
  d.unit.drop_sets = 2;
  d.control = 20;
  d.run(60);
  CHECK(d.heating());
}

void test_follow_me_traffic() {
  Device d;
  d.climate.set_follow_me_interval(5000);
  d.climate.do_follow_me(21);
  d.circulate();
  d.control = 20;
  d.unit.drop_sets = 1;
  d.run(40);
  CHECK(d.heating());
}

void test_dropped_takeover() {
  for (ClimateMode mode : {CLIMATE_MODE_OFF, CLIMATE_MODE_COOL, CLIMATE_MODE_DRY}) {
    Device d;
    d.circulate();
    d.unit.drop_sets = 5;
    d.user_mode(mode);
    d.control = 18;
    d.run(5 * 60);
    CHECK(d.climate.get_unit_status().mode == mode && !d.controller.owned());
  }
}

void test_other_controller() {
  Device d;
  d.circulate();
  const int sets = d.unit.sets;
  d.unit.mode = OP_MODE_OFF;
  d.run(3);
  d.control = 18;
  d.run(5 * 60);
  CHECK(d.unit.mode == OP_MODE_OFF && d.unit.sets == sets && !d.controller.owned());
}

void test_unknown_fan() {
  Device d;
  d.circulate();
  d.unit.fixed_fan = 0x07;
  d.control = 20;
  d.run(3 * 60);
  CHECK(d.unit.mode == OP_MODE_HEAT && d.controller.settings_fault());
  d.unit.fixed_fan = 0;
  d.run(5);
  CHECK(!d.controller.settings_fault());
}

void test_silence() {
  Device d;
  d.circulate();
  d.unit.silent = true;
  d.run(3 * 60);
  CHECK(d.controller.communication_fault() && d.controller.command_fault());
  d.unit.silent = false;
  d.run(2 * 60);
  CHECK(d.heating() && !d.controller.communication_fault());
}

}  // namespace

int main() {
  test_status_follows_the_unit();
  test_cycle();
  test_dropped_sets();
  test_follow_me_traffic();
  test_dropped_takeover();
  test_other_controller();
  test_unknown_fan();
  test_silence();
  std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
