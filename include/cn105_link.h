#pragma once
// The CN105 link: SwiCago/HeatPump on top of a port that can be reopened safely,
// plus the recovery schedule. No WiFi or RP2040 code, so the host tests run this
// file and the real library against a simulated heat pump.
//
// Why the link used to die for good (reproduced in test/emu/old_firmware.mjs):
// when loop() was blocked for more than 10 s, e.g. by a WiFi outage, hp.sync()
// saw stale data and called its own connect(NULL). That path
//   1. opened the SerialPIO port again without closing it. Two PIO state
//      machines leaked, and the old receiver kept its interrupt armed with
//      nobody emptying it: if the heat pump answered, the board froze.
//   2. on a missed answer switched the library to 9600 baud. Our own retries
//      used retry=false, which never switches back, so every later attempt
//      talked 9600 to a 2400 baud unit. Only a reboot fixed it.
// Both are now impossible: Cn105Port ignores the library's baud rate and always
// closes before it opens, and sync() is never called with stale data.

#include <Arduino.h>
#include <HeatPump.h>

#include "config.h"
#include "frame_filter.h"
#include "supervisor.h"

class Cn105Port : public HardwareSerial {
 public:
  explicit Cn105Port(HardwareSerial &raw) : raw_(raw) {}

  void begin(unsigned long) override { begin(0, SERIAL_8E1); }
  void begin(unsigned long, uint16_t config) override {
    raw_.end();
    raw_.begin(CN105_BAUD, config);  // the library's idea of the baud rate is ignored
    filter_.reset();
    opens_++;
  }
  void end() override { raw_.end(); }
  int available() override { pump(); return filter_.available(); }
  int peek() override { pump(); return filter_.peek(); }
  int read() override { pump(); return filter_.read(); }
  void flush() override { raw_.flush(); }
  size_t write(uint8_t b) override { return raw_.write(b); }
  using Print::write;
  operator bool() override { return (bool)raw_; }

  const FrameFilter &filter() const { return filter_; }
  uint32_t opens() const { return opens_; }
  uint32_t bytes() const { return bytes_; }

 private:
  void pump() {
    while (raw_.available() > 0) {
      int b = raw_.read();
      if (b < 0) break;
      bytes_++;
      filter_.push((uint8_t)b);
    }
  }
  HardwareSerial &raw_;
  FrameFilter filter_;
  uint32_t opens_ = 0, bytes_ = 0;
};

class Cn105Link {
 public:
  // The library gives up on its own after 10 s without a valid reply and then
  // takes the broken path above, so this must stay below 10 s.
  static const uint32_t DEAD_MS = 9000;
  // Each kind of reading comes round every 12-18 s. Older than this = not fresh.
  static const uint32_t FRESH_MS = 60000;

  static const SupervisorConfig &config() {
    static const uint32_t steps[] = {600, 1800, 7200, 21600, 86400};  // 10 min, 30 min, 2 h, 6 h, daily
    static const SupervisorConfig c = {0, 30000, 600000, 60000, 600000, steps, 5};
    return c;
  }

  Cn105Link(HardwareSerial &raw, uint8_t &rebootCount, uint64_t (*clock)())
      : port(raw), sup(config(), rebootCount), clock_(clock) { self_ = this; }

  void begin(void (*onSettingsChanged)()) {
    hp.setSettingsChangedCallback(onSettingsChanged);
    hp.setPacketCallback(onPacket);
  }

  // Call often. Only ever reads from the heat pump. Blocks about 3 s on a retry.
  Supervisor::Action service(bool rebootAllowed) {
    uint64_t now = clock_();
    if (open_ && now - lastFrame_ > DEAD_MS) open_ = false;
    Supervisor::Action a = sup.poll(now, open_ && gotData_, rebootAllowed);
    // open_ without data yet: the unit just said hello, give it DEAD_MS to talk.
    if (a == Supervisor::RETRY && !open_) connect();
    else if (open_ && now - lastSync_ >= SYNC_INTERVAL_MS) {
      lastSync_ = now;
      hp.sync();
    }
    return a;
  }

  // One step towards a fresh settings packet; false if the link is not usable.
  bool pumpSettings() {
    if (!open_ || clock_() - lastFrame_ > DEAD_MS) return false;
    hp.sync(hp.RQST_PKT_SETTINGS);
    return true;
  }

  // True only while the unit is really answering and its settings are current.
  bool connected() const { return open_ && settingsFresh(); }
  bool settingsFresh() const { return fresh(settingsAt_); }
  bool roomTempFresh() const { return fresh(roomAt_); }
  bool operatingFresh() const { return fresh(statusAt_); }

  // Age in ms of the last valid reading of any kind; -1 = none since boot.
  int64_t readingAge() const { return lastData_ ? (int64_t)(clock_() - lastData_) : -1; }
  int64_t age(uint64_t at) const { return at ? (int64_t)(clock_() - at) : -1; }
  uint64_t settingsAt() const { return settingsAt_; }
  uint64_t roomTempAt() const { return roomAt_; }
  uint32_t attempts() const { return attempts_; }

  HeatPump hp;
  Cn105Port port;
  Supervisor sup;

 private:
  bool fresh(uint64_t at) const {
    return open_ && at && at >= openedAt_ && clock_() - at <= FRESH_MS;
  }

  void connect() {
    attempts_++;
    gotData_ = false;
    open_ = hp.connect(&port, false);  // full close + open of the port, then CONNECT
    openedAt_ = lastFrame_ = clock_();
  }

  // Runs for every valid frame, before the library parses it.
  static void onPacket(byte *p, unsigned int len, char *dir) {
    if (len < 6 || strcmp(dir, "packetRecv") != 0) return;
    uint64_t now = self_->clock_();
    self_->lastFrame_ = now;
    if (p[1] != 0x62) return;
    self_->gotData_ = true;
    self_->lastData_ = now;
    if (p[5] == 0x02) self_->settingsAt_ = now;
    if (p[5] == 0x03) self_->roomAt_ = now;
    if (p[5] == 0x06) self_->statusAt_ = now;
  }

  static inline Cn105Link *self_ = nullptr;
  uint64_t (*clock_)();
  bool open_ = false, gotData_ = false;
  uint64_t openedAt_ = 0, lastFrame_ = 0, lastData_ = 0, lastSync_ = 0;
  uint64_t settingsAt_ = 0, roomAt_ = 0, statusAt_ = 0;
  uint32_t attempts_ = 0;
};
