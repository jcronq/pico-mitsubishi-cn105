# Flashing the barn mini-split controller

This is meant to be the last time anyone has to climb up there. After it, updates and
restarts work over WiFi. The heat pump keeps heating on its own the whole time; leave it on.

## At home

1. Get the reviewed version:

       cd pico-mitsubishi-cn105
       git checkout master && git pull

2. Add **one new line** to your existing `include/secrets.h` (your WiFi lines stay as they are):

       #define OTA_PASSWORD     "at-least-12-characters"

   No quotes or backslashes inside. Save it in your password manager: later updates and
   remote restarts need it. The build stops with a clear message if it is missing.

3. Build, and note the `Firmware version:` line. It should not end in `-dirty`.

       pio run -e pico_w

4. Build the old firmware as plan B:

       git worktree add ../cn105-old 7efa0db
       cp include/secrets.h ../cn105-old/include/
       (cd ../cn105-old && pio run)

5. If you have a spare Pico W: flash it now as in "On site" step 2, and do steps 3, 6 and 7
   with its own address (your router lists it). That tests everything except the heat pump,
   and in the attic you could then simply swap boards.

**Bring:** the Mac (charged, on the home WiFi up there), a micro-USB **data** cable, a light,
a phone for a photo of the plug before you touch it.

## On site

**Never have USB and the heat pump plug connected at the same time.** Both feed 5 V.

1. Take a photo of the plug. Unplug the 5-pin plug (and any USB cable) from the board.

2. Hold BOOTSEL, plug in USB from the Mac, let go. A drive `RPI-RP2` appears.

       cp .pio/build/pico_w/firmware.uf2 /Volumes/RPI-RP2/

   An error like `fcopyfile failed: Device not configured` at the end is normal. It worked if
   the drive disappears by itself.

3. Still on USB, wait 30 seconds and check WiFi:

       curl http://10.20.30.100/info

   `fw_version` must be the version you noted. `"state":"never_up"` is right for now.

4. Unplug USB. **Then** plug the 5-pin plug back in, the same way round as in the photo.

5. Wait a minute:

       curl http://10.20.30.100/status

   You want `"connected":true`, a believable `room_temp` and a small `reading_age_s`.

## Before you close the cover

6. **Test an update over WiFi.** This is the step that means you never have to come back.
   First wait until `/info` shows `"confirmed":true` (about 3 minutes after step 4), then:

       FW_TAG=ota pio run -e ota -t upload

   If macOS asks whether Python may accept incoming connections, allow it. After a minute
   `/info` must show a `fw_version` ending in `-ota` and `"reset_reason":"ota"`, and about
   3 minutes later `"confirmed":true` again. It is the same firmware; leave it on.

7. **Test the remote restart** (use your password):

       curl --digest -u 'admin:YOUR-PASSWORD' -X POST http://10.20.30.100/reset

   It answers `rebooting`; within a minute `/info` shows `"reset_reason":"requested"`, and
   `/status` shows `"connected":true`.

All good: close the cover. Tell Alice, and give her the password for remote restarts.

## If something is wrong

| what you see | what to do |
|--------------|------------|
| No `RPI-RP2` drive | Charge-only cable, or BOOTSEL was let go too early. Try again, other cable. |
| Step 3: no answer | Wait 2 minutes. Check the router for `barn-minisplit`: maybe it has a new address. Otherwise the WiFi lines in `secrets.h` are wrong: fix, `pio run -e pico_w`, back to step 2. |
| Step 5: `connected` stays false, `bytes_received` is 0 | The plug: not fully in, or a loose contact. Reseat it, wait a minute. |
| Step 5: `bytes_received` grows, `frames_ok` stays 0 | Poor contact or noise. Reseat the plug and check the ground wire. |
| Step 6: `Authentication Failed` | `secrets.h` changed since you flashed. Same password for both. |
| Step 6: `No response from device` or no progress | The Mac is on another network than the board, or its firewall blocks Python. |
| Step 6: old version is back, `rolled_back_from` is set | The safety net worked, the update did not. Leave it, tell Alice. |
| Nothing works | Plan B: steps 1, 2 and 4 with `../cn105-old/.pio/build/pico_w/firmware.uf2`. |

If `connected` is still false after all that but step 3 works, you can close up anyway: the
board keeps trying by itself, and it can be updated from home.
