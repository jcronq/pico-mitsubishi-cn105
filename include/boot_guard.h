#pragma once
// Keeps a copy of the last firmware that proved itself, and goes back to it when
// a new one does not. This makes a bad OTA upload repair itself.
//
// "Proved itself" = WiFi up, 2 minutes of uptime and 3 answered HTTP requests
// (CozyHem polls every 30 s). Then the running image is copied to /good.bin.
// Any other image is on trial: it gets TRIAL_BOOTS boots of at most
// TRIAL_LIMIT_MS each, then /good.bin is flashed back by the core's own OTA stage
// (which runs before this firmware and resumes if the power fails halfway).
//
// Limit: this code is part of the image it judges. A build that dies before
// setup() reaches BootGuard::begin() cannot be rolled back.

#include <Arduino.h>

#include "boot_state.h"

namespace BootGuard {
static const uint8_t TRIAL_BOOTS = 3;
static const uint32_t TRIAL_LIMIT_MS = 10 * 60 * 1000;
static const uint32_t CONFIRM_AFTER_MS = 2 * 60 * 1000;
static const uint32_t CONFIRM_REQUESTS = 3;

// Early in setup(). Does not return if it rolls back.
void begin(BootState &state);

// From loop(). `answered` = HTTP requests served since boot.
void poll(BootState &state, uint64_t uptimeMs, bool wifiUp, uint32_t answered);

bool confirmed();           // the running image is the stored good one
bool onTrial();             // will be replaced by the stored good image if it fails
bool filesystemOk();
uint8_t trialBoot();        // 1..n while on trial, 0 otherwise
const char *fallbackVersion();
const char *rolledBackFrom();  // version that was rejected last, "" if none
uint32_t imageCrc();
uint32_t imageSize();
}  // namespace BootGuard
