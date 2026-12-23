// Pico W firmware for Mitsubishi mini-split control via CN105.
//
// Architecture:
//   SwiCago/HeatPump drives the CN105 serial protocol over SerialPIO (PIO
//   software serial), NOT the hardware UART: the working orientation is TX=GP5 /
//   RX=GP4, and RP2040 UART1 permits TX only on {4,8,20,24}.
//
//     cn105_link.h  the link and its recovery (read the comment on top)
//     supervisor.h  when to retry, when to reboot, with back-off
//     boot_state.h  reset reason, reboot counters, watchdog
//     boot_guard.*  goes back to the last good firmware after a bad update
//     main.cpp      WiFi, HTTP, OTA
//
//   HTTP: GET /status, GET /info, GET /events, POST /command, POST /reset (password)
//   OTA:  port 2040, same password
//
//   The firmware never changes the heat pump by itself, not at boot, not on a
//   reconnect, not on a reset: the only write is hp.update() in handleCommand().
//   The heat pump keeps running on its own settings while the Pico is down.
//
// Wiring (Pico W -> CN105 via BSS138 or similar bidirectional level shifter):
//   CN105 pin 1 (+12V)          : leave disconnected
//   CN105 pin 2 (GND)           : Pico GND + shifter GND (common ground)
//   CN105 pin 3 (+5V)           : Pico VSYS + shifter HV rail
//   CN105 pin 4 (unit TX, 5V)   : --[level shifter]-- Pico GP4 (PIO RX)
//   CN105 pin 5 (unit RX, 5V)   : --[level shifter]-- Pico GP5 (PIO TX)
//
//   The data pins run STRAIGHT THROUGH (pin 4 -> GP4, pin 5 -> GP5), so the
//   Pico's roles are TX=GP5 / RX=GP4. Verified empirically 2026-10-22: that
//   orientation at 2400 8E1 returns a checksum-valid CONNECT_ACK
//   (fc 7a 01 30 01 00 54); the reverse, and 8N1 either way, return zero bytes.
//
//   If you instead cross the data pins (pin 4 -> GP5, pin 5 -> GP4), the roles
//   become TX=GP4 / RX=GP5 and the hardware UART1 can be used instead of PIO.
//   Either build works, but the firmware must match the wiring.
//
//   WARNING: do not power VSYS from USB while the JST is connected -- CN105
//   pin 3 and VSYS are both 5V sources with no isolation between them.

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LEAmDNS.h>
#include <HeatPump.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <cyw43.h>

#include "secrets.h"
#include "config.h"
#include "boot_state.h"
#include "boot_guard.h"
#include "cn105_link.h"

#ifndef FW_VERSION
#define FW_VERSION "unknown"
#endif

// A forgotten placeholder must fail the build, not the device in the attic.
constexpr bool sameText(const char *a, const char *b) {
  return *a == *b && (*a == 0 || sameText(a + 1, b + 1));
}
#ifndef OTA_PASSWORD
#error "Add #define OTA_PASSWORD \"...\" to include/secrets.h (see secrets.h.example)"
#endif
static_assert(sizeof(OTA_PASSWORD) > 12, "OTA_PASSWORD needs at least 12 characters");
static_assert(!sameText(OTA_PASSWORD, "your-ota-password"), "set your own OTA_PASSWORD in secrets.h");
static_assert(!sameText(WIFI_SSID, "your-ssid"), "set WIFI_SSID in secrets.h");
static_assert(!sameText(WIFI_PASSWORD, "your-password"), "set WIFI_PASSWORD in secrets.h");

static uint64_t uptimeMs();
static BootState boot;

// CN105 link runs on PIO software serial, not the hardware UART; see config.h.
static SerialPIO cn105(CN105_TX_PIN, CN105_RX_PIN, 64);
static Cn105Link cnLink(cn105, boot.linkReboots, uptimeMs);
static HeatPump &hp = cnLink.hp;
WebServer server(HTTP_PORT);

