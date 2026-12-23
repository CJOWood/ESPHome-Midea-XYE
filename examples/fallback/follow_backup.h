#pragma once

#include <cmath>
#include <cstdint>

namespace follow_backup {
/// Plausible range for any room temperature, in Celsius.
constexpr float MIN_TEMP = 10.0f, MAX_TEMP = 35.0f;
/// Largest accepted gap between the rounded control value and the house median.
constexpr float MAX_CONTROL_GAP = 1.0f;
/// Gap between the corrected probe and the house median that counts as a mismatch.
constexpr float MAX_PROBE_GAP = 2.0f;
/// Reports closer together than this count once.
constexpr uint32_t MIN_REPORT_SPACING_MS = 20000;
/// Home Assistant is lost after this long without a valid report.
constexpr uint32_t REPORT_TIMEOUT_MS = 120000;
/// The probe is lost after this long without a valid sample.
constexpr uint32_t PROBE_TIMEOUT_MS = 150000;
/// Consecutive valid reports needed to return to Home Assistant.
constexpr uint8_t RECOVERY_REPORTS = 2;
/// The same, while the probe disagrees with the house median.
constexpr uint8_t RECOVERY_REPORTS_MISMATCH = 5;

struct Controller {
  uint32_t received = 0, sampled = 0;
  float control = NAN, house = NAN, probe = NAN, held = NAN;
  uint8_t reports = 0;
  bool primary = false, local = false;

  static bool valid(float t) { return t >= MIN_TEMP && t <= MAX_TEMP; }

  // An invalid sample is treated as missing: the last good one stays in use until it expires.
  void sample(uint32_t now, float value) {
    if (!valid(value)) return;
    sampled = now;
    probe = value;
    local = true;
  }

  void heartbeat(uint32_t now, float value, float median, float offset) {
    expire(now);
    if (!valid(value) || !valid(median) || std::fabs(value - median) > MAX_CONTROL_GAP) {
      // While in use, a bad report is treated as missing. During recovery it restarts the count.
      if (!primary) reports = 0;
      return;
    }
    if (reports > 0 && now - received < MIN_REPORT_SPACING_MS) return;
    received = now;
    control = value;
    house = median;
    if (reports < RECOVERY_REPORTS_MISMATCH) reports++;
    // The probe can delay recovery but never block it: one probe must not outvote the house.
    if (reports >= (mismatch(offset) ? RECOVERY_REPORTS_MISMATCH : RECOVERY_REPORTS)) primary = true;
  }

  bool mismatch(float offset) const {
    return reports > 0 && local && std::fabs(probe + offset - house) > MAX_PROBE_GAP;
  }

  void expire(uint32_t now) {
    if (reports > 0 && now - received >= REPORT_TIMEOUT_MS) {
      primary = false;
      reports = 0;
    }
    if (local && now - sampled >= PROBE_TIMEOUT_MS) {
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
