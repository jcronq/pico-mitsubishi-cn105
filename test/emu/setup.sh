#!/bin/sh
# Fetches the emulator and the RP2040 boot ROM it needs.
set -e
cd "$(dirname "$0")"
npm install --no-audit --no-fund
curl -sfL https://raw.githubusercontent.com/wokwi/rp2040js/main/demo/bootrom.ts -o bootrom.ts