// WiFi: 10 s of grace after a drop (the radio often comes back by itself), then
// a new join every 20 s, every minute after 10 min. Reboot after 10 min, 30 min,
// 1 h, then every 2 h.
static const uint32_t WIFI_REBOOT_S[] = {600, 1800, 3600, 7200};
static const SupervisorConfig WIFI_CONFIG = {10000, 20000, 600000, 60000, 600000, WIFI_REBOOT_S, 4};
static Supervisor wifi(WIFI_CONFIG, boot.wifiReboots);

// After CRASH_LIMIT crashes in a row (hang or fault, each within 30 min of
// boot): safe mode for an hour. Only WiFi, HTTP and OTA run, not the CN105 link.
static const uint8_t CRASH_LIMIT = 3;
static bool safeMode = false;

static uint32_t httpRequests = 0;
static uint64_t lastHttpMs = 0;
static uint64_t rebootAt = 0;         // != 0: reboot then, with rebootPlan
static PlannedReset rebootPlan = PLAN_NONE;

// ---------- diagnostics ----------

// Milliseconds since boot. From the 64-bit hardware timer: it does not wrap, and
// it is safe to call from the network interrupt (OTA error callback).
static uint64_t uptimeMs() { return time_us_64() / 1000; }

// Commands are attributed to settings changes observed while one is in flight.
static bool inCommand = false;
static uint64_t lastCommandMs = 0;
static bool haveLastCommand = false;

struct LastCommand {
  uint64_t ts;
  char ip[16];
  int status;
  char body[160];
} lastCommand;

// ---------- event ring ----------
//
// Small in-RAM log so "who changed the setpoint?" can be answered from the
// device itself. Lost on reboot; the boot entry plus reset_reason tells you
// that happened.
#define EVENT_RING_SIZE 32
#define EVENT_DETAIL_LEN 192

enum EventKind : uint8_t { EV_BOOT, EV_COMMAND, EV_SETTINGS_CHANGE, EV_LINK_UP, EV_LINK_DOWN, EV_WIFI, EV_OTA, EV_RESET };
static const char *const EVENT_KIND_NAMES[] = {"boot", "command", "settings_change", "link_up", "link_down", "wifi", "ota", "reset"};

struct Event {
  uint64_t ts;
  EventKind kind;
  int16_t status;            // HTTP status for commands, else 0
  char ip[16];               // client IP for commands, else ""
  char detail[EVENT_DETAIL_LEN];  // compact JSON
};

static Event events[EVENT_RING_SIZE];
static uint32_t eventSeq = 0;  // total events ever recorded; ring index = seq % size

static void recordEvent(EventKind kind, const char *detail, const char *ip = "", int status = 0) {
  Event &e = events[eventSeq % EVENT_RING_SIZE];
  e.ts = uptimeMs();
  e.kind = kind;
  e.status = status;
  strlcpy(e.ip, ip, sizeof(e.ip));
  strlcpy(e.detail, detail, sizeof(e.detail));
  eventSeq++;
}

// Previous settings, for computing old->new diffs in the change callback.
static heatpumpSettings prevSettings;
static bool havePrevSettings = false;

static void onSettingsChanged() {
  heatpumpSettings s = hp.getSettings();
  JsonDocument d;
  if (!havePrevSettings) {
    d["initial"] = true;
    d["power"] = s.power; d["mode"] = s.mode; d["temperature"] = s.temperature;
    d["fan"] = s.fan; d["vane"] = s.vane; d["widevane"] = s.wideVane;
  } else {
    // Pointer compares are what the library itself uses: every string field
    // points into one of its static *_MAP tables.
    auto diffStr = [&](const char *k, const char *o, const char *n) {
      if (o != n) { JsonArray a = d[k].to<JsonArray>(); a.add(o); a.add(n); }
    };
    diffStr("power", prevSettings.power, s.power);
    diffStr("mode", prevSettings.mode, s.mode);
    if (prevSettings.temperature != s.temperature) {
      JsonArray a = d["temperature"].to<JsonArray>();
      a.add(prevSettings.temperature); a.add(s.temperature);
    }
    diffStr("fan", prevSettings.fan, s.fan);
    diffStr("vane", prevSettings.vane, s.vane);
    diffStr("widevane", prevSettings.wideVane, s.wideVane);
    if (d.size() == 0) d["other"] = true;  // e.g. iSee bit only
  }
  // during_command: seen while POST /command was being handled. Otherwise
  // ms_since_command says how long after the last /command this arrived; a
  // change with no recent command came from the remote or the unit itself.
  d["during_command"] = inCommand;
  if (haveLastCommand) d["ms_since_command"] = (uint64_t)(uptimeMs() - lastCommandMs);
  char buf[EVENT_DETAIL_LEN];
  serializeJson(d, buf, sizeof(buf));
  recordEvent(EV_SETTINGS_CHANGE, buf);
  Serial.printf("settings change: %s\n", buf);
  prevSettings = s;
  havePrevSettings = true;
}

