# pico-mitsubishi-cn105

Raspberry Pi Pico W firmware for controlling a Mitsubishi mini-split via its
built-in CN105 serial port. Full bidirectional control (mode, setpoint, fan,
vane, room-temp readback) over a local HTTP API. No cloud.

## Hardware

- Raspberry Pi Pico W (RP2040 + CYW43439)
- JST PA 5-pin plug: housing `PAP-05V-S`, contacts `SPHD-002T-P0.5` (26AWG stranded recommended). CN105 is JST PA — JST PH shares the 2.0mm pitch but will not clip.
- Bidirectional 3.3V/5V level shifter (BSS138 breakout, TXS0108E, or equivalent)
- 26AWG stranded wire (five conductors, 20–50cm)
- ENGINEER PA-09 crimper for the SPHD contacts

### Wiring

CN105 pin numbering, with the connector latch down and the pins facing you, left to right:

| CN105 pin | Signal | Pico W pin |
|-----------|--------|------------|
| 1         | +12V (measured 12.5-15V on some units) | **leave disconnected** |
| 2         | GND | Pico `GND` (and level-shifter GND) |
| 3         | +5V | Pico `VSYS` (and level-shifter HV supply) |
| 4         | TX from unit (5V TTL) | Pico `GP4` = serial **RX**, through level shifter |
| 5         | RX to unit (5V TTL) | Pico `GP5` = serial **TX**, through level shifter |

The signal column (pin 2 GND, pin 3 +5V, pin 4 unit TX, pin 5 unit RX) is confirmed
against five independent sources: the nicegear blog, `echavet/MitsubishiCN105ESPHome`,
the ESPHome `mitsubishi_cn105` component, casualhacker.net's CN105 connector writeup,
and the Serin Labs CN105 wiring guide.

The Pico column above wires the data pins **straight through** (pin 4 to GP4, pin 5 to
GP5), which is the build this firmware is verified against. An earlier revision of this
table crossed them (pin 4 to GP5, pin 5 to GP4). Both are valid builds, but the firmware
must match:

| Data wiring | Pico roles | Port |
|-------------|-----------|------|
| straight (pin 4 -> GP4, pin 5 -> GP5) | `CN105_TX_PIN 5`, `CN105_RX_PIN 4` | **`SerialPIO`** — GP5 cannot be a hardware TX pin |
| crossed (pin 4 -> GP5, pin 5 -> GP4) | `CN105_TX_PIN 4`, `CN105_RX_PIN 5` | hardware `Serial2` (UART1) works |

If you are building fresh and want the simpler firmware path, cross the data pins and use
the hardware UART. If you already have it wired straight through, leave it alone — the PIO
path is verified and costs two PIO state machines, nothing else.

The level shifter is mandatory — CN105 is 5V TTL and Pico GPIO is 3.3V-tolerant only.

One trap is worth stating explicitly, because it fails silently: `CN105_TX_PIN 5` with a
hardware `Serial2` calls `panic()` at boot and halts the chip in a breakpoint loop. There
is no serial output, no WiFi, and nothing on the network — it looks like dead hardware
rather than a crash, because panic output goes to SDK stdio on the UART0 physical pins,
not USB CDC. TX on GP5 requires `SerialPIO`.

Verified on a MSZ-FH15NA, 2026-10-22: with TX=GP5 / RX=GP4 at 2400 8E1, sending the
CONNECT packet `fc 5a 01 30 02 ca 01 a8` returns a checksum-valid `CONNECT_ACK`:

    fc 7a 01 30 01 00 54

The reverse orientation (TX=GP4 / RX=GP5), and 8N1 in either orientation, return
zero bytes.

**Verify the pinout before connecting anything.** An earlier revision of this table
was wrong: it listed +5V on pin 2, the data lines on pins 3/4, and GND on pin 5. That
puts `VSYS` on the unit's ground and the Pico's ground on a data line. It destroyed one
indoor-unit control board.

Pin 2 and pin 3 cannot be distinguished with a voltmeter: an idle 5V TTL data line also
reads about 5V. Identify them by counting positions with the connector latch down, or by
loading the pin -- pin 3 holds up, a data line collapses.

**Never connect USB and the JST at the same time.** CN105 pin 3 feeds `VSYS` directly,
and USB `VBUS` reaches `VSYS` through a Schottky diode, so the two 5V sources sit on the
same node with no isolation. Unplug the JST before plugging in USB, and unplug USB before
reconnecting the JST. The board runs entirely on CN105 power — USB is only needed for
flashing.

