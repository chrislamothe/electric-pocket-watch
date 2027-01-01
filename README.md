# Electric Pocket Watch

Firmware that turns Waveshare's ESP32-S3 AMOLED boards into a pocket watch: classic analog
dials, screen off until you wake it, Wi-Fi only for setting the clock. Supported boards:
**ESP32-S3-Touch-AMOLED-1.75C**, **-1.75 / -1.75-B**, and **-2.06**.

**Install it from your browser:** <https://chrislamothe.github.io/electric-pocket-watch/>
(Chrome or Edge on a computer, USB-C data cable.)

---

## Features

- **Eight dials**, all running to the edge of the glass:
  - **Roman**: roman numerals with a running-seconds sub-dial at 6.
  - **Arabic**: arabic numerals with a red centre seconds hand.
  - **Black**: black dial, large cream numerals, an outer 5–60 minute ring and silver hands.
  - **Calendar**: triple calendar with a moon phase. It has day and month windows, a 1–31 date ring read by a brass pointer, a live moon-phase window at 6 and a red seconds hand.
  - **Railroad**: cream enamel, heavy serif numerals, spade hands and a seconds sub-dial.
  - **Railroad night**: the railroad dial inverted to black, the easiest on an AMOLED battery.
  - **Railroad 24** and **Railroad 24 night**: the traditional railroad 24-hour dial: red 13-24 inside
    the black 1-12, every five minutes numbered, blued spade hands (cream at night).
- **Favorite faces**: save the dials you use in Settings > Favorite faces, and PWR steps through only
  those.
- **Buttons, plus touch in Settings**: the watch is operated with BOOT and PWR. Touch works
  only while the Settings menu is open; the touch controller sleeps the rest of the time. The
  accelerometer and audio chips are not used and are powered down to save battery.
- **BOOT turns the screen on and off; PWR does everything else.** Only BOOT wakes the watch. The
  screen stays lit 10 s after the last button press (adjustable).
- **Battery indicator**: twelve segments at the edge of the glass, one per hour. 12–1 is the first
  segment and 11–12 the last, so a full battery lights all twelve. When only 12–1 and 1–2 are left
  (about 17 % or less) they turn red. While charging the segments are blue; a full green ring means
  charging is complete.
- **Knows its battery**: the percentage follows the battery that is attached. The watch learns its voltage curve
  from the last run from full to empty; until then it uses the curve of the battery the board comes with. A
  full charge from below 20 % also measures what the battery really holds, and Settings > System then shows
  "About 130 of 230 mAh left". While it charges the percentage goes by the charge put in, at the pace of the last
  full charge. All of it starts again when the battery is changed.
- **Charging**: plugging in turns the screen on (at once on a computer, within a minute on a charger if the
  watch was asleep), and it stays on while USB power is connected. After the normal screen-on time it dims to 20 %; a button press
  brightens it again (the first press of either button only brightens). BOOT turns it off as usual. Can be
  turned off in Display settings.
- **Time sync over Wi-Fi**: at power-on, once a day while the screen is off or the watch charges (every 6 hours on the
  1.75C, which has no clock chip; more often on the first day, while the watch measures its own clock), and from
  Settings > Time > Sync now. It uses your saved network, or at power-on and by hand an open network if allowed.
  Wi-Fi is off the rest of the time.
- **Time zones**: 58 cities with their clock changes, or a fixed UTC offset (Settings > Time > Time zone).
- **Settings on the watch**: double-press PWR; touch an item, or press PWR to move the highlight
  and hold it to select. Favorite faces, live Wi-Fi status, brightness, screen-on time, battery indicator,
  restart and factory reset. The Wi-Fi network itself is saved from the install web page over USB.
- **Recovers from hangs**: a watchdog reboots the watch if the firmware ever locks up. Holding PWR for
  about 7 seconds cuts the power without the firmware's help.

## Hardware

