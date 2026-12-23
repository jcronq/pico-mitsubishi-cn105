// The recovery parts of the firmware on an emulated RP2040, without WiFi: the
// real SerialPIO, HeatPump, LittleFS, Updater, PicoOTA and watchdog code.
// "HTTP requests" are pretended every 30 s. Driven by test/emu/run.mjs.
#include <Arduino.h>
#include <LittleFS.h>
#include <Updater.h>
#include <hardware/pio.h>

#include "boot_guard.h"
#include "boot_state.h"
#include "cn105_link.h"

// Padding, different in every build, so images are as big as the real one
// (450 KB): space on the filesystem is part of what is tested.
#define STR2(x) #x
#define STR(x) STR2(x)
asm(".section .rodata.pad,\"a\"\n.global emuPad\nemuPad: .set i, 1\n.rept 92000\n"
    ".word i * (0x9e3779b1 + 2 * " STR(EMU_BUILD) ")\n.set i, i + 1\n.endr\n.previous\n");
extern "C" const uint32_t emuPad[];

static BootState boot;
static uint64_t up() { return time_us_64() / 1000; }
SerialPIO cn105(CN105_TX_PIN, CN105_RX_PIN, 64);
static Cn105Link cnLink(cn105, boot.linkReboots, up);

// A new image is placed here by the emulator (beyond the real 2 MB):
// u32 magic, u32 size, u32 truncate-to, data.
static const uint32_t *const UPLOAD = (const uint32_t *)0x10400000;

static void upload() {
  uint32_t size = UPLOAD[1], send = UPLOAD[2];
  const uint8_t *p = (const uint8_t *)&UPLOAD[4];
  bool ok = LittleFS.begin() && Update.begin(size);
  static uint8_t buf[1024];
  for (uint32_t off = 0; ok && off < send;) {
    Watchdog::kick();
    uint32_t n = min((uint32_t)sizeof(buf), send - off);
    memcpy(buf, p + off, n);
    ok = Update.write(buf, n) == n;
    off += n;
  }
  bool done = Update.end();
  Serial1.printf("upload %s (write ok=%d, error %d)\n", done ? "accepted" : "rejected", ok, Update.getError());
  if (done) boot.crashes = 0;
  boot.reboot(done ? PLAN_OTA : PLAN_OTA_FAILED);
}

void setup() {
  boot.load();
  Watchdog::begin();
  Serial1.begin(115200);
  if (emuPad[1] == 0) return;
  bool safe = boot.crashes >= 3;
  if (boot.crashes < 6) BootGuard::begin(boot);
  Serial1.printf("BOOT fw=%s reason=%s boot=%lu crashes=%u safe=%d trial=%u confirmed=%d onTrial=%d rejected=%s linkReboots=%u\n",
                 FW_VERSION, boot.resetReason, (unsigned long)boot.boots, boot.crashes, safe,
                 BootGuard::trialBoot(), BootGuard::confirmed(), BootGuard::onTrial(),
                 BootGuard::rolledBackFrom(), boot.linkReboots);
  pio_claim_unused_sm(pio0, true);  // stands in for the CYW43 driver
  cnLink.begin([]() {});
#if EMU_BUILD == 3
  delay(3000);
  asm volatile("cpsid i\n1: b 1b");  // what a hard fault ends in: no interrupts, for good
#elif EMU_BUILD == 4
  while (true) {}
#endif
}

void loop() {
  Watchdog::kick();
  bool wifi = EMU_BUILD != 2;
  uint64_t now = up();
  BootGuard::poll(boot, now, wifi, wifi ? now / 30000 : 0);
  if (cnLink.service(!BootGuard::onTrial()) == Supervisor::REBOOT) boot.reboot(PLAN_LINK);
  static uint64_t nextLog = 5000;
  if (now >= nextLog) {
    nextLog = now + 5000;
    int freeSm = 0;
    for (int s = 0; s < 8; s++) freeSm += !pio_sm_is_claimed(s < 4 ? pio0 : pio1, s & 3);
    Serial1.printf("t=%lu connected=%d age=%ld room10=%d opens=%lu free_sm=%d confirmed=%d\n", (unsigned long)(now / 1000),
                   cnLink.connected(), (long)(cnLink.readingAge() / 1000), (int)(cnLink.hp.getRoomTemperature() * 10),
                   (unsigned long)cnLink.port.opens(), freeSm, BootGuard::confirmed());
  }
  if (Serial1.available()) {
    int c = Serial1.read();
    if (c == 'u') upload();
    if (c == 'b') { Serial1.println("loop blocked 20 s"); delay(20000); }
    if (c == 'h') { Serial1.println("loop hangs"); while (true) {} }
  }
  delay(2);
}
