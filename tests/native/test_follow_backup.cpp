#include "../../examples/fallback/follow_backup.h"
#include <cassert>

int main() {
  follow_backup::Controller c;
  assert(std::isnan(c.read(0, -1)));
  c.sample(0, 24.1f);
  assert(c.read(0, -1) == 23);
  // Stale restored median, then two plausible reports.
  c.heartbeat(1000, 21, 20.5f, -1);
  c.heartbeat(31000, 21, 20.5f, -1);
  assert(!c.primary);
  c.heartbeat(61000, 24, 23.8f, -1);
  assert(!c.primary);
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
  c.heartbeat(30000, NAN, 20, -1);
  assert(std::isnan(c.read(30000, -1)));
}
