#pragma once
#include <stdint.h>
struct WatchdogHw { uint32_t scratch[8]; uint32_t reason; };
extern WatchdogHw *watchdog_hw;
#define WATCHDOG_REASON_TIMER_BITS 1u
void watchdog_update();
