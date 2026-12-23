#pragma once
// What must survive a reboot but not a power cycle, in watchdog scratch
// registers 0..2 (the SDK uses 4..7), plus the watchdog itself.

#include <Arduino.h>
#include <hardware/watchdog.h>

// Why we are about to reboot. NONE + a watchdog reset = hang or crash.
enum PlannedReset : uint8_t {
  PLAN_NONE, PLAN_REQUESTED, PLAN_LINK, PLAN_WIFI, PLAN_OTA, PLAN_OTA_FAILED,
  PLAN_ROLLBACK, PLAN_TRIAL, PLAN_SAFE_EXIT, PLAN_SILENCE, PLAN_COUNT
};

struct BootState {
  uint32_t boots = 0;
  uint8_t linkReboots = 0;   // in a row, see Supervisor
  uint8_t wifiReboots = 0;
  uint8_t crashes = 0;       // in a row, cleared after 30 min of uptime
  const char *resetReason = "unknown";

  void load() {
    static const char *const NAMES[PLAN_COUNT] = {"", "requested", "link_recovery", "wifi_recovery",
        "ota", "ota_failed", "rollback", "trial_timeout", "safe_mode_exit", "no_requests"};
    uint8_t plan = PLAN_NONE;
    bool powerOn = watchdog_hw->scratch[0] != MAGIC;
    if (!powerOn) {
      boots = watchdog_hw->scratch[1];
      uint32_t w = watchdog_hw->scratch[2];
      linkReboots = w; wifiReboots = w >> 8; crashes = w >> 16; plan = w >> 24;
    }
    boots++;
    if (powerOn) resetReason = "power_on";
    else if (plan > PLAN_NONE && plan < PLAN_COUNT) resetReason = NAMES[plan];
    else if (watchdog_hw->reason & WATCHDOG_REASON_TIMER_BITS) {
      resetReason = "watchdog";
      if (crashes < 255) crashes++;
    } else resetReason = "soft";
    save();
  }

  void save(PlannedReset plan = PLAN_NONE) {
    watchdog_hw->scratch[1] = boots;
    watchdog_hw->scratch[2] = linkReboots | wifiReboots << 8 | crashes << 16 | (uint32_t)plan << 24;
    watchdog_hw->scratch[0] = MAGIC;
  }

  void __attribute__((noreturn)) reboot(PlannedReset plan) {
    save(plan);
    delay(100);
    rp2040.reboot();
    while (true) {}
  }

 private:
  static const uint32_t MAGIC = 0xC105B008u;
};

// The hardware watchdog can wait at most 8.3 s, but some library calls block for
// longer (sending to a client that vanished: 5 s per write; a WiFi join). So a
// timer interrupt feeds it, but only while loop() has checked in within
// LOOP_LIMIT_MS. A stuck loop is reset after at most LOOP_LIMIT_MS + 8 s; a CPU
// that no longer runs the timer interrupt, after 8 s.
namespace Watchdog {
static const uint32_t HW_MS = 8000;
static const uint32_t LOOP_LIMIT_MS = 25000;
static volatile uint32_t lastKick;
static struct repeating_timer timer;

static inline void kick() { lastKick = millis(); }

static bool __not_in_flash_func(onTimer)(struct repeating_timer *) {
  if (millis() - lastKick < LOOP_LIMIT_MS) watchdog_update();
  return true;
}

static inline void begin() {
  kick();
  rp2040.wdt_begin(HW_MS);
  add_repeating_timer_ms(-1000, onTimer, nullptr, &timer);
}
}  // namespace Watchdog
