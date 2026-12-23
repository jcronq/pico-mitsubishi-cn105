#pragma once
// Decides when to retry a link and when to give up and reboot the Pico.
// Used for both the CN105 link and WiFi. Pure logic, tested on the host.
//
// Reboots back off: the n-th reboot in a row needs the link to have been down
// for rebootAfterS[n], and the last step repeats. The count lives outside (it
// has to survive the reboot) and is cleared once the link was up for stableMs.

#include <stdint.h>

struct SupervisorConfig {
  uint32_t firstRetryMs;     // wait after a drop before the first retry
  uint32_t retryMs;          // between retries...
  uint32_t slowAfterMs;      // ...until down for this long,
  uint32_t slowRetryMs;      // then this
  uint32_t stableMs;         // up this long = recovered, forget past reboots
  const uint32_t *rebootAfterS;
  uint8_t rebootSteps;
};

class Supervisor {
 public:
  enum Action { NONE, RETRY, REBOOT };

  Supervisor(const SupervisorConfig &c, uint8_t &rebootCount) : c_(c), reboots_(rebootCount) {}

  Action poll(uint64_t now, bool up, bool rebootAllowed) {
    if (up) {
      if (!up_) { up_ = true; since_ = now; ups_++; }
      if (reboots_ && now - since_ >= c_.stableMs) reboots_ = 0;
      return NONE;
    }
    if (up_ || !started_) {
      // At boot there is nothing to wait for: try at once.
      nextTry_ = now + (started_ ? c_.firstRetryMs : 0);
      started_ = true;
      up_ = false;
      since_ = now;
    }
    if (rebootAllowed && now - since_ >= rebootAfterMs()) {
      if (reboots_ < 255) reboots_++;
      return REBOOT;
    }
    if (now >= nextTry_) {
      nextTry_ = now + (now - since_ >= c_.slowAfterMs ? c_.slowRetryMs : c_.retryMs);
      retries_++;
      return RETRY;
    }
    return NONE;
  }

  bool up() const { return up_; }
  uint64_t since() const { return since_; }
  uint32_t ups() const { return ups_; }
  uint32_t retries() const { return retries_; }
  uint8_t reboots() const { return reboots_; }
  uint64_t rebootAfterMs() const {
    uint8_t i = reboots_ < c_.rebootSteps ? reboots_ : c_.rebootSteps - 1;
    return (uint64_t)c_.rebootAfterS[i] * 1000;
  }

 private:
  const SupervisorConfig &c_;
  uint8_t &reboots_;
  bool started_ = false, up_ = false;
  uint64_t since_ = 0, nextTry_ = 0;
  uint32_t ups_ = 0, retries_ = 0;
};
