#pragma once
// Simulated time and a simulated heat pump, shared by the host tests.
#include <deque>
#include <vector>

#include "Arduino.h"

static uint64_t nowMs = 0;
unsigned long millis() { return (uint32_t)nowMs; }  // wraps like the real one
uint64_t time_us_64() { return nowMs * 1000; }
static uint64_t clock64() { return nowMs; }

static int failures = 0;
static const char *testName = "";
#define CHECK(c) do { if (!(c)) { failures++; printf("  FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, testName, #c); } } while (0)

// SerialPIO as it behaves on the chip, with the heat pump at the other end.
class FakeUnit : public HardwareSerial {
 public:
  enum Mode { GOOD, SILENT, GARBLED, ACK_ONLY, NOISE } mode = GOOD;
  float room = 13.5, setpoint = 10;
  int connects = 0, polls = 0, dropConnects = 0;
  std::vector<std::vector<uint8_t>> writes;  // SET packets: must stay empty without a command
  bool open = false;
  int openWhileOpen = 0;
  unsigned long baud = 0;

  void begin(unsigned long b) override { begin(b, 0); }
  void begin(unsigned long b, uint16_t cfg) override {
    if (open) openWhileOpen++;  // on the chip: leaked state machines, then a freeze
    CHECK(cfg == SERIAL_8E1);
    open = true; baud = b; rx.clear(); tx.clear();
  }
  void end() override { open = false; }
  int available() override {
    if (mode == NOISE && rand() % 3 == 0) rx.push_back({nowMs, (uint8_t)(rand() % 4 ? rand() : 0xfc)});
    int n = 0;
    for (auto &b : rx) n += b.first <= nowMs;
    return n;
  }
  int peek() override { return available() ? rx.front().second : -1; }
  int read() override { if (!available()) return -1; int b = rx.front().second; rx.pop_front(); return b; }
  void flush() override {}
  using Print::write;
  size_t write(uint8_t b) override {
    CHECK(open);
    if (baud != 2400) return 1;  // the unit hears garbage
    tx.push_back(b);
    if (tx[0] != 0xfc) { tx.clear(); return 1; }
    if (tx.size() >= 5 && tx.size() == 6u + tx[4]) { onFrame(tx); tx.clear(); }
    return 1;
  }
  operator bool() override { return open; }

 private:
  std::deque<std::pair<uint64_t, uint8_t>> rx;
  std::vector<uint8_t> tx;
  void onFrame(const std::vector<uint8_t> &f) {
    if (mode == SILENT || mode == NOISE) return;
    std::vector<uint8_t> d(16, 0);
    if (f[1] == 0x5a) {
      connects++;
      if (dropConnects) { dropConnects--; return; }
      reply(0x7a, {0});
    } else if (mode == ACK_ONLY) {
      return;
    } else if (f[1] == 0x42) {
      polls++;
      d[0] = f[5];
      if (f[5] == 2) { d[3] = 1; d[4] = 1; d[7] = 7; d[10] = 0x0c; d[11] = setpoint * 2 + 128; }
      if (f[5] == 3) d[6] = room * 2 + 128;
      reply(0x62, d);
    } else if (f[1] == 0x41) {
      writes.push_back(f);
      if (f[6] & 4) setpoint = (f[19] - 128) / 2.0f;
      reply(0x61, d);
    }
  }
  void reply(uint8_t type, std::vector<uint8_t> d) {
    std::vector<uint8_t> f = {0xfc, type, 1, 0x30, (uint8_t)d.size()};
    f.insert(f.end(), d.begin(), d.end());
    uint8_t s = 0;
    for (uint8_t b : f) s += b;
    f.push_back(0xfc - s);
    uint64_t t = nowMs + 30;
    for (uint8_t b : f) {
      t += 5;
      if (mode == GARBLED) {
        if (rand() % 4 == 0) continue;             // lost byte (parity error)
        if (rand() % 3 == 0) b = rand();
      }
      rx.push_back({t, b});
    }
  }
};

static void (*onTime)() = nullptr;  // runs every simulated millisecond of a delay
void delay(unsigned long ms) {
  if (!onTime) { nowMs += ms; return; }
  while (ms--) { nowMs++; onTime(); }
}
