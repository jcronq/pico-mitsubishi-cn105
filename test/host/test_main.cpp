// Runs the real src/main.cpp (setup() and loop()) on simulated time with a fake
// WiFi, web server and heat pump, and a watchdog that bites like the real one.
// Every test runs in its own process, up to the first reset.
#include <sys/wait.h>
#include <unistd.h>

#include "fake_unit.h"

static FakeUnit *unit;
struct SerialPIO : FakeUnit { SerialPIO(int, int, int) { unit = this; } };

#include "../../src/main.cpp"

FakeSerial Serial;
Rp2040 rp2040;
FakeWiFi WiFi;
FakeMdns MDNS;
FakeOta ArduinoOTA;
cyw43_t cyw43_state;
int cyw43_wifi_link_status(cyw43_t *, int) { return WiFi.radio ? CYW43_LINK_JOIN : 0; }

// ---- watchdog ----
struct Reset { bool watchdog; };
static WatchdogHw hw;
WatchdogHw *watchdog_hw = &hw;
static uint64_t fedAt = 0, nextTimer = 0;
static bool (*timerFn)(repeating_timer *) = nullptr;
void watchdog_update() { fedAt = nowMs; }
void Rp2040::wdt_begin(uint32_t) { fedAt = nowMs; }
void Rp2040::reboot() { throw Reset{false}; }
bool add_repeating_timer_ms(int32_t, bool (*f)(repeating_timer *), void *, repeating_timer *) { timerFn = f; nextTimer = nowMs + 1000; return true; }
static void tick() {
  if (timerFn && nowMs >= nextTimer) { nextTimer = nowMs + 1000; timerFn(nullptr); }
  if (timerFn && nowMs - fedAt > 8000) throw Reset{true};
}

// ---- boot guard stand-in ----
static bool trialFlag = false;
namespace BootGuard {
void begin(BootState &) {}
void poll(BootState &, uint64_t, bool, uint32_t) {}
bool confirmed() { return !trialFlag; }
bool onTrial() { return trialFlag; }
bool filesystemOk() { return true; }
uint8_t trialBoot() { return trialFlag; }
const char *fallbackVersion() { return ""; }
const char *rolledBackFrom() { return ""; }
uint32_t imageCrc() { return 0; }
uint32_t imageSize() { return 0; }
}

static const uint64_t S = 1000, MIN = 60 * S, H = 60 * MIN;
static uint64_t pollEvery = 30 * S, nextPoll = 0;  // CozyHem

static int request(const char *r, const char *body = "") {
  server.request = r; server.body = body; server.code = 0;
  loop();
  return server.code;
}
static JsonDocument json() { JsonDocument d; CHECK(!deserializeJson(d, server.reply)); return d; }
static JsonDocument status() { CHECK(request("0/status") == 200); return json(); }

static void run(uint64_t ms) {
  uint64_t end = nowMs + ms;
  while (nowMs < end) {
    if (pollEvery && WiFi.apUp && nowMs >= nextPoll) { nextPoll = nowMs + pollEvery; server.request = "0/status"; }
    loop();
    delay(5);
  }
}
// Runs until a reset; returns why (planned reason name as the next boot would report it).
static std::string untilReset(uint64_t ms, uint64_t *when = nullptr) {
  uint64_t t0 = nowMs;
  try { run(ms); } catch (Reset r) {
    if (when) *when = nowMs - t0;
    hw.reason = 1;
    BootState next;
    next.load();
    return next.resetReason;
  }
  return "";
}

