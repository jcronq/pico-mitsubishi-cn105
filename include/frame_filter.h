#pragma once
// Lets only complete, checksum-valid CN105 frames through to SwiCago/HeatPump.
//
// The library must not see raw line noise: readPacket() copies header[4] (0..255)
// bytes into a 22-byte stack buffer without checking the length, and reads bytes
// that have not arrived yet as 0xff. Pure C++, no Arduino, tested on the host.

#include <stddef.h>
#include <stdint.h>

class FrameFilter {
 public:
  static const size_t MAX_DATA = 16;              // every reply we know has 1 or 16
  static const size_t MAX_FRAME = 5 + MAX_DATA + 1;

  void reset() { rawLen_ = 0; outHead_ = outTail_ = 0; }

  void push(uint8_t b) {
    raw_[rawLen_++] = b;
    parse();
  }

  size_t available() const { return outTail_ - outHead_; }
  int peek() const { return available() ? out_[outHead_] : -1; }
  int read() {
    if (!available()) return -1;
    int b = out_[outHead_++];
    if (outHead_ == outTail_) outHead_ = outTail_ = 0;
    return b;
  }

  uint32_t framesOk() const { return ok_; }
  uint32_t framesBad() const { return bad_; }

 private:
  // Drop `n` bytes, then everything up to the next possible start byte.
  void drop(size_t n) {
    while (n < rawLen_ && raw_[n] != 0xfc) n++;
    for (size_t i = n; i < rawLen_; i++) raw_[i - n] = raw_[i];
    rawLen_ -= n;
  }

  void parse() {
    if (raw_[0] != 0xfc) drop(0);
    while (rawLen_ >= 5) {
      bool headerOk = raw_[2] == 0x01 && raw_[3] == 0x30 && raw_[4] >= 1 && raw_[4] <= MAX_DATA &&
                      (raw_[1] == 0x61 || raw_[1] == 0x62 || raw_[1] == 0x7a || raw_[1] == 0x7b);
      if (!headerOk) { bad_++; drop(1); continue; }
      size_t len = 5 + raw_[4] + 1;
      if (rawLen_ < len) return;
      uint8_t sum = 0;
      for (size_t i = 0; i < len - 1; i++) sum += raw_[i];
      if ((uint8_t)(0xfc - sum) != raw_[len - 1]) { bad_++; drop(1); continue; }
      ok_++;
      if (outTail_ + len <= sizeof(out_)) {
        for (size_t i = 0; i < len; i++) out_[outTail_++] = raw_[i];
      }  // else: nobody is reading; losing a poll reply is harmless
      drop(len);
    }
  }

  uint8_t raw_[MAX_FRAME];
  size_t rawLen_ = 0;
  uint8_t out_[4 * MAX_FRAME];
  size_t outHead_ = 0, outTail_ = 0;
  uint32_t ok_ = 0, bad_ = 0;
};
