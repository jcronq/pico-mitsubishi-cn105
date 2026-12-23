// Runs the real SwiCago/HeatPump library and our recovery code against a
// simulated heat pump, on simulated time. Build and run: test/host/run.sh
#include "cn105_link.h"
#include "fake_unit.h"

struct Rig {
  FakeUnit unit;
  uint8_t reboots = 0;
  Cn105Link *link = nullptr;
  int bootCount = 0;
  std::vector<uint64_t> rebootTimes;
  uint64_t longestBlock = 0;

  Rig() { boot(); }
  ~Rig() { delete link; }
  void boot() {
    delete link;
    unit.end();
    link = new Cn105Link(unit, reboots, clock64);
    link->begin([]() {});
    bootCount++;
  }
  void run(uint64_t ms) {
    uint64_t end = nowMs + ms;
    while (nowMs < end) {
      uint64_t t0 = nowMs;
      Supervisor::Action a = link->service(true);
      if (nowMs - t0 > longestBlock) longestBlock = nowMs - t0;
      if (a == Supervisor::REBOOT) { rebootTimes.push_back(nowMs); nowMs += 15000; boot(); }
      nowMs += 5;
    }
  }
  bool good() { return link->connected() && link->hp.getRoomTemperature() == unit.room; }
};
static const uint64_t S = 1000, MIN = 60 * S, H = 60 * MIN;

