#pragma once

// Device identity — change per unit if you deploy more than one.
#define DEVICE_ID        "barn_minisplit"
#define FRIENDLY_NAME    "Barn Mini-Split"
#define MANUFACTURER     "Mitsubishi"
#define MODEL            "MSZ-FH15NA"    // Mitsubishi FH-series 15kBTU wall-mount, confirmed 2026-10-12

// HTTP server port and mDNS hostname. CozyHem polls GET /status and POSTs to
// /command; the mDNS record lets the MCP server and CozyHem adapter address
// the Pico as "barn-minisplit.local" without a static-IP reservation.
#define HTTP_PORT        80
#define MDNS_HOSTNAME    "barn-minisplit"

// CN105 data pins. These are PIO software-serial pins, NOT hardware UART1:
// the working orientation is TX=GP5 / RX=GP4, and UART1 permits TX only on
// {4,8,20,24}, so GP5 cannot be a hardware TX. Wiring is straight through
// (CN105 pin 4 -> GP4, pin 5 -> GP5); the roles below are what the unit needs.
#define CN105_TX_PIN     5        // GP5 -> shifter -> CN105 pin 5 = unit's RX input
#define CN105_RX_PIN     4        // GP4 <- shifter <- CN105 pin 4 = unit's TX output
#define CN105_BAUD       2400     // 8E1. Fixed on purpose, no automatic 9600 fallback: see cn105_link.h

// Minimum time between two steps of the CN105 poll loop (ms).
#define SYNC_INTERVAL_MS 1000
