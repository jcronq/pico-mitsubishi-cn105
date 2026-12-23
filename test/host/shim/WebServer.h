#pragma once
#include <functional>
#include <map>
#include "WiFi.h"
enum { HTTP_GET, HTTP_POST, DIGEST_AUTH };
struct FakeClient { IPAddress remoteIP() { return {}; } };
struct WebServer {
  explicit WebServer(int) {}
  std::map<std::string, std::function<void()>> routes;
  std::string request, body, reply;   // one request at a time, e.g. "0/status"
  int code = 0, sendBlocksMs = 0;
  bool authorized = false;
  void on(const char *p, int m, std::function<void()> f) { routes[std::to_string(m) + p] = f; }
  void onNotFound(std::function<void()>) {}
  void begin() {}
  void handleClient() { if (request.empty()) return; std::string r = request; request.clear(); delay(4); routes.at(r)(); }
  bool hasArg(const char *) { return !body.empty(); }
  String arg(const char *) { return body; }
  FakeClient client() { return {}; }
  void sendHeader(const char *, const char *) {}
  void send(int c, const char *, const String &b) { code = c; reply = b.s; delay(sendBlocksMs); }
  bool authenticate(const char *, const char *) { return authorized; }
  void requestAuthentication(int, const char *, const String &) { code = 401; }
};