static void trackLink() {
  static bool last = false;
  bool up = cnLink.connected();
  if (up == last) return;
  last = up;
  char buf[64];
  snprintf(buf, sizeof(buf), "{\"connect_attempts\":%lu}", (unsigned long)cnLink.attempts());
  recordEvent(up ? EV_LINK_UP : EV_LINK_DOWN, buf);
}

// Upper bound on how long POST /command waits for the unit to confirm the new
// settings before echoing them back. On timeout the echo lags by one sync and
// GET /status catches up within about a second.
//
// Sizing: one settings round trip costs ~2.1 s. canSend(isInfo=true) gates on
// PACKET_INFO_INTERVAL_MS (2000) since the last send, then canRead() gates on
// PACKET_SENT_INTERVAL_MS (1000) after the request goes out. A second attempt
// would complete at ~4.1 s, and SerialPIO pushes that out another ~85 ms
// because writes block until the 22-byte packet has clocked out at 2400 baud
// and lastSend is stamped afterwards. 4000 would send the retry and then break
// before its reply could be read, so this is 5000.
#define CMD_CONFIRM_MS 5000

// ---------- state serialization ----------

// Every reading is null unless it is current. What the unit said last, however
// long ago, is in "last_known" with its age, so it cannot be mistaken for live.
void writeStateInto(JsonObject doc) {
  heatpumpSettings s = hp.getSettings();
  heatpumpStatus st = hp.getStatus();
  bool settings = cnLink.settingsFresh();

  if (settings) {
    doc["power"]       = s.power;        // "ON" / "OFF"
    doc["mode"]        = s.mode;         // "HEAT" / "COOL" / "FAN" / "DRY" / "AUTO"
    doc["temperature"] = s.temperature;  // target setpoint, celsius
    doc["fan"]         = s.fan;          // "AUTO" / "QUIET" / "1".."4"
    doc["vane"]        = s.vane;         // "AUTO" / "1".."5" / "SWING"
    doc["widevane"]    = s.wideVane;     // "<<" / "<" / "|" / ">" / ">>" / "<>" / "SWING"
  } else {
    for (const char *k : {"power", "mode", "temperature", "fan", "vane", "widevane"}) doc[k] = nullptr;
  }
  if (cnLink.roomTempFresh()) doc["room_temp"] = st.roomTemperature;  // the unit's thermistor
  else doc["room_temp"] = nullptr;
  if (cnLink.operatingFresh()) doc["operating"] = st.operating;       // actively heating/cooling
  else doc["operating"] = nullptr;
  doc["connected"] = cnLink.connected();

  int64_t age = cnLink.readingAge();
  if (age >= 0) doc["reading_age_s"] = age / 1000;  // since any valid reading
  else doc["reading_age_s"] = nullptr;              // none since boot
  if (!settings && cnLink.settingsAt()) {
    JsonObject lk = doc["last_known"].to<JsonObject>();
    lk["power"]       = s.power;
    lk["mode"]        = s.mode;
    lk["temperature"] = s.temperature;
    if (cnLink.roomTempAt()) lk["room_temp"] = st.roomTemperature;
    lk["age_s"]       = cnLink.age(cnLink.settingsAt()) / 1000;
  }
}