#define TEST(name) static void name()
TEST(normal_day) {
  setup(); run(40 * S);
  JsonDocument d = status();
  CHECK(d["connected"] == true && d["room_temp"] == 13.5 && d["temperature"] == 10 && d["power"] == "ON");
  CHECK(d["reading_age_s"].as<int>() < 5 && d["last_known"].isNull());
  CHECK(d["diag"]["link"]["state"] == "up" && d["diag"]["reset_reason"] == "power_on");
  run(24 * H);  // no reset in a day of polling
  CHECK(status()["connected"] == true);
  CHECK(unit->writes.empty() && unit->connects == 1 && WiFi.joins == 1 && MDNS.begins == 1);
}
TEST(status_is_honest_when_link_dies) {
  setup(); run(1 * MIN);
  unit->mode = FakeUnit::SILENT; run(12 * S);
  JsonDocument d = status();
  CHECK(d["connected"] == false);
  for (const char *k : {"power", "mode", "temperature", "fan", "vane", "widevane", "room_temp", "operating"}) {
    CHECK(d[k].is<std::nullptr_t>() || d[k].isNull());
    CHECK(server.reply.find(std::string("\"") + k + "\":null") != std::string::npos);  // present, not missing
  }
  CHECK(d["last_known"]["room_temp"] == 13.5 && d["last_known"]["age_s"].as<int>() >= 9);
  CHECK(request("1/command", "{\"temperature\":20}") == 503);
  run(5 * MIN);
  CHECK(status()["reading_age_s"].as<int>() >= 300);
  CHECK(unit->writes.empty());
}
TEST(silent_unit_reboots_later) {
  setup(); run(1 * MIN);
  unit->mode = FakeUnit::SILENT;
  uint64_t t = 0;
  std::string r = untilReset(20 * MIN, &t);
  CHECK(r == "link_recovery");
  CHECK(t > 10 * MIN && t < 11 * MIN);
}
TEST(ten_minutes_become_thirty) {
  hw.scratch[0] = 0xC105B008u; hw.scratch[2] = 1;  // one link reboot already
  unit->mode = FakeUnit::SILENT;
  setup();
  uint64_t t = 0;
  std::string r = untilReset(2 * H, &t);
  CHECK(r == "link_recovery" && t > 29 * MIN && t < 32 * MIN);
}
TEST(command) {
  setup(); run(1 * MIN);
  unit->setpoint = 21; run(30 * S);  // someone used the remote
  CHECK(request("1/command", "{\"fan\":\"QUIET\"}") == 200);
  CHECK(unit->writes.size() == 1 && unit->writes[0][6] == 0x08 && unit->setpoint == 21);
  CHECK(request("1/command", "{\"temperature\":12.5}") == 200);
  CHECK(unit->setpoint == 12.5 && json()["temperature"] == 12.5);
  CHECK(request("1/command", "{\"power\":\"on\"}") == 400);
  CHECK(request("1/command", "{\"temperature\":9}") == 400);
  CHECK(unit->writes.size() == 2);
  run(1 * MIN);
}
TEST(client_vanishes_while_sending) {  // WiFi drop in the middle of a reply: 10 s blocked
  setup(); run(1 * MIN);
  server.sendBlocksMs = 10000; status(); server.sendBlocksMs = 0;
  run(1 * MIN);
  CHECK(status()["connected"] == true);
  CHECK(unit->openWhileOpen == 0 && unit->baud == 2400);
}
TEST(wifi_outage_short) {
  setup(); run(1 * MIN);
  WiFi.radio = false; WiFi.apUp = false;  // the address stays, as on the chip
  run(5 * MIN);
  CHECK(WiFi.joins > 5);
  CHECK(cnLink.connected());              // the heat pump link does not care
  WiFi.apUp = true; run(40 * S);
  CHECK(WiFi.radio);
}
TEST(wifi_outage_long_reboots) {
  setup(); run(1 * MIN);
  WiFi.radio = false; WiFi.apUp = false;
  uint64_t t = 0;
  std::string r = untilReset(1 * H, &t);
  CHECK(r == "wifi_recovery" && t > 9 * MIN && t < 12 * MIN);
}
TEST(boot_without_wifi) {
  WiFi.apUp = false;
  setup(); run(3 * MIN);
  WiFi.apUp = true; run(1 * MIN);
  CHECK(status()["connected"] == true);
}
TEST(router_dead_but_radio_up) {
  setup(); run(3 * MIN);
  pollEvery = 0; WiFi.routerAnswers = false;
  int j = WiFi.joins;
  std::string r = untilReset(30 * MIN);
  CHECK(WiFi.joins > j);
  CHECK(r == "wifi_recovery");
}
TEST(nobody_asks_for_6_hours) {
  setup(); run(3 * MIN);
  pollEvery = 0;
  uint64_t t = 0;
  CHECK(untilReset(8 * H, &t) == "no_requests");
  CHECK(t > 5 * H);
}
TEST(reset_needs_password) {
  setup(); run(1 * MIN);
  CHECK(request("1/reset") == 401);
  CHECK(untilReset(10 * S) == "");
  server.authorized = true;
  CHECK(request("1/reset") == 200);
  CHECK(untilReset(10 * S) == "requested");
}
TEST(ota_failure_reboots_cleanly) {
  setup(); run(1 * MIN);
  ArduinoOTA.pending = [] { ArduinoOTA.start(); ArduinoOTA.error(OTA_END_ERROR); };
  CHECK(untilReset(10 * S) == "ota_failed");
}
TEST(ota_sender_vanishes) {  // the library waits forever
  setup(); run(1 * MIN);
  ArduinoOTA.pending = [] { ArduinoOTA.start(); while (true) delay(1); };
  uint64_t t = 0;
  std::string r = untilReset(2 * MIN, &t);
  CHECK(r == "ota_failed" && t < 40 * S);
}
TEST(wrong_ota_password_is_harmless) {
  setup(); run(1 * MIN);
  ArduinoOTA.pending = [] { ArduinoOTA.error(OTA_AUTH_ERROR); };
  CHECK(untilReset(1 * MIN) == "");
}
TEST(safe_mode) {
  hw.scratch[0] = 0xC105B008u; hw.scratch[2] = 2 << 16; hw.reason = 1;  // third crash in a row
  setup(); run(5 * MIN);
  JsonDocument d = status();
  CHECK(d["diag"]["safe_mode"] == true && d["diag"]["reset_reason"] == "watchdog" && d["connected"] == false);
  CHECK(unit->connects == 0);
  uint64_t t = 0;
  std::string r = untilReset(2 * H, &t);
  CHECK(r == "safe_mode_exit" && t < 1 * H);
}
TEST(no_link_reboot_while_on_trial) {
  trialFlag = true;
  unit->mode = FakeUnit::SILENT;
  setup();
  CHECK(untilReset(1 * H) == "");
}
TEST(other_endpoints) {
  setup(); run(1 * MIN);
  CHECK(request("0/info") == 200 && json()["connected"] == true && !json()["fw_version"].isNull());
  CHECK(request("0/events") == 200 && json()["events"].size() >= 2);
}