| Board (build ID) | Display | Touch | Clock chip | Status |
|---|---|---|---|---|
| ESP32-S3-Touch-AMOLED-1.75C (`175c`) | 1.75" 466×466 round, CO5300 | CST9217 | none | Tested on hardware |
| ESP32-S3-Touch-AMOLED-1.75 / 1.75-B / 1.75-G (`175`) | 1.75" 466×466 round, CO5300 | CST9217 | PCF85063 | Tested on hardware (1.75-B) |
| ESP32-S3-Touch-AMOLED-2.06 (`206`) | 2.06" 410×502 rectangle, CO5300 | FT3168 | PCF85063 | Tested on hardware |

All three: ESP32-S3R8 (8 MB octal PSRAM; the firmware uses 16 MB of flash), AXP2101 PMIC
(battery voltage, USB detect, software power-off), QMI8658 IMU (not used; powered down).
The 1.75-B is the standard 1.75 in a protective case and runs the `175` firmware; the 1.75-G
(GNSS) does too, without using its GPS. Each board needs its own firmware. On the 2.06 the round
dials are drawn in the 410×410 square centred on the screen.

Board differences the firmware handles (details in [boards/README.md](boards/README.md) and each
`boards/<id>/board/include/board.h`):

- **PWR button**: GPIO3 on the 1.75C, GPIO10 on the 2.06, but on the 1.75 / 1.75-B only through
  the TCA9554 I/O expander, whose interrupt is not wired to the ESP32. Since 0.16.5 PWR is not a
  wake source on any board (only BOOT wakes), so it is read only while the screen is on.
- **Clock chip**: the 1.75 / 1.75-B and 2.06 have a PCF85063 on the AXP2101's always-on RTC
  supply. The watch reads it at power-on and at every screen wake, and writes it after every time sync,
  so they keep the time while powered off. At power-on it also checks the chip's settings, which can be wrong
  after a battery change or from the factory firmware, and it measures the chip's rate from the daily syncs and
  corrects it.
- **2.06 board package**: Waveshare's registry package (v2.0.0) uses a different LVGL layer with an
  incompatible lock signature and registers the QSPI panel as an RGB panel. The 2.06 uses a local
  package (`boards/206/board/bsp_206.c`) built from the corrected copy in Waveshare's 2.06 factory
  firmware, with the same LVGL setup as the 1.75 boards.

## Installing

### From the browser (recommended)

