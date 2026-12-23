#pragma once

#include <cmath>
#include <cstdint>

namespace follow_backup {
struct Controller {
  uint32_t received = 0, sampled = 0;
  float control = NAN, probe = NAN, held = NAN;
  bool candidate = false, primary = false, local = false;

  static bool valid(float t) { return t >= 10 && t <= 35; }
  void sample(uint32_t now, float value) {
    sampled = now;
    probe = value;
    local = valid(value);
    if (!local) held = NAN;
  }

  void heartbeat(uint32_t now, float value, float house, float offset) {
    expire(now);
    if (!valid(value) || !valid(house) || std::fabs(value - house) > 1 ||
        (!primary && local && std::fabs(probe + offset - house) > 2)) {
      primary = candidate = false;
      return;
    }
    if (candidate && now - received < 20000u) return;
    primary = candidate;
    candidate = true;
    received = now;
    control = value;
  }

  void expire(uint32_t now) {
    if (candidate && now - received >= 120000u) primary = candidate = false;
    if (local && now - sampled >= 150000u) {
      local = false;
      held = NAN;
    }
  }

  float read(uint32_t now, float offset) {
    expire(now);
    if (primary) {
      held = NAN;
      return control;
    }
    if (!local) return NAN;
    const float t = probe + offset;
    // Hold the rounded degree until 0.2 C past the rounding boundary.
    if (!std::isfinite(held) || std::fabs(t - held) >= 0.7f)
      held = std::round(t);
    return held;
  }
};

inline Controller &controller() {
  static Controller instance;
  return instance;
}
}  // namespace follow_backup