Bus framing is 2400 baud, 8 data bits, EVEN parity, 1 stop bit. For an indoor unit that uses
9600, change `CN105_BAUD` in `config.h`; the library's automatic switch is disabled on
purpose (see [Recovery](#recovery)).

## Build

PlatformIO is used; install the extension in VS Code or the CLI (`pip install platformio`).

1. Clone this repo.
2. `cp include/secrets.h.example include/secrets.h` and fill in your WiFi SSID + password.
3. (Optional) Edit `include/config.h` — device id, friendly name, serial pin assignments, model string, mDNS hostname.
4. `pio run -e pico_w` to build.
5. Unplug the JST, then hold BOOTSEL, plug into USB, and release. The `RPI-RP2`
   volume appears.
6. Copy the firmware onto it:

       cp .pio/build/pico_w/firmware.uf2 /Volumes/RPI-RP2/

   `cp: fcopyfile failed: Device not configured` on the last block is **normal** — the
   bootloader reboots as soon as it has the final block. Confirm success by checking that
   `RPI-RP2` has disappeared.
7. Unplug USB, reconnect the JST.

**`pio run -t upload` does not work on this setup.** It fails with
`No accessible RP2040/RP2350 devices in BOOTSEL mode` (Error 249); copying the UF2 by hand
is the reliable path. Nor can BOOTSEL be triggered in software: `picotool reboot -f -u` and
the 1200-baud touch both fail against this firmware, so **every** reflash needs the physical
button, not just the first.

## HTTP API

The firmware advertises itself on mDNS as `barn-minisplit.local` (configurable via `MDNS_HOSTNAME` in `config.h`) on port 80.

**mDNS resolution costs about 5 seconds per request on macOS.** Measured against this
firmware: resolving `barn-minisplit.local` takes 5.00 s (`curl`'s `time_namelookup`) while
the same request to the raw IP completes in 13 ms end to end. The device is not slow — it
is a fixed resolver timeout, most likely macOS waiting out an AAAA query that LEAmDNS never
answers before proceeding with the A record. Anything polling on an interval (the CozyHem
adapter, the MCP server) should address the device by IP with a DHCP reservation rather
than paying 5 s per poll. `.local` remains convenient for ad-hoc `curl`.

| Method | Path       | Description                                                     |
|--------|------------|-----------------------------------------------------------------|
| GET    | `/status`  | Current state as JSON: `{power, mode, temperature, fan, vane, widevane, room_temp, operating, connected, reading_age_s, last_known, diag}` |
| POST   | `/command` | Apply a subset of state fields. Echoes the new state back.      |
| GET    | `/info`    | Device identity: `{device_id, friendly, manufacturer, model, mdns, ip, connected}` plus the `diag` fields at top level |
| GET    | `/events`  | Ring buffer of the last 32 commands, unit-side settings changes, link transitions and the boot record |
| POST   | `/reset`   | Reboot the Pico. Needs the OTA password (HTTP digest, user `admin`): `curl --digest -u admin:PASSWORD -X POST http://10.20.30.100/reset`. The heat pump is not touched. Afterwards `reset_reason` is `requested`. |

The firmware deliberately exposes nothing else. A `/diag` endpoint and a `/rpc` probe
interface were used to diagnose the CN105 link (see [Troubleshooting](#troubleshooting))
and then removed, because they drove the serial port and toggled GPIO with no
authentication — fine on a trusted LAN, not something to leave running.

### Readings are current or `null`

`connected` is true only while the heat pump is really answering and its settings are less
than a minute old. A reading that is not current is `null`, never an old value.
`reading_age_s` is the time since the last valid reading (`null` = none since boot). What
the unit said last is in `last_known`, with its own `age_s`:

    {"power":null,"mode":null,"temperature":null,"fan":null,"vane":null,"widevane":null,
     "room_temp":null,"operating":null,"connected":false,"reading_age_s":412,
     "last_known":{"power":"ON","mode":"HEAT","temperature":10,"room_temp":13.5,"age_s":415},
     "diag":{...}}

### Firmware updates over WiFi

    pio run -e ota -t upload

This goes to 10.20.30.100 (`upload_port` in `platformio.ini`, or `--upload-port`) with the
password from `include/secrets.h`. The device connects *back* to the computer, so a firewall
there must let it in. To change the password, set `OTA_PASSWORD` in the environment to the
old one for the upload that installs the new one.

What protects the device from a bad update:

1. The upload goes to the filesystem, not over the running firmware. Half an upload or a
   wrong checksum is thrown away, and the board restarts with the old firmware.
2. The copy happens on the next boot, by a small stage in front of the firmware. If the power
   fails halfway, it continues on the next start.
3. The new firmware is on trial until it has WiFi, 2 minutes of uptime and 3 answered HTTP
   requests (CozyHem asks every 30 s). Then it is saved as `/good.bin`. If it does not get
   there in 3 boots (crash, hang, or 10 minutes each), the last good one is put back.
   `diag.firmware` shows `confirmed`, `trial_boot`, `fallback` and `rolled_back_from`.

What it cannot protect from: a build that dies before `setup()` calls `BootGuard::begin()`,
or one that gets confirmed but has broken OTA. So keep that call first in `setup()`, and
do not change `board_build.filesystem_size` over the air (the filesystem would move).

### Example

Fetch state:

    curl http://barn-minisplit.local/status

Turn on heat at 20°C:

    curl -X POST -H 'Content-Type: application/json' \
         -d '{"power":"ON","mode":"HEAT","temperature":20}' \
         http://barn-minisplit.local/command

Turn the unit off:

    curl -X POST -H 'Content-Type: application/json' \
         -d '{"power":"OFF"}' \
         http://barn-minisplit.local/command

Set the fan to QUIET and the vane to SWING:

    curl -X POST -H 'Content-Type: application/json' \
         -d '{"fan":"QUIET","vane":"SWING"}' \
         http://barn-minisplit.local/command

Measured latencies, addressed by IP (see the mDNS note below):

| request | measured |
|---------|----------|
| `GET /status`, `GET /info` | ~13 ms |
| `POST /command`, echo confirmed | ~3.3 s |
| `POST /command` rejected with 400 | ~16 ms |

`POST /command` is slow because of the bus, not the code, and the echoed state is
best-effort. `HeatPump::update()` gates sending on a 2 s interval and then waits up to 1 s
for the acknowledgement. After that the handler has to pump `hp.sync()` until the unit
confirms the new settings, because `sync()` is a single-step state machine — one call does
exactly one of connect / read / send-request, so a single call cannot complete a
request-response round trip, and `update()` refreshes the cached settings only when
`autoUpdate` is enabled, which it is not.

The pump is bounded by `CMD_CONFIRM_MS` (5 s). On timeout the echo lags by one sync
and `GET /status` catches up within about a second. A client that must be certain should
re-read `/status` rather than trust the echo.

`/command` validates before applying, and rejects the whole request with 400 rather than
applying part of it. This is not pedantry: SwiCago's string setters fall back to `MAP[0]`
on an unrecognised value instead of failing, so a lowercase `{"power":"on"}` would set
power to `"OFF"` — turning the unit off — and return 200 as though it had worked. Unknown
field names, wrong JSON types, out-of-range temperatures and out-of-domain strings all now
return 400. A command sent while the CN105 link is down returns 503 instead of silently
queuing into `wantedSettings`, and so does a command sent after the link comes up but
before the unit's first settings packet has arrived (`Retry-After: 5`).

Commands are applied on top of the unit's **current** settings. The handler copies the
last settings the unit reported into `wantedSettings` before applying the request, and the
library's control packet only carries fields where `wantedSettings` differs from the
unit's reported settings, so only the fields in the request go on the wire. A setpoint
changed on the handheld remote survives a later unrelated command such as
`{"fan":"AUTO"}`.

Field domains (all strings except `temperature` which is a float):

- `power`: `"ON"` | `"OFF"`
- `mode`: `"HEAT"` | `"COOL"` | `"FAN"` | `"DRY"` | `"AUTO"`
- `temperature`: 10..31 (°C). The documented range is 16..31, but FH-series units run
  SwiCago's `tempMode` and accept down to 10 °C (useful as freeze protection); the unit
  this was tested against reports a 10 °C setpoint.
- `fan`: `"AUTO"` | `"QUIET"` | `"1"` .. `"4"`
- `vane`: `"AUTO"` | `"1"` .. `"5"` | `"SWING"`
- `widevane`: `"<<"` | `"<"` | `"|"` | `">"` | `">>"` | `"<>"` | `"SWING"`

### Diagnostics (`diag`)

`/status` has them nested under `diag`, `/info` at top level.

| field | meaning |
|-------|---------|
| `fw_version` | git commit of the build, `-dirty` if there were local changes |
| `uptime_s`, `boot_count` | since boot; boots since power-on |
| `reset_reason` | `power_on`, `requested` (POST /reset), `link_recovery`, `wifi_recovery`, `no_requests` (6 h of silence), `ota`, `ota_failed`, `rollback`, `trial_timeout`, `safe_mode_exit`, `watchdog` (a hang or crash), `soft` |
| `crashes`, `safe_mode` | crashes in a row; safe mode after 3 |
| `link.state`, `link.since_s` | `up`, `down`, `never_up` (since boot), `off` (safe mode), and for how long |
| `link.connect_attempts`, `link_ups`, `reconnects` | since boot |
| `link.recovery_reboots`, `reboot_after_s` | reboots in a row for a dead link; how long it must be down for the next one |
| `link.frames_ok`, `frames_bad`, `bytes_received` | bytes but no good frames = noise or wrong framing; no bytes = plug, wiring or a silent unit |
| `wifi.rssi`, `since_s`, `rejoins`, `recovery_reboots` | |
| `firmware.*` | see above |
| `last_command` | `{ts_uptime, source_ip, status, body}` of the most recent `POST /command`, or `null` |

### Events (`GET /events`)

The last 32 events, oldest first; `total` counts all since boot. Lost on reboot.

| kind | detail |
|------|--------|
| `boot` | `{reset_reason, boot_count, fw_version, safe_mode}` |
| `command` | every `POST /command` with `source_ip`, HTTP `status` and `detail.body` (plus `detail.error` when rejected) |
| `settings_change` | settings the unit reports differently from before, as `{field: [old, new]}`. First report after boot: `{initial: true, ...}`. `during_command` / `ms_since_command` tell whether a command can have caused it; otherwise it was the handheld remote or the unit itself. |
| `link_up` / `link_down` | heat pump link |
| `wifi`, `ota`, `reset` | WiFi up/down, update progress, accepted `/reset` |

## Recovery

The firmware never changes the heat pump on its own: not at boot, on a reconnect or on a
reset. The only code that writes is `POST /command`. While the Pico is down, the heat pump
keeps running on its own settings.

| what fails | what happens |
|------------|--------------|
| no valid reply from the heat pump for 9 s | link counts as down; the serial port is closed, reopened and greeted again at once, then every 30 s (every 60 s after 10 min) |
| still down after 10 min | the Pico reboots. The next reboots need 30 min, 2 h, 6 h, then a day each of silence. The count is forgotten after 10 min of good link. HTTP and OTA work in between. |
| WiFi gone for 10 s | rejoin every 20 s (every 60 s after 10 min) |
| WiFi gone for 10 min | reboot; then after 30 min, 1 h, and every 2 h |
| WiFi "up" but dead | no HTTP request for 5 min and the router misses 3 pings: treated as gone |
| no HTTP request for 6 h | reboot |
| main loop stuck | reset after 25-33 s; a crashed CPU after 8 s |
| 3 crashes in a row, each within 30 min | safe mode for an hour: WiFi, HTTP and OTA only |

### Why the link used to die

Twice (15 Nov and 16 Dec 2026) the link was gone after a short WiFi outage and stayed gone
for days, until a reboot. While the main loop was blocked for more than 10 s, the library
considered its data stale and reconnected by itself, inside `hp.sync()`. That path opened
the port a second time without closing it, and on one missed answer switched the library to
9600 baud. Our own retries never switched it back, so the Pico went on greeting a 2400 baud
unit at 9600. `node test/emu/old_firmware.mjs` shows it. If the unit does answer that first
greeting, the leftover receiver's interrupt freezes the board instead.

`Cn105Port` in `include/cn105_link.h` now closes before it opens, ignores the library's baud
rate and passes only complete frames with a correct checksum. (The library copies up to 255
bytes into a 22-byte buffer if noise looks like a header.)

## Tests

    pio run                                  # fetches the libraries
    test/host/run.sh                         # recovery logic and main.cpp, simulated heat pump
    test/emu/setup.sh                        # once: RP2040 emulator (needs node)
    pio run -e emu_good -e emu_good2 -e emu_nowifi -e emu_crash -e emu_hang -e emu_old
    node test/emu/run.mjs                    # updates, rollback, power cuts, hangs; ~20 min

The emulator runs the real serial, filesystem, update and watchdog code. WiFi, the web server
and the upload over the network are not covered by any test, only by the real device.

## CozyHem integration

The device presents as a REST endpoint that matches the shape of CozyHem's existing adapters (Hue, Anthem). Add a Mitsubishi adapter in `cozyhem-engine/backend/` that polls `GET /status` on an interval and routes CozyHem commands to `POST /command`. mDNS resolution means no static IP reservation is required, though a DHCP reservation is nicer for monitoring.

## Serial debug

USB CDC runs at 115200 baud. Boot messages, WiFi link state, and command parse errors print
here. Attach `pio device monitor --baud 115200` to watch.

Two caveats. The boot banner is printed within a second or two of reset, so a monitor
attached after the fact will have missed it — and since the JST must be off for USB to be
connected, **serial debugging cannot observe a live CN105 link at all**. Anything about the
link itself has to be diagnosed over WiFi (see [Diagnostic tooling](#diagnostic-tooling)).
Expected boot sequence:

    pico-mitsubishi-cn105 <commit>
    reset reason: power_on, boot 1 since power-on
    WiFi up: 10.20.30.100

## MCP server

A Python MCP server that wraps the HTTP interface lives at [`server/`](server/). It exposes tools like `get_status`, `set_power`, `set_mode`, `set_temperature`, and `set_fan_speed` for any MCP client (Alice, Claude Desktop, custom integrations). The server talks REST to the Pico — it does not need a broker. See [`server/README.md`](server/README.md) for install, config, and the full tool reference.

## Troubleshooting

### `/status` returns `"connected": false`

`connected` is the **CN105 serial link**, not WiFi. Look at `diag.link` first. If the device
answers HTTP at all, WiFi is fine; these are two independent connections, and only the
serial one is in question.

Check in this order.

**1. Pin roles.** This is the most likely cause on a fresh build, and the symptom is
exactly `connected: false` forever with no other sign of trouble. The link needs
**TX=GP5, RX=GP4**. Reversing them produces zero received bytes, silently. Remember that
TX on GP5 requires `SerialPIO`; a hardware `Serial2` will `panic()` at boot instead.

**2. Framing.** CN105 is 2400 baud 8**E**1. With EVEN parity the unit replies; with 8N1 it
returns nothing at all, in either pin orientation. Some indoor units run at 9600: set
`CN105_BAUD`.

**3. Electrical.** If neither orientation nor either baud produces a single byte, the
problem is physical: confirm the level shifter's HV side is actually powered from CN105
pin 3, and check continuity on pins 4 and 5.

A valid reply to the CONNECT packet `fc 5a 01 30 02 ca 01 a8` looks like:

    fc 7a 01 30 01 00 54

`0xfc` start, `0x7a` = CONNECT_ACK, then `01 30` header. The checksum is
`(0xfc - sum(all preceding bytes, including the leading 0xfc)) & 0xff`, which comes to
`0x54` here — worth computing by hand once to confirm a reply is real and not line noise.

### Diagnostic tooling

The `/diag` and `/rpc` endpoints used to find the above are preserved in commit
`72f1f02` and were removed in the commit that follows it. Restore that file temporarily if
a link ever needs diagnosing again. `/diag` returned, in one call: CONNECT probes across
{2400, 9600} x {8E1, 8N1}; a passive listen; the same CONNECT with the TX/RX roles reversed
over PIO software serial; and a TX/RX short test. `/rpc` exposed `sys.info`, `line.probe`,
`line.short_test`, `uart.probe`, `uart.listen`, `pio.probe`, `hp.connect`, `hp.sync` and
`hp.status` for interactive probing.

Two lessons from that exercise are worth keeping:

- **Reading the line state with internal pulls proves nothing on a BSS138 breakout.** The
  board has 10k pull-ups to each rail and the RP2040's internal pulldown is only ~50-80k,
  so the pin reads high even with the JST physically unplugged. Count received bytes
  instead.
- **Always take a control reading with the unit disconnected.** The reversed-orientation
  probe only became meaningful once the disconnected baseline showed what "nothing
  attached" looks like.

### HTTP requests time out or are dropped

If most requests get no response while some succeed, the main loop is being starved by the
CN105 link rather than by anything in the network stack.

`hp.sync()` is **not** non-blocking, despite how it is usually described. Whenever the link
is down it calls `connect()`, and `connect()` costs about 6 seconds — two `delay(2000)`
calls plus two roughly 1-second waits. Calling it once per second against a dead link
leaves almost no time for `server.handleClient()`. Measured on a build that did exactly
that: 44 of 180 requests answered over 15 minutes, about 24%.

`loop()` therefore syncs only while `hp.isConnected()` and rate-limits reconnection to one
attempt every `CN105_RETRY_MS` (30 s). With that in place the same poll answers 12 of 12.
Keep this in mind before moving `hp.sync()` or shortening the retry interval.

### Nothing enumerates over USB at all

No `RPI-RP2` volume, no tty, and no USB attach events point at the **cable** before the
board. Many micro-USB cables are power-only. Two boards failing identically on one cable
is evidence about the cable, not the boards.

If a flash succeeds but no `/dev/tty.usbmodem*` appears, picotool's soft "reboot to
application" can leave USB half-initialised; a physical power cycle brings the CDC port up.

## Fixed issues

Both of these were previously listed as known issues; neither is documented by the
upstream library.

- **A command could revert changes made on the handheld remote.** HeatPump resyncs
  `wantedSettings` from the unit only on the first settings packet (or continuously
  with `autoUpdate` + `enableExternalUpdate()`, which this firmware does not use), so
  `POST /command` used to build the control packet from whatever HTTP last sent.
  Change the setpoint on the remote, post `{"fan":"AUTO"}`, and power/mode/temperature
  reverted. Fixed by `hp.setSettings(hp.getSettings())` at the top of the apply step.
- **A command in the first second or two after boot could be remapped to 31 °C.**
  The library's `tempMode` starts `false` and is only set when the first settings
  packet is parsed. Until then `setTemperature(10)` misses the 16–31 `TEMP_MAP` and
  falls back to `TEMP_MAP[0]` = 31 (`HeatPump.cpp`, `setTemperature`). `/command` now
  returns 503 until a SETTINGS reply (`0x62`, data type `0x02`) has been seen, detected
  through HeatPump's packet callback.

See "Build reproducibility" below for what the dependency pins do and do not
guarantee.

## Build reproducibility

All three external dependencies are pinned to exact versions, so a fresh clone
rebuilds this firmware rather than whatever is newest that day:

| Dependency | Pin | Resolves to |
|---|---|---|
| `platform` | `platform-raspberrypi.git#5d4561a` | maxgerhardt fork, `develop` as of 2026-09-10 |
| arduino-pico core | pinned *by* that platform commit | `fd65f6d4`, `ARDUINO_PICO_VERSION_STR 6.1.0` (pkg `1.60100.0`) |
| `swicago/HeatPump` | `@1.0.0` | registry 1.0.0 |
| `bblanchon/ArduinoJson` | `@7.4.3` | 7.4.3 |

Two notes on why the exact pins matter rather than ranges:

- The core version is chosen *inside* the platform's `platform.json`, not by this
  repo. Pinning `platform` to a commit is therefore what pins the core; a bare
  git URL tracks the fork's `develop` HEAD, and a fresh install can resolve a
  different core while this machine's cached copy keeps working.
- `handleCommand()` is built on behaviours established by reading library source
  rather than by documented contract: `HeatPump::sync()` performing exactly one
  action per call, `createInfoPacket`'s rotation through six `INFOMODE` request
  types (hence the explicit `RQST_PKT_SETTINGS`), and ArduinoJson promoting mixed
  int/float variant comparisons to `double` so `11` compares equal to `11.0f`.
  A minor-version bump could change any of these silently.

Verified 2026-10-23: with the pins in place, the platform re-resolved to the same
commit `5d4561a` and the same core 6.1.0, libraries unchanged at 1.0.0 / 7.4.3,
and the build succeeded (flash 387172 bytes, RAM 72960 bytes).

First flash with this version: [docs/FLASHING.md](docs/FLASHING.md).

Rebuilt 2026-10-25 from a clean PlatformIO install (Core 6.2.0) with the watchdog,
command-guard and event-ring changes: same pins, build succeeded with no warnings in
`main.cpp` (flash 395916 bytes, RAM 80388 bytes).

## Credits

- [SwiCago/HeatPump](https://github.com/SwiCago/HeatPump) — Arduino library implementing the Mitsubishi CN105 protocol.
- [earlephilhower/arduino-pico](https://github.com/earlephilhower/arduino-pico) — Pico Arduino core with WebServer and LEAmDNS.

## License

MIT. See [LICENSE](LICENSE).
