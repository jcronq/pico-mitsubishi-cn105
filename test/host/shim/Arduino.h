#pragma once
// Just enough Arduino for HeatPump.cpp and cn105_link.h, on simulated time.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>

typedef uint8_t byte;
#define SERIAL_8E1 0x0413
unsigned long millis();
uint64_t time_us_64();
void delay(unsigned long ms);

class Print {
 public:
  virtual ~Print() {}
  virtual size_t write(uint8_t) = 0;
  size_t write(const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) write(b[i]); return n; }
};
class HardwareSerial : public Print {
 public:
  virtual void begin(unsigned long) = 0;
  virtual void begin(unsigned long, uint16_t) = 0;
  virtual void end() = 0;
  virtual int available() = 0;
  virtual int peek() = 0;
  virtual int read() = 0;
  virtual void flush() = 0;
  using Print::write;
  virtual operator bool() = 0;
};

// ---- the rest is for test_main.cpp ----
#include <stdarg.h>
#include <string>
#include <algorithm>
using std::min;
typedef uint8_t pin_size_t;
#define PROGMEM
class __FlashStringHelper;

class String {
 public:
  String(const char *p = "") : s(p ? p : "") {}
  String(const std::string &p) : s(p) {}
  const char *c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
  bool concat(const char *p) { s += p; return true; }
  bool concat(const char *p, size_t n) { s.append(p, n); return true; }
  bool concat(char c) { s += c; return true; }
  bool reserve(size_t) { return true; }
  String substring(size_t a, size_t b) const { return s.substr(a, b - a); }
  void replace(const char *a, const char *b) {
    for (size_t p = 0; (p = s.find(a, p)) != std::string::npos; p += strlen(b)) s.replace(p, strlen(a), b);
  }
  bool operator==(const String &o) const { return s == o.s; }
  std::string s;
};
inline String operator+(const String &a, const char *b) { return a.s + b; }
inline String operator+(const String &a, const String &b) { return a.s + b.s; }

struct FakeSerial { void begin(long) {} void printf(const char *, ...) {} void println(const char * = "") {} };
extern FakeSerial Serial;
#ifndef __APPLE__
inline size_t strlcpy_(char *d, const char *s, size_t n) { size_t l = strlen(s); if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; } return l; }
#define strlcpy strlcpy_
#endif
struct Rp2040 { void reboot(); void wdt_begin(uint32_t); int getFreeHeap() { return 100000; } };
extern Rp2040 rp2040;
struct repeating_timer {};
bool add_repeating_timer_ms(int32_t, bool (*)(repeating_timer *), void *, repeating_timer *);
#define __not_in_flash_func(f) f