void writeDiagInto(JsonObject doc) {
  uint64_t now = uptimeMs();
  doc["fw_version"]   = FW_VERSION;
  doc["uptime_s"]     = now / 1000;
  doc["reset_reason"] = boot.resetReason;
  doc["boot_count"]   = boot.boots;
  doc["crashes"]      = boot.crashes;
  doc["safe_mode"]    = safeMode;
  doc["free_heap"]    = rp2040.getFreeHeap();

  JsonObject l = doc["link"].to<JsonObject>();
  l["state"] = safeMode ? "off" : cnLink.connected() ? "up" : cnLink.sup.ups() ? "down" : "never_up";
  l["since_s"]          = (now - cnLink.sup.since()) / 1000;  // in this state (up/down)
  l["connect_attempts"] = cnLink.attempts();
  l["link_ups"]         = cnLink.sup.ups();
  l["reconnects"]       = cnLink.sup.ups() ? cnLink.sup.ups() - 1 : 0;
  l["recovery_reboots"] = boot.linkReboots;                  // in a row
  l["reboot_after_s"]   = cnLink.sup.rebootAfterMs() / 1000;   // down this long = next reboot
  l["frames_ok"]        = cnLink.port.filter().framesOk();
  l["frames_bad"]       = cnLink.port.filter().framesBad();
  l["bytes_received"]   = cnLink.port.bytes();

  JsonObject w = doc["wifi"].to<JsonObject>();
  w["rssi"]             = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  w["since_s"]          = (now - wifi.since()) / 1000;
  w["rejoins"]          = wifi.retries();
  w["recovery_reboots"] = boot.wifiReboots;

  JsonObject f = doc["firmware"].to<JsonObject>();
  f["confirmed"]        = BootGuard::confirmed();       // proved itself, saved as fallback
  f["trial_boot"]       = BootGuard::trialBoot();       // 0 = not on trial
  f["fallback"]         = BootGuard::fallbackVersion();  // what a failed update goes back to
  f["rolled_back_from"] = BootGuard::rolledBackFrom();
  f["filesystem_ok"]    = BootGuard::filesystemOk();

  if (haveLastCommand) {
    JsonObject lc = doc["last_command"].to<JsonObject>();
    lc["ts_uptime"] = lastCommand.ts / 1000.0;
    lc["source_ip"] = lastCommand.ip;
    lc["status"]    = lastCommand.status;
    lc["body"]      = lastCommand.body;
  } else {
    doc["last_command"] = nullptr;
  }
}

// ---------- HTTP handlers ----------

static void countRequest() {
  httpRequests++;
  lastHttpMs = uptimeMs();
}