#define TEST(name) static void name()
TEST(good_unit) {
  Rig r;
  r.run(30 * S);
  CHECK(r.good());
  CHECK(r.link->hp.getTemperature() == 10);
  r.run(3 * 24 * H);
  CHECK(r.good());
  CHECK(r.unit.connects == 1);
  CHECK(r.bootCount == 1);
  CHECK(r.link->readingAge() < 10 * (int64_t)S);
  r.unit.room = 17;
  r.run(30 * S);
  CHECK(r.link->hp.getRoomTemperature() == 17);
}
TEST(wifi_outage_blocks_loop) {  // the failure of 15 Nov and 16 Dec
  Rig r;
  r.run(30 * S);
  nowMs += 40 * S;
  r.unit.dropConnects = 1;       // and the unit misses the first hello
  r.run(60 * S);
  CHECK(r.good());
  CHECK(r.bootCount == 1);
}
TEST(silent_from_boot) {
  Rig r;
  r.unit.mode = FakeUnit::SILENT;
  uint64_t t0 = nowMs;
  r.run(4 * 24 * H);
  CHECK(!r.link->connected() && r.link->readingAge() == -1);
  // 10 min, 30 min, 2 h, 6 h, then daily: never a tight loop
  uint64_t want[] = {10 * MIN, 30 * MIN, 2 * H, 6 * H, 24 * H, 24 * H, 24 * H};
  CHECK(r.rebootTimes.size() == 7);
  uint64_t prev = t0;
  for (size_t i = 0; i < r.rebootTimes.size() && i < 7; i++) {
    uint64_t d = r.rebootTimes[i] - prev;
    CHECK(d >= want[i] && d < want[i] + MIN);
    prev = r.rebootTimes[i];
  }
  CHECK(r.longestBlock < 3500);  // HTTP and OTA are served in between
}
TEST(dies_midway_and_comes_back) {
  Rig r;
  r.run(1 * H);
  r.unit.mode = FakeUnit::SILENT;
  r.run(20 * S);
  CHECK(!r.link->connected());
  CHECK(!r.link->settingsFresh() && !r.link->roomTempFresh());
  CHECK(r.link->readingAge() >= 10 * (int64_t)S);
  r.run(5 * MIN);
  CHECK(r.link->readingAge() >= 5 * (int64_t)MIN);
  r.unit.mode = FakeUnit::GOOD;
  r.unit.room = 8;
  r.run(1 * MIN);
  CHECK(r.good());
  CHECK(r.bootCount == 1);
}
TEST(back_after_days_then_stable) {
  Rig r;
  r.run(1 * H);
  r.unit.mode = FakeUnit::SILENT;
  r.run(3 * 24 * H);
  CHECK(r.reboots >= 5);
  r.unit.mode = FakeUnit::GOOD;
  r.run(2 * MIN);
  CHECK(r.good());
  CHECK(r.reboots >= 5);  // not forgotten on the first good reading
  r.run(11 * MIN);
  CHECK(r.reboots == 0);
}
TEST(garbled) {
  Rig r;
  r.unit.mode = FakeUnit::GARBLED;
  r.run(6 * H);
  CHECK(r.link->port.filter().framesBad() > 0);
  r.unit.mode = FakeUnit::GOOD;
  r.run(2 * MIN);
  CHECK(r.good());
}
TEST(noise_only) {
  Rig r;
  r.unit.mode = FakeUnit::NOISE;
  r.run(2 * H);
  CHECK(!r.link->connected());
  r.unit.mode = FakeUnit::GOOD;
  r.run(2 * MIN);
  CHECK(r.good());
}
TEST(answers_hello_but_no_data) {
  Rig r;
  r.unit.mode = FakeUnit::ACK_ONLY;
  r.run(15 * MIN);
  CHECK(!r.link->connected());
  CHECK(r.rebootTimes.size() == 1);  // must not count as recovered
}
TEST(millis_wraps) {
  uint64_t keep = nowMs;
  nowMs = 0xffffffffull - 20 * S;
  {
    Rig r;
    r.run(2 * MIN);
    CHECK(r.good());
    CHECK(r.unit.connects <= 2);
    r.run(1 * H);
    CHECK(r.good());
  }
  nowMs += keep;
}
TEST(never_writes_by_itself) {
  Rig r;
  srand(7);
  for (int i = 0; i < 300; i++) {
    r.unit.mode = (FakeUnit::Mode)(rand() % 5);
    r.unit.setpoint = 10 + rand() % 12;  // someone uses the remote
    r.unit.dropConnects = rand() % 3;
    r.run((rand() % 900) * S);
    if (rand() % 4 == 0) nowMs += (rand() % 60) * S;
    if (rand() % 9 == 0) r.boot();
  }
  CHECK(r.unit.writes.empty());
  CHECK(r.unit.openWhileOpen == 0);
  CHECK(r.unit.baud == 2400);
  r.unit.mode = FakeUnit::GOOD;
  r.unit.dropConnects = 0;
  r.run(2 * MIN);
  CHECK(r.good());
}
TEST(command_sends_only_what_was_asked) {  // the sequence of handleCommand()
  Rig r;
  r.run(1 * MIN);
  r.unit.setpoint = 21;  // changed on the remote
  r.run(30 * S);
  r.link->hp.setSettings(r.link->hp.getSettings());
  r.link->hp.setFanSpeed("QUIET");
  r.link->hp.update();
  CHECK(r.unit.writes.size() == 1);
  CHECK(r.unit.writes[0][6] == 0x08 && r.unit.writes[0][7] == 0);  // fan only
  CHECK(r.unit.setpoint == 21);
}
TEST(wifi_schedule) {
  static const uint32_t steps[] = {600, 1800, 3600, 7200};
  static const SupervisorConfig c = {10000, 20000, 600000, 60000, 600000, steps, 4};
  uint8_t n = 0;
  Supervisor s(c, n);
  CHECK(s.poll(0, false, true) == Supervisor::RETRY);  // boot: at once
  s.poll(5 * S, true, true);
  CHECK(s.poll(100 * S, false, true) == Supervisor::NONE);  // short drop: wait
  CHECK(s.poll(109 * S, false, true) == Supervisor::NONE);
  CHECK(s.poll(110 * S, false, true) == Supervisor::RETRY);
  CHECK(s.poll(120 * S, false, true) == Supervisor::NONE);
  CHECK(s.poll(700 * S, false, false) != Supervisor::REBOOT);  // not allowed (on trial)
  CHECK(s.poll(700 * S, false, true) == Supervisor::REBOOT);
  CHECK(n == 1);
}

int main() {
#define RUN(t) testName = #t; { int f = failures; t(); printf("%s %s\n", f == failures ? "ok  " : "FAIL", #t); }
  RUN(good_unit) RUN(wifi_outage_blocks_loop) RUN(silent_from_boot) RUN(dies_midway_and_comes_back)
  RUN(back_after_days_then_stable) RUN(garbled) RUN(noise_only) RUN(answers_hello_but_no_data)
  RUN(millis_wraps) RUN(never_writes_by_itself) RUN(command_sends_only_what_was_asked) RUN(wifi_schedule)
  printf("%d failure(s)\n", failures);
  return failures != 0;
}
