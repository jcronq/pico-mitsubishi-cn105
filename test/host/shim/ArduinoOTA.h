#pragma once
#include <functional>
enum ota_error_t { OTA_AUTH_ERROR, OTA_BEGIN_ERROR, OTA_CONNECT_ERROR, OTA_RECEIVE_ERROR, OTA_END_ERROR };
struct FakeOta {
  std::function<void()> start, end, pending;
  std::function<void(unsigned, unsigned)> progress;
  std::function<void(ota_error_t)> error;
  void setHostname(const char *) {}
  void setPassword(const char *) {}
  void onStart(std::function<void()> f) { start = f; }
  void onEnd(std::function<void()> f) { end = f; }
  void onProgress(std::function<void(unsigned, unsigned)> f) { progress = f; }
  void onError(std::function<void(ota_error_t)> f) { error = f; }
  void begin(bool) {}
  void handle() { if (pending) { auto p = pending; pending = nullptr; p(); } }
};
extern FakeOta ArduinoOTA;