void handleStatus() {
  countRequest();
  JsonDocument doc;
  writeStateInto(doc.to<JsonObject>());
  // Diagnostics are nested so they never collide with the state fields
  // clients diff on.
  writeDiagInto(doc["diag"].to<JsonObject>());
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleEvents() {
  countRequest();
  JsonDocument doc;
  doc["uptime_s"] = uptimeMs() / 1000;
  doc["total"]    = eventSeq;  // > size of "events" means older ones were dropped
  JsonArray arr = doc["events"].to<JsonArray>();
  uint32_t n = eventSeq < EVENT_RING_SIZE ? eventSeq : EVENT_RING_SIZE;
  for (uint32_t i = eventSeq - n; i < eventSeq; i++) {  // oldest first
    const Event &e = events[i % EVENT_RING_SIZE];
    JsonObject o = arr.add<JsonObject>();
    o["seq"]       = i;
    o["ts_uptime"] = e.ts / 1000.0;
    o["kind"]      = EVENT_KIND_NAMES[e.kind];
    if (e.kind == EV_COMMAND) {
      o["source_ip"] = e.ip;
      o["status"]    = e.status;
    }
    // detail is JSON we produced; embed it as an object rather than a string.
    JsonDocument det;
    if (!deserializeJson(det, e.detail)) o["detail"] = det;
    else o["detail"] = e.detail;  // truncated command body: keep it as text
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// Value domains accepted by SwiCago's setters. Validation matters because every
// string setter falls back to MAP[0] on an unrecognised value instead of
// failing: a lowercase {"power":"on"} would set POWER_MAP[0] == "OFF" and turn
// the unit off while returning 200. Reject rather than guess.
static const char *const POWER_VALUES[]    = {"ON", "OFF"};
static const char *const MODE_VALUES[]     = {"HEAT", "COOL", "FAN", "DRY", "AUTO"};
static const char *const FAN_VALUES[]      = {"AUTO", "QUIET", "1", "2", "3", "4"};
static const char *const VANE_VALUES[]     = {"AUTO", "1", "2", "3", "4", "5", "SWING"};
static const char *const WIDEVANE_VALUES[] = {"<<", "<", "|", ">", ">>", "<>", "SWING"};

template <size_t N>
static bool inDomain(const char *v, const char *const (&list)[N]) {
  for (size_t i = 0; i < N; i++) if (!strcmp(v, list[i])) return true;
  return false;
}

// Every /command request, accepted or not, is recorded with its source IP so a
// setpoint change can be traced to whoever sent it.
static void recordCommand(int status, const String &note = String()) {
  String ip = server.client().remoteIP().toString();
  String body = server.hasArg("plain") ? server.arg("plain") : String();
  body.replace("\n", " ");
  body.replace("\r", " ");

  lastCommand.ts = uptimeMs();
  strlcpy(lastCommand.ip, ip.c_str(), sizeof(lastCommand.ip));
  lastCommand.status = status;
  strlcpy(lastCommand.body, body.c_str(), sizeof(lastCommand.body));
  lastCommandMs = lastCommand.ts;
  haveLastCommand = true;

  // Detail is the request body, plus the error for rejected requests. Built
  // with ArduinoJson so an arbitrary body cannot break the JSON.
  JsonDocument d;
  JsonDocument parsed;
  if (body.length() && !deserializeJson(parsed, body)) d["body"] = parsed;
  else d["body"] = body.substring(0, 120);
  if (note.length()) d["error"] = note;
  char buf[EVENT_DETAIL_LEN];
  size_t len = serializeJson(d, buf, sizeof(buf));
  if (len >= sizeof(buf) - 1) {  // truncated: fall back to raw text
    strlcpy(buf, body.c_str(), sizeof(buf));
  }
  recordEvent(EV_COMMAND, buf, ip.c_str(), status);
  Serial.printf("command from %s -> %d: %s\n", ip.c_str(), status, body.c_str());
}

static void sendError(int code, const String &msg) {
  recordCommand(code, msg);
  JsonDocument e;
  e["error"] = msg;
  String body;
  serializeJson(e, body);
  server.send(code, "application/json", body);
}

void handleCommand() {
  countRequest();
  if (!server.hasArg("plain")) {
    sendError(400, "missing body");
    return;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err) {
    sendError(400, String("parse: ") + err.c_str());
    return;
  }

  // Validate everything before applying anything, so a request is all-or-nothing.
  JsonObject req = doc.as<JsonObject>();
  for (JsonPair kv : req) {
    const char *k = kv.key().c_str();
    bool known = false;
    for (const char *c : {"power", "mode", "temperature", "fan", "vane", "widevane"}) {
      if (!strcmp(k, c)) { known = true; break; }
    }
    if (!known) {
      sendError(400, String("unknown field: ") + k);
      return;
    }
    if (!strcmp(k, "temperature")) {
      if (!kv.value().is<float>()) {
        sendError(400, "temperature must be a number");
        return;
      }
      float t = kv.value().as<float>();
      if (t < 10.0f || t > 31.0f) {
        sendError(400, "temperature out of range (10..31)");
        return;
      }
      continue;
    }
    if (!kv.value().is<const char *>()) {
      sendError(400, String(k) + " must be a string");
      return;
    }
    const char *v = kv.value().as<const char *>();
    bool valid = !strcmp(k, "power")    ? inDomain(v, POWER_VALUES)
               : !strcmp(k, "mode")     ? inDomain(v, MODE_VALUES)
               : !strcmp(k, "fan")      ? inDomain(v, FAN_VALUES)
               : !strcmp(k, "vane")     ? inDomain(v, VANE_VALUES)
               :                          inDomain(v, WIDEVANE_VALUES);
    if (!valid) {
      sendError(400, String("invalid value for ") + k + ": " + v);
      return;
    }
  }

  if (req.size() == 0) {
    sendError(400, "no fields to apply");
    return;
  }

  // Also covers the seconds before the first settings packet. Until then the
  // library would send setTemperature(10) as 31 degC, and copying its settings
  // below would copy null pointers.
  if (!cnLink.connected()) {
    server.sendHeader("Retry-After", "5");
    sendError(503, "heat pump not answering, or its settings not read yet");
    return;
  }

  inCommand = true;

  // Start from what the unit is actually set to. HeatPump never resyncs
  // wantedSettings after the first settings packet (firstRun) unless
  // autoUpdate+externalUpdate are on, and createPacket() sends every field
  // where wantedSettings differs from currentSettings. So without this, a
  // setpoint changed on the handheld remote would be reverted by the next
  // unrelated command such as {"fan":"AUTO"}. After the refresh only the
  // fields in this request can differ, so only they go on the wire.
  hp.setSettings(hp.getSettings());

  if (req["power"].is<const char *>())       hp.setPowerSetting(req["power"].as<const char *>());
  if (req["mode"].is<const char *>())        hp.setModeSetting(req["mode"].as<const char *>());
  if (req["temperature"].is<float>())        hp.setTemperature(req["temperature"].as<float>());
  if (req["fan"].is<const char *>())         hp.setFanSpeed(req["fan"].as<const char *>());
  if (req["vane"].is<const char *>())        hp.setVaneSetting(req["vane"].as<const char *>());
  if (req["widevane"].is<const char *>())    hp.setWideVaneSetting(req["widevane"].as<const char *>());

  // Drop any reply still in flight from loop()'s periodic sync. readPacket()
  // consumes exactly one packet and never drains, so a stale info response left
  // in the queue would be eaten by update() below, which would then miss its own
  // ack and push confirmation a full round trip past the budget.
  while (cnLink.port.available()) cnLink.port.read();

  hp.update();

  // Echo the state the unit reports, not the state from before the command.
  //
  // Two things conspire against a naive read. hp.update() refreshes
  // currentSettings only when autoUpdate is enabled, which it is not. And
  // hp.sync() is a single-step state machine: one call does exactly ONE of
  // connect / readPacket / send-info-request, so a single call can never
  // complete a request-response round trip. Pump it until the unit confirms
  // the fields we actually applied.
  JsonDocument out;
  unsigned long t0 = millis();
  for (;;) {
    // Ask for SETTINGS specifically. The default packet type makes
    // createInfoPacket() rotate infoMode through six request types (settings,
    // room temp, timers, status, ...), so a plain sync() has roughly a 1-in-6
    // chance of returning the settings packet this echo needs. Passing an
    // explicit type also leaves loop()'s own rotation undisturbed.
    if (!cnLink.pumpSettings()) break;
    out.clear();
    writeStateInto(out.to<JsonObject>());
    bool confirmed = true;
    for (JsonPair kv : req) {
      if (out[kv.key().c_str()] != kv.value()) { confirmed = false; break; }
    }
    if (confirmed || millis() - t0 > CMD_CONFIRM_MS) break;
    delay(25);
  }
  inCommand = false;
  out.clear();
  writeStateInto(out.to<JsonObject>());
  recordCommand(200);
  String body;
  serializeJson(out, body);
  server.send(200, "application/json", body);
}

void handleInfo() {
  countRequest();
  JsonDocument doc;
  doc["device_id"]    = DEVICE_ID;
  doc["friendly"]     = FRIENDLY_NAME;
  doc["manufacturer"] = MANUFACTURER;
  doc["model"]        = MODEL;
  doc["mdns"]         = String(MDNS_HOSTNAME) + ".local";
  doc["ip"]           = WiFi.localIP().toString();
  doc["connected"]    = cnLink.connected();
  writeDiagInto(doc.as<JsonObject>());
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleNotFound() {
  server.send(404, "application/json", "{\"error\":\"not found\"}");
}

// POST /reset reboots the Pico; the heat pump is not touched. HTTP digest auth
// with OTA_PASSWORD, so the password itself does not cross the network:
//   curl --digest -u admin:PASSWORD -X POST http://10.20.30.100/reset
void handleReset() {
  countRequest();
  if (!server.authenticate("admin", OTA_PASSWORD)) {
    server.requestAuthentication(DIGEST_AUTH, "minisplit", "{\"error\":\"password required\"}");
    return;
  }
  recordEvent(EV_RESET, "{}", server.client().remoteIP().toString().c_str());
  server.send(200, "application/json", "{\"status\":\"rebooting\"}");
  rebootPlan = PLAN_REQUESTED;
  rebootAt = uptimeMs() + 500;
}

// ---------- WiFi ----------

// WiFi.status() only says "has an IP address", which stays true after the access
// point is gone. The radio's own state tells whether we are associated.
static bool wifiAssociated() {
  return WiFi.status() == WL_CONNECTED &&
         cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_JOIN;
}

// "Associated" can still be a dead connection. With nobody talking to us for
// 5 minutes, ping the router; 3 misses in a row count as WiFi down until a ping
// or an HTTP request gets through. Ignored if the router never answers pings.
static bool gatewayLost = false;
static void checkGateway() {
  static uint64_t lastPing = 0;
  static uint8_t misses = 0;
  static bool everAnswered = false;
  static uint8_t learning = 5;  // pings spent on finding out whether it answers
  uint64_t now = uptimeMs();
  if (now - lastHttpMs < 300000) {
    gatewayLost = false;
    misses = 0;
    if (everAnswered || !learning) return;
  }
  if (now - lastPing < 60000) return;
  lastPing = now;
  if (!everAnswered && !learning) return;
  if (learning) learning--;
  if (WiFi.ping(WiFi.gatewayIP()) >= 0) {
    everAnswered = true;
    gatewayLost = false;
    misses = 0;
  } else if (everAnswered && now - lastHttpMs >= 300000 && ++misses >= 3) {
    if (!gatewayLost) recordEvent(EV_WIFI, "{\"router\":\"not answering\"}");
    gatewayLost = true;
  }
}

// Blocks up to WIFI_TIMEOUT_MS while joining, despite the library's name.
static const uint32_t WIFI_TIMEOUT_MS = 6000;
static void joinWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(MDNS_HOSTNAME);
  WiFi.setTimeout(WIFI_TIMEOUT_MS);
  boot.save(PLAN_WIFI);  // the driver can wait forever: not a crash of ours
  WiFi.beginNoBlock(WIFI_SSID, WIFI_PASSWORD);
  boot.save();
  Watchdog::kick();
}

static void serviceWifi() {
  bool associated = wifiAssociated();
  if (associated) checkGateway();
  bool was = wifi.up();
  Supervisor::Action a = wifi.poll(uptimeMs(), associated && !gatewayLost, !BootGuard::onTrial());
  if (was != wifi.up()) {
    recordEvent(EV_WIFI, wifi.up() ? "{\"wifi\":\"up\"}" : "{\"wifi\":\"down\"}");
    Serial.printf("WiFi %s: %s\n", wifi.up() ? "up" : "down", WiFi.localIP().toString().c_str());
  }
  if (a == Supervisor::REBOOT) boot.reboot(PLAN_WIFI);
  if (a == Supervisor::RETRY) joinWifi();
}

// ---------- OTA ----------

// `pio run -e ota -t upload`. The upload goes to the filesystem and is checked
// (size, MD5) before anything is replaced; the copy over the running firmware
// happens on the next boot and resumes after a power failure. BootGuard then
// decides whether the new firmware stays.
static void startOta() {
  ArduinoOTA.setHostname(MDNS_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() {
    boot.save(PLAN_OTA_FAILED);  // if the sender vanishes, the watchdog gets us out
    recordEvent(EV_OTA, "{\"ota\":\"start\"}");
    Serial.println("ota: start");
  });
  ArduinoOTA.onProgress([](unsigned int, unsigned int) { Watchdog::kick(); });
  ArduinoOTA.onEnd([]() {
    boot.crashes = 0;
    boot.save(PLAN_OTA);
    Serial.println("ota: done, rebooting");
  });
  ArduinoOTA.onError([](ota_error_t error) {
    char buf[32];
    snprintf(buf, sizeof(buf), "{\"ota_error\":%u}", (unsigned)error);
    recordEvent(EV_OTA, buf);
    if (error == OTA_AUTH_ERROR) return;
    // The updater does not clean up after itself (a failed checksum blocks every
    // later upload), so start afresh.
    rebootPlan = PLAN_OTA_FAILED;
    rebootAt = uptimeMs() + 2000;
  });
  ArduinoOTA.begin(false);  // mDNS is ours, started once in setup()
  MDNS.enableArduino(2040, true);
}

// ---------- lifecycle ----------

void setup() {
  boot.load();
  Watchdog::begin();
  Serial.begin(115200);
  delay(500);
  safeMode = boot.crashes >= CRASH_LIMIT;
  // The guard comes first: it must work even if everything after it is broken.
  // Still crashing in safe mode means the filesystem may be the cause: skip it.
  if (boot.crashes < CRASH_LIMIT + 3) BootGuard::begin(boot);

  Serial.printf("\npico-mitsubishi-cn105 %s\nreset reason: %s, boot %lu since power-on%s\n", FW_VERSION,
                boot.resetReason, (unsigned long)boot.boots, safeMode ? ", SAFE MODE" : "");
  char buf[EVENT_DETAIL_LEN];
  snprintf(buf, sizeof(buf), "{\"reset_reason\":\"%s\",\"boot_count\":%lu,\"fw_version\":\"%s\",\"safe_mode\":%s}",
           boot.resetReason, (unsigned long)boot.boots, FW_VERSION, safeMode ? "true" : "false");
  recordEvent(EV_BOOT, buf);

  cnLink.begin(onSettingsChanged);

  // First join here: the servers below need the network stack it starts. They
  // listen on any address, so they also work if WiFi only comes up later.
  serviceWifi();
  for (uint32_t t0 = millis(); !wifiAssociated() && millis() - t0 < 10000;) delay(100);

  if (MDNS.begin(MDNS_HOSTNAME)) MDNS.addService("http", "tcp", HTTP_PORT);
  server.on("/status",  HTTP_GET,  handleStatus);
  server.on("/command", HTTP_POST, handleCommand);
  server.on("/info",    HTTP_GET,  handleInfo);
  server.on("/events",  HTTP_GET,  handleEvents);
  server.on("/reset",   HTTP_POST, handleReset);
  server.onNotFound(handleNotFound);
  server.begin();
  startOta();
}

void loop() {
  Watchdog::kick();
  server.handleClient();
  MDNS.update();
  ArduinoOTA.handle();
  uint64_t now = uptimeMs();  // only now: a request just served must not lie in the future
  if (rebootAt && now >= rebootAt) boot.reboot(rebootPlan);
  // CozyHem asks every 30 s. Nobody for 6 h: maybe it is us, and a reboot is free.
  if (now - lastHttpMs >= 6 * 3600000ULL) boot.reboot(PLAN_SILENCE);

  serviceWifi();
  BootGuard::poll(boot, now, wifi.up(), httpRequests);

  if (safeMode) {
    if (now >= 3600000) {
      boot.crashes = CRASH_LIMIT - 1;  // one more crash and we are back here
      boot.reboot(PLAN_SAFE_EXIT);
    }
    return;
  }
  if (boot.crashes && now >= 1800000) { boot.crashes = 0; boot.save(); }

  // No reboot for the link while a new firmware is on trial: that has its own clock.
  if (cnLink.service(!BootGuard::onTrial()) == Supervisor::REBOOT) boot.reboot(PLAN_LINK);
  // A recovered link clears its counter; keep the copy that survives a reset current.
  static uint8_t savedLink = boot.linkReboots, savedWifi = boot.wifiReboots;
  if (savedLink != boot.linkReboots || savedWifi != boot.wifiReboots) {
    savedLink = boot.linkReboots;
    savedWifi = boot.wifiReboots;
    boot.save();
  }
  trackLink();
}
