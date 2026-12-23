#include "boot_guard.h"

#include <LittleFS.h>
#include <PicoOTA.h>

#ifndef FW_VERSION
#define FW_VERSION "unknown"
#endif

#ifndef LOG_PORT
#define LOG_PORT Serial
#endif

extern "C" uint8_t __flash_binary_end;

namespace BootGuard {

static const char GOOD_BIN[] = "/good.bin";
static const char GOOD_TMP[] = "/good.new";
static const char GOOD_TXT[] = "/good.txt";    // "<crc> <size> <version>"
static const char TRIAL_TXT[] = "/trial.txt";  // "<crc> <boots> <version>"
static const char REJECTED_TXT[] = "/rejected.txt";
static const uint8_t MAX_ROLLBACK_TRIES = 2;

static bool fsOk = false, isGood = false, fallback = false;
static uint8_t trial = 0;
static uint32_t crc = 0, goodCrc = 0, goodSize = 0;
static char goodVersion[48] = "", rejected[48] = "";

static uint32_t crc32(uint32_t c, const uint8_t *p, size_t n) {
  static uint32_t table[256];
  if (!table[1]) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t v = i;
      for (int k = 0; k < 8; k++) v = v & 1 ? (v >> 1) ^ 0xedb88320u : v >> 1;
      table[i] = v;
    }
  }
  c = ~c;
  while (n--) c = table[(c ^ *p++) & 0xff] ^ (c >> 8);
  return ~c;
}

uint32_t imageSize() { return (uint32_t)&__flash_binary_end - XIP_BASE; }
uint32_t imageCrc() { return crc; }

static String readText(const char *path) {
  File f = LittleFS.open(path, "r");
  if (!f) return String();
  char buf[96];
  int n = f.read((uint8_t *)buf, sizeof(buf) - 1);
  f.close();
  buf[n > 0 ? n : 0] = 0;
  return String(buf);
}

static void writeText(const char *path, const char *text) {
  File f = LittleFS.open(path, "w");
  if (!f) return;
  f.write((const uint8_t *)text, strlen(text));
  f.close();
}

static bool goodFileValid() {
  File f = LittleFS.open(GOOD_BIN, "r");
  if (!f) return false;
  bool ok = goodSize > 0 && f.size() == goodSize;
  static uint8_t buf[1024];
  uint32_t c = 0;
  for (uint32_t left = goodSize; ok && left;) {
    Watchdog::kick();
    size_t n = left < sizeof(buf) ? left : sizeof(buf);
    if (f.read(buf, n) != (int)n) ok = false;
    else c = crc32(c, buf, n);
    left -= n;
  }
  f.close();
  return ok && c == goodCrc;
}

void begin(BootState &state) {
  crc = crc32(0, (const uint8_t *)XIP_BASE, imageSize());
  fsOk = LittleFS.begin();  // formats the filesystem on the very first boot
  if (!fsOk) return;

  // Leftovers of an upload, complete or not. The space is needed for the fallback copy.
  LittleFS.remove("firmware.bin");
  LittleFS.remove(_OTA_COMMAND_FILE);
  LittleFS.remove(GOOD_TMP);

  unsigned long c = 0, n = 0;
  int used = 0;
  String good = readText(GOOD_TXT);
  if (sscanf(good.c_str(), "%lx %lu %n", &c, &n, &used) >= 2) {
    goodCrc = c;
    goodSize = n;
    strlcpy(goodVersion, good.c_str() + used, sizeof(goodVersion));
  }
  strlcpy(rejected, readText(REJECTED_TXT).c_str(), sizeof(rejected));

  if (goodSize && goodCrc == crc && goodSize == imageSize()) {
    isGood = true;
    LittleFS.remove(TRIAL_TXT);
    return;
  }
  fallback = goodFileValid();

  unsigned long boots = 0;
  c = 0;
  if (sscanf(readText(TRIAL_TXT).c_str(), "%lx %lu", &c, &boots) != 2 || c != crc) boots = 0;
  boots++;
  trial = boots > 200 ? 200 : boots;
  char line[96];
  snprintf(line, sizeof(line), "%08lx %u %s", (unsigned long)crc, trial, FW_VERSION);
  writeText(TRIAL_TXT, line);

  if (fallback && trial > TRIAL_BOOTS && trial <= TRIAL_BOOTS + MAX_ROLLBACK_TRIES) {
    LOG_PORT.printf("firmware %s failed its trial, going back to %s\n", FW_VERSION, goodVersion);
    writeText(REJECTED_TXT, FW_VERSION);
    picoOTA.begin();
    if (picoOTA.addFile("good.bin") && picoOTA.commit()) {
      LittleFS.end();
      state.crashes = 0;
      state.reboot(PLAN_ROLLBACK);
    }
  }
}

static void saveAsGood() {
  LittleFS.remove(TRIAL_TXT);
  File f = LittleFS.open(GOOD_TMP, "w");
  if (!f) return;
  static uint8_t buf[1024];  // flash cannot be read while it is being written
  bool ok = true;
  for (uint32_t off = 0; ok && off < imageSize(); off += sizeof(buf)) {
    Watchdog::kick();
    size_t n = min((uint32_t)sizeof(buf), imageSize() - off);
    memcpy(buf, (const uint8_t *)XIP_BASE + off, n);
    ok = f.write(buf, n) == n;
  }
  f.close();
  if (!ok) { LittleFS.remove(GOOD_TMP); return; }
  goodCrc = crc;
  goodSize = imageSize();
  strlcpy(goodVersion, FW_VERSION, sizeof(goodVersion));
  if (!LittleFS.rename(GOOD_TMP, GOOD_BIN) || !goodFileValid()) { goodSize = 0; return; }
  char line[96];
  snprintf(line, sizeof(line), "%08lx %lu %s", (unsigned long)crc, (unsigned long)goodSize, FW_VERSION);
  writeText(GOOD_TXT, line);
  LOG_PORT.printf("firmware %s saved as fallback\n", FW_VERSION);
}

void poll(BootState &state, uint64_t uptimeMs, bool wifiUp, uint32_t answered) {
  if (!fsOk || isGood) return;
  if (wifiUp && uptimeMs >= CONFIRM_AFTER_MS && answered >= CONFIRM_REQUESTS) {
    isGood = true;  // even if saving fails: it works, so never reboot it for this
    fallback = false;
    trial = 0;
    saveAsGood();
  } else if (onTrial() && uptimeMs >= TRIAL_LIMIT_MS) {
    state.reboot(PLAN_TRIAL);
  }
}

bool confirmed() { return isGood && goodSize && goodCrc == crc; }
bool onTrial() { return !isGood && fallback && trial <= TRIAL_BOOTS; }
bool filesystemOk() { return fsOk; }
uint8_t trialBoot() { return trial; }
const char *fallbackVersion() { return goodSize ? goodVersion : ""; }
const char *rolledBackFrom() { return rejected; }

}  // namespace BootGuard
