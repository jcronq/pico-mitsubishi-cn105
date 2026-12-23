#pragma once
#include "Arduino.h"
struct IPAddress { String toString() const { return "10.0.0.9"; } };
enum { WL_CONNECTED = 3, WL_DISCONNECTED = 6, WIFI_STA = 1 };
struct FakeWiFi {
  bool apUp = true, hasIp = false, radio = false, routerAnswers = true;
  uint32_t timeout = 15000;
  int joins = 0;
  void mode(int) {}
  void setHostname(const char *) {}
  void setTimeout(uint32_t t) { timeout = t; }
  int status() { return hasIp ? WL_CONNECTED : WL_DISCONNECTED; }  // like the core: an address is enough
  int RSSI() { return -44; }
  IPAddress localIP() { return {}; }
  IPAddress gatewayIP() { return {}; }
  int ping(IPAddress) { if (apUp && routerAnswers) return 64; delay(timeout); return -1; }
  void beginNoBlock(const char *, const char *) {  // blocks, like the core
    joins++;
    hasIp = radio = false;
    if (apUp) { delay(2500); hasIp = radio = true; } else delay(timeout);
  }
};
extern FakeWiFi WiFi;
