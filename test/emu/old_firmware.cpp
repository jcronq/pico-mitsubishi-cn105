// The link code of 763a8d4 .. f05eff6, to show how the link died for good.
// Same library, same core. The WiFi outage is a blocked loop.
#include <Arduino.h>
#include <HeatPump.h>
#include <hardware/pio.h>

SerialPIO cn105(5, 4, 64);
HeatPump hp;
unsigned long lastSync, lastConnectAttempt, lastLog;

static bool cn105Connect() {
  cn105.end();
  delay(20);
  return hp.connect(&cn105, false);
}

void setup() {
  Serial1.begin(115200);
  pio_claim_unused_sm(pio0, true);  // stands in for the CYW43 driver
  lastConnectAttempt = millis();
  cn105Connect();
}

void loop() {
  delay(2);
  static bool stalled = false;
  if (!stalled && millis() > 20000) {
    stalled = true;
    Serial1.println("loop blocked 40 s");
    delay(40000);
  }
  if (hp.isConnected()) {
    if (millis() - lastSync >= 1000) { lastSync = millis(); hp.sync(); }
  } else if (millis() - lastConnectAttempt >= 30000) {
    lastConnectAttempt = millis();
    cn105Connect();
  }
  if (millis() - lastLog >= 5000) {
    lastLog = millis();
    int freeSm = 0;
    for (int s = 0; s < 8; s++) freeSm += !pio_sm_is_claimed(s < 4 ? pio0 : pio1, s & 3);
    Serial1.printf("t=%lu connected=%d room10=%d free_sm=%d\n", millis() / 1000, hp.isConnected(),
                   (int)(hp.getRoomTemperature() * 10), freeSm);
  }
}