1. Open <https://chrislamothe.github.io/electric-pocket-watch/> in Chrome or Edge on a computer.
2. Press BOOT so that the screen is on, plug the watch in with a USB-C **data** cable and click the button
   for **your board**. Pick the port that shows as *USB JTAG/serial debug unit*. No port? See *Not found by
   the computer* under [Status and known limits](#status-and-known-limits).
3. Choose **Install**. When it finishes, the page asks for your Wi-Fi network and password. The
   watch joins once, sets its clock and turns Wi-Fi off again.

Installing again keeps the saved settings, favorite faces and Wi-Fi. If the installer offers to erase
the device, that clears them. Browser USB access isn't available on iOS or Android.

### From the command line

The page also holds one merged image per board (`175c`, `175`, `206`), flashed at offset 0. This also
erases the saved settings and Wi-Fi.

```sh
curl -LO https://chrislamothe.github.io/electric-pocket-watch/firmware-206.bin
esptool.py --chip esp32s3 -p COM3 -b 460800 write_flash 0x0 firmware-206.bin
```

## Using the watch

| Action | Result |
|---|---|
| **BOOT** press (screen off) | Wake |
| **BOOT** press (screen on) | Screen off |
| In Settings: **BOOT** press | Back to the watch face (press again to turn the screen off) |
| **PWR** press | Next favorite face, or the next face if none are saved (read after ~0.35 s, to allow a double press) |
| **PWR** double press | Open or close Settings |
| In Settings: **PWR** press / hold | Highlight the next item / select it |
| **PWR** press (screen off) | Nothing: only BOOT wakes the watch |
| Powered off: **PWR** press or USB | Power on |
| **PWR** held for about 7 seconds | Power cut by the hardware, if the watch ever freezes |

Power off is in **Settings > System > Power off** (select twice).

### Settings

- **Favorite faces**: select a face to save it (filled star), select it again to remove it. With
  favorites saved, PWR steps through only those. With none saved, it steps through all eight.
- **Wi-Fi**
  - Live status: radio state, saved network, last sync time and result.
  - **Set time now**
  - **Use open Wi-Fi**: on by default.
  - **Forget network**
- **Time**
  - Live status: where the time comes from, how accurate it is, the last check against network time.
  - **Sync now**
  - **Time zone**: a region, then a city. Each city shows its time, so the right one is easy to tell.
  - **Set by hand**: hour, minute, day and month, up or down by one, and "Seconds :00 now" to select as another
    clock passes :00.
  - **Auto sync** and **Auto-calibrate**: on by default. **Reset calibration**.
- **Display**: brightness (20 / 40 / 60 / 80 / 100 %), screen-on time (5 / 10 / 20 / 30 s / always), on while
  charging (default on), battery indicator on/off.
- **System**: version, battery (charge left, size in mAh, this run and the last), **Send log over USB**, **Power off** (select twice), **Restart**,
  **Factory reset** (select twice).

The Wi-Fi network is set from the install page over USB: **Connect watch → Change Wi-Fi**.

### Time

The 1.75C has no clock chip, so its time is lost on power-off; the 1.75 / 1.75-B and 2.06 keep
time in their PCF85063 (see Hardware). Four servers of `pool.ntp.org` are asked, the round trip is
measured and taken out, and answers that contradict each other are refused. That should place the time
within a few hundredths of a second.

- **When**: about 3 s after power-on, once a day (1.75C: every 6 hours) while the screen is off or the watch
  charges, and with **Sync now**.
- **Learning**: every sync shows how far the watch had drifted, and it corrects for that from then on.
  A new watch syncs after 1, 2, 4... hours at first (6 hours on the boards with a clock chip) until it
  knows its own rate. Setting the time by hand teaches it too, more slowly.
- **Networks**: the saved one, also if it is hidden. Without it, power-on and **Sync now** try up to three
  open networks, if allowed; the automatic sync does not. Networks with a login page (hotels, cafés)
  usually block the time servers; the watch reports that and moves on.
- **Expected accuracy** between syncs: about a second on the 1.75C in reach of its network, 2-4 seconds a day away
  from it; under a second on the boards with a clock chip. [docs/TIMEKEEPING.md](docs/TIMEKEEPING.md) has the measurements.
- **Time zone**: a new watch shows Los Angeles time until you pick another city. The choice stays through updates,
  restarts and battery changes. Without Wi-Fi, pick the zone first and set the time by hand after that: a new zone
  moves the time shown. The clock changes are built in (IANA time zone database 2026f), so a country that changes
  its rules needs an update. Until then, and for the few places not in the list, use **UTC offset**.

## Building from source

Requires **ESP-IDF v5.5.5**.

Pick the board with `-D BOARD=175c` (default), `175` or `206`; use one build directory per board.

```sh
idf.py -B build-206 -D BOARD=206 set-target esp32s3
idf.py -B build-206 -D BOARD=206 build
idf.py -B build-206 -p COM3 flash monitor
```

Each board has its own component lock file (`dependencies.<id>.lock`), so every build uses the same
component versions. To update them, delete the file and build. CI
(`.github/workflows/build.yml`) runs the host tests, builds all three boards in the
`espressif/idf:v5.5.5` container, prints the key `sdkconfig` values so an option that gets ignored is
visible, and uploads the merged binaries. On `main` it also publishes `site/` to GitHub Pages (ESP Web
Tools) with one install button and manifest per board: the new build under "Test builds", and under
"Stable" the version named in `site/stable.txt` ([docs/RELEASING.md](docs/RELEASING.md)).

Useful `idf.py menuconfig` options are under **Electric Pocket Watch**:

| Option | Default | Notes |
|---|---|---|
| `WATCH_AWAKE_MS` | 10000 | Default screen-on time (Settings overrides it) |
| `WATCH_SLEEP_ON_USB` | n | With USB power the watch idles instead of light-sleeping, so the serial log stays up |

### Project layout

```
boards/<id>/board/  per-board pins, PWR button, board package (see boards/README.md)
main/
  main.c            boot sequence, boot-time sync
  controller.c      screen on/off, buttons, light sleep and wake sources
  buttons.c         BOOT and PWR: short, long and double presses
  faces.c           face manager, battery indicator, status messages
  faces_fav.h       which face PWR goes to, given the saved favorites
  face_analog.c     Roman, Arabic, Black
  face_calendar.c   triple calendar / moon phase
  face_railroad.c   Railroad, Railroad night, Railroad 24 and Railroad 24 night
  settings_ui.c     on-watch Settings menu; settings.c stores the values (NVS)
  clock.c           the time: anchor, sleep correction, sync schedule, history
  clock_model.c     its arithmetic, without hardware (tests/host)
  clock_rtc.c       PCF85063 clock chip (1.75 / 1.75-B, 2.06)
  ntp.c             network time with measured round trips (tests/host)
  net.c             Wi-Fi join and scan, open-network fallback
  improv.c          Improv Wi-Fi over USB serial (used by the install page)
  display.c         panel + LVGL start-up; display_dma.c: preallocated strip buffer
  lowpower.c        panel deep standby and wake, sleep statistics
  touch.c           touch controller, awake only while Settings is open
  usb_link.c        makes sure a computer finds the watch, also asleep; usb_link_step.h, usb_link_pulls.h (tests/host)
  axp.c             AXP2101: battery, charger, power key, power off
  battery.c         the attached battery: its size, measured while it charges, and its voltage curve
  battery_model.c   the arithmetic of it, without hardware (tests/host)
  parked.c          powers down the unused accelerometer and audio chips
  splash.c          boot screen, "Battery empty" message
  battlog.c         battery log in its own flash partition (battlog_run.h: runs in it); evlog.c: recent events; crashlog.c: last crash
  fonts/            Abril Fatface digits for the railroad dials (generated with lv_font_conv)
site/               install page, manifest, and stable.txt: which version is the stable one
tests/host/         clock, network time, battery, USB and favorite faces tests, run on a PC: make -C tests/host
tools/              CI: stable.sh, site.sh; wifi.py: command-line Improv client, for debugging
docs/               timekeeping measurements and design, making a version stable, cleanup list
```

### Board notes

| Signal | 1.75C (verified on hardware) | 1.75 / 1.75-B | 2.06 |
|---|---|---|---|
| I²C bus (SCL/SDA) | 14 / 15 | 14 / 15 | 14 / 15 |
| I²C devices | AXP2101 0x34, QMI8658 0x6B, CST9217 0x5A, ES8311 0x18, ES7210 0x40 | same + TCA9554 0x20, PCF85063 0x51 | AXP2101 0x34, QMI8658 0x6B, FT3168 0x38, PCF85063 0x51, ES8311 0x18, ES7210 0x40 |
| BOOT button | GPIO0, active low | GPIO0 | GPIO0 |
| PWR key (SYS_OUT, high while held) | GPIO3 | TCA9554 P4 | GPIO10 |
| IMU interrupt (unused) | GPIO21 = INT1 | GPIO21 = INT2 (INT1 on TCA9554 P6) | GPIO21 = INT1 |
| LCD reset / touch reset | GPIO1 / GPIO2 | GPIO39 / GPIO40 | GPIO8 / GPIO9 |
| Speaker amplifier enable | GPIO46 | GPIO46 | GPIO46 |
| Other | | RTC INT on TCA9554 P3 | vibration motor GPIO18, RTC INT GPIO39 |
| AXP2101 IRQ | not routed | TCA9554 P5 | not routed |

- The QMI8658 keeps power across ESP32 resets, so it is soft-reset before being powered down.
- Light sleep wakes on BOOT (GPIO0, low level) through per-pin GPIO wake, plus the timer.
- **Display memory**: Waveshare's BSP streams the PSRAM draw buffers to the panel through
  ~46 KB internal-RAM bounce buffers. Wi-Fi/lwIP buffers are moved to PSRAM and 128 KB of internal
  RAM is reserved. The SPI driver used to allocate a fresh internal-RAM copy for every strip;
  when that failed the strip was dropped and the panel kept stale pixels (ghosts, wrong battery
  segments). Since v0.8.5 the watch allocates one strip buffer at boot and copies each strip into
  it through the adapter's draw-bitmap callback (`main/display_dma.c`), so no allocation happens
  per frame. The Wi-Fi driver is also unloaded after every sync or scan.

## Status and known limits

- **Battery**, from full to empty with the screen off nearly all the time: the 1.75C 6 days (its own 500 mAh cell,
  0.16); the 2.06 5.5 days (a 500 mAh cell in place of its own, 0.18) and 2 days on its own; the 1.75-B 6 days on
  0.16 and, since only BOOT wakes it (0.16.5), more than twice that: 3.93 V after 6.2 days instead of 2.7. With the
  screen always on, about 6 hours (1.75C). Below 3.35 V the watch shows "Battery empty" and powers itself off;
  USB or PWR turns it on again.
- **What the batteries hold**: the AXP2101 cannot measure current, so the size comes from the time a charge takes at
  the charger's set current, which is good to 20 %. By that measure the cell that comes with the 2.06, stamped
  400 mAh, holds about 230 (five charges between 180 and 260); the 1.75C's, stamped 500, about 545.
- **Percentage**: with one curve for every battery (until 0.19.3) it was up to 30 points too high on the 1.75-B's
  battery and on a 500 mAh cell in the 2.06. The curve learned from one run was within 4 points on the next run
  of the same battery. A battery of another make is off like that until its first run from full to empty. While
  charging, versions before 0.20.2 showed the AXP2101's own percentage, which jumped by up to 35 points at the plug.
  Now nothing jumps; over nine charges from the logs the percentage was 1-6 points off on average once one full charge
  had been seen, and up to 24 during that first one.
- **USB while asleep**: USB power cannot wake any of the boards. Since 0.19.5 a computer can: it resets the USB data
  lines when it sees the watch, and that wakes it. If no computer answers, the watch leaves the bus and comes back,
  up to four times. A charger does neither, so the watch looks for USB power once a minute (every 30 s on the 1.75C).
  Seen working on a 2.06 and a 1.75C (Dec 28 to 31: found within 2 s every time); the 1.75-B has not been tried yet.
- **Not found by the computer** (0.16.3 to 0.19.4): plugged in with the screen off, those versions switch their USB
  pull-up off and never on again. Another cable, another port or a restart does not help, only cutting the power: hold
  PWR for about 8 seconds, then press it. To avoid it: BOOT first, then the cable.
- **Screen-off power**: the display panel is in deep standby (its memory is lost; on wake it is reset,
  re-initialised and redrawn before it lights, about 0.9 s), the touch, motion and audio chips are powered
  down or asleep, and the processor is in light sleep. Settings > System shows how much of the
  screen-off time it really slept, and any failed panel or touch power transitions.
- **Logs**: Settings > System > Send log over USB prints the battery log (one record per 15 min, every
  2 min below 3.5 V), recent events, the clock's history and the last crash, if any. Nothing leaves the
  watch any other way.
- **2.06**: the round dials are drawn 410 pixels wide with full-size numerals, so a few of them run into
  each other: the 5 and 7 (Railroad) and the VI (Roman) into the seconds dial, and on Calendar the windows
  cover the 11, 1 and 6.
- Planned: hinged-lid opening animation, alarm with chime.

## License

MIT, see [LICENSE](LICENSE). Third-party components keep their own licenses (below); the Abril
Fatface font is under the SIL Open Font License.

## Credits and third-party licenses

- [LVGL](https://lvgl.io) 9.5: MIT
- [Waveshare BSP](https://components.espressif.com/components/waveshare/esp32_s3_touch_amoled_1_75c): Apache-2.0
- [Abril Fatface](https://fonts.google.com/specimen/Abril+Fatface): SIL Open Font License
  (`main/fonts/OFL-AbrilFatface.txt`)
- [ESP Web Tools](https://github.com/esphome/esp-web-tools) and the
  [Improv Wi-Fi](https://www.improv-wifi.com/) protocol
- [ESP-IDF](https://github.com/espressif/esp-idf): Apache-2.0
