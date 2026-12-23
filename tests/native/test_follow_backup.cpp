#include "../../examples/fallback/follow_backup.h"
#include <cassert>

int main() {
  follow_backup::Controller c;
  assert(std::isnan(c.read(0, -1)));
  c.sample(0, 24.1f);
  assert(c.read(0, -1) == 23);
  // A median that disagrees with the probe needs more than two reports.
  c.heartbeat(1000, 21, 20.5f, -1);
  c.heartbeat(31000, 21, 20.5f, -1);
  assert(!c.primary && c.mismatch(-1));
  c.heartbeat(61000, 24, 23.8f, -1);
  assert(c.primary && !c.mismatch(-1));
  c.heartbeat(91000, 24, 23.8f, -1);
  assert(c.read(91000, -1) == 24);
  c.sample(180000, 22);
  assert(c.read(210999, -1) == 24);
  assert(c.read(211000, -1) == 21);
  c.sample(220000, 22.6f);
  assert(c.read(220000, -1) == 21);
  c.sample(230000, 22.75f);
  assert(c.read(230000, -1) == 22);
  c.sample(240000, 22.4f);
  assert(c.read(240000, -1) == 22);
  c.sample(250000, 22.25f);
  assert(c.read(250000, -1) == 21);
  assert(std::isnan(c.read(400000, -1)));
  c.sample(401000, 85);
  assert(std::isnan(c.read(401000, -1)));
  c.heartbeat(0xffff8000u, 20, 20, -1);
  c.heartbeat(0, 20, 20, -1);
  assert(c.read(5000, -1) == 20);
  // Bad reports while in use count as missing and do not extend the timeout.
  c.heartbeat(30000, NAN, 20, -1);
  c.heartbeat(60000, 20, 25, -1);
  assert(c.read(119999, -1) == 20);
  assert(std::isnan(c.read(120000, -1)));

  // A stuck but plausible probe delays Home Assistant, it does not block it.
  follow_backup::Controller stuck;
  stuck.sample(0, 24.5f);
  for (uint32_t i = 0; i < 4; i++) stuck.heartbeat(i * 30000, 21, 21, -1);
  assert(!stuck.primary && stuck.read(90000, -1) == 24);
  stuck.sample(120000, 24.5f);
  stuck.heartbeat(120000, 21, 21, -1);
  assert(stuck.read(120000, -1) == 21 && stuck.mismatch(-1));

  // Duplicate reports count once, and a bad report restarts recovery.
  follow_backup::Controller recovery;
  recovery.heartbeat(0, 21, 21, -1);
  recovery.heartbeat(19999, 21, 21, -1);
  assert(!recovery.primary);
  recovery.heartbeat(30000, 21, 25, -1);
  recovery.heartbeat(60000, 21, 21, -1);
  assert(!recovery.primary);
  recovery.heartbeat(90000, 21, 21, -1);
  assert(recovery.primary);

  // One failed probe read keeps the last good sample until it expires.
  follow_backup::Controller glitch;
  glitch.sample(0, 22);
  glitch.sample(60000, NAN);
  glitch.sample(120000, 85);
  assert(glitch.read(149999, -1) == 21);
  assert(std::isnan(glitch.read(150000, -1)));
}
