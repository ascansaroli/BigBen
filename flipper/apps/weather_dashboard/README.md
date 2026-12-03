# Weather Dashboard (Flipper Zero app)

A passive Sub-GHz weather-sensor viewer. It listens on the common weather-sensor
frequencies, decodes the unencrypted broadcasts that wireless outdoor
thermometers already send every minute, and shows the latest reading on screen:
temperature, humidity, channel, sensor id, battery state, and a frame counter.

**It only ever receives. There is no transmit code in this app** — which is
also what keeps it on the right side of the law. Listening to public,
unencrypted broadcasts is legal in most places.

## Controls
| Key | Action |
|---|---|
| Left / Right | change frequency (433.92 / 315 / 868.35 MHz) |
| OK | pause / resume receiving |
| Back | exit |

## How to build and install

This is C and compiles against the Flipper firmware SDK using **ufbt** (the
"micro Flipper Build Tool"). You run these on your own computer, not on the
Flipper.

1. Install ufbt (needs Python 3):
   ```
   python3 -m pip install --upgrade ufbt
   ```
2. From this app folder, with the Flipper plugged in over USB:
   ```
   cd flipper/apps/weather_dashboard
   ufbt            # builds weather_dashboard.fap
   ufbt launch     # installs it to the SD card and runs it
   ```
   `ufbt` on its own just builds; `ufbt launch` builds, copies the `.fap` to
   `SD Card/apps/Sub-GHz/` and starts it.

   The first `ufbt` run downloads the matching firmware SDK automatically. If
   you're on custom firmware (Unleashed / Momentum / RogueMaster), point ufbt
   at that SDK once with `ufbt update --channel=...` — tell me which firmware
   and I'll give you the exact command.

3. Without a cable you can also just copy the built `weather_dashboard.fap` to
   `SD Card/apps/Sub-GHz/` with qFlipper, then run it from
   **Apps → Sub-GHz → Weather Dashboard** on the Flipper.

## If `ufbt` prints errors

The Flipper firmware API moves between versions, so a symbol name here might not
match your exact firmware. That's expected and quick to fix — **paste me the
compiler error** and I'll adjust the code. Likely spots: the `subghz_devices_*`
radio API (older firmware used `furi_hal_subghz_*` directly) and the exact
field keys sensors use (`Temp`, `Hum`, `Channel`, `Batt`).

## Notes on what you'll see
- Not every 433 MHz device is a weather sensor; car fobs and doorbells also live
  there. The app only displays frames that decode as a known protocol, and only
  pulls out weather-ish fields, so non-weather traffic mostly shows as a
  protocol name with `--.-` temperature.
- If nothing shows up, your neighborhood sensors may be on 315 MHz (common in
  North America) — press Right to switch.