int main() {
  int failed = 0;
  onTime = tick;
#define RUN(t) { testName = #t; fflush(stdout); pid_t p = fork(); \
    if (!p) { try { t(); } catch (Reset r) { failures++; printf("  FAIL [%s] unexpected reset, %s, at %llu s\n", #t, r.watchdog ? "watchdog" : "planned", (unsigned long long)nowMs / 1000); } fflush(stdout); _exit(failures != 0); } \
    int st; waitpid(p, &st, 0); failed += st != 0; printf("%s %s\n", st ? "FAIL" : "ok  ", #t); }
  RUN(normal_day) RUN(status_is_honest_when_link_dies) RUN(silent_unit_reboots_later) RUN(ten_minutes_become_thirty)
  RUN(command) RUN(client_vanishes_while_sending) RUN(wifi_outage_short) RUN(wifi_outage_long_reboots) RUN(boot_without_wifi)
  RUN(router_dead_but_radio_up) RUN(nobody_asks_for_6_hours) RUN(reset_needs_password) RUN(ota_failure_reboots_cleanly)
  RUN(ota_sender_vanishes) RUN(wrong_ota_password_is_harmless) RUN(safe_mode) RUN(no_link_reboot_while_on_trial) RUN(other_endpoints)
  printf("%d test(s) failed\n", failed);
  return failed != 0;
}
