# Cleanup list

Diagnostics and scaffolding added while stabilising timekeeping and battery life. Remove, shrink or
put behind a debug setting once a version with all three boards is stable (docs/RELEASING.md). Not before:
the week of testing needs them, and what was tested is what gets released. All of them together cost well
under 1 % of the battery and print only over USB. Add to this list whenever something temporary goes in.

## Done in 0.17.0

- Rail test (0.16.3) and sleep test (0.16.7-0.16.11): code, Settings item, controller and boot
  hooks, `RAILLAB` / `SLEEPLAB` lines, `BOARD_SLEEPLAB_BARE`, the rail-switching helpers
  (`axp_reg_get/set`), `lowpower_wake_failures()`. History: git v0.16.3-v0.16.11.
- One-time cleanup at boot (`drop_lab_data()` in `main.c`): NVS namespaces `clocklab`, `raillab`,
  `sleeplab`, the 0.15 key `slp_ppm10`, and the stored 0.16.5 Settings crash (builds c9cb0943d (2.06),
  b4f13541f (1.75C) and, from 0.18, a3f921b02 (1.75 / 1.75-B),
  fixed in 0.16.6). Each is checked first; a clean unit writes nothing. Remove the helper once no
  unit runs anything older than 0.17.0.

Kept: crash-decode workflow (`.github/workflows/decode.yml`), the charger settings written at boot
(`axp_configure_charger()`), the PMIC register line in the USB log.

- 0.18: the 0.17 clock history converter (`hist_migrate()` in `clock.c`) and the old NVS key `hist`: remove
  once no unit runs anything older than 0.18.
- 0.19: what earlier network references are worth (`hist_old_refs()`, `RTC_ROUGH_MIN_S` and the 650 ms in
  `store_init()`, `clock.c`): remove once no unit runs anything older than 0.19.
- 0.19.6: the power sessions of older clock records (`hist_runs()`, `clock.c`): remove once no unit runs anything
  older than 0.19.6.

## Shrink or put behind a "Diagnostics" setting (off by default)

| Item | Where | Notes |
|---|---|---|
| Event log (RTC-memory ring, 96 entries) and its dump at every boot | `main/evlog.c`, calls throughout | Keep the mechanism; drop chatty events (`btn`, `btn_end`, `off`, `touch_na`, `wifi_sc`) and the boot-time dump |
| Per-screen-off `off` events | `lowpower.c` | Covered by the battery-log columns |
| Battery log 15-minute wakes | `main/battlog.c` | 0.13 mAh/day at most (up to 5 mC a wake-up, see `USB_LOOK_US`); hourly would do. Not diagnostics-only any more: `battery.c` learns the battery's curve from it (0.19.4) |
| Interval sleep stats packed into the boot-only `reset/pon/poff` fields (flag 0x10) | `battlog.c` | Replace with a proper record format v2 (versioned) |
| `SYSTEM` block in the USB log: AXP register dump, I2C scan, heap, raw battery | `battlog.c` `system_dump()`, `axp_dump()` | Keep version/battery/sleep summary; AXP dump and I2C scan diagnostics-only |
| The last 16 USB cables in NVS (`USBLOG`, two writes a cable) | `main/usb_link.c` | 0.19.5. Drop once every board has shown that a computer finds it asleep; the `usb` events stay |
| The clock chip's registers in the log (`RTCREG`) and the last odd start in NVS (`rtc_odd`) | `main/clock.c` | 0.19.6. Drop once it is clear what a battery change does to the chip; the check itself stays (`clock_rtc.c`) |
| The temperature with every clock check (`temp_c` in `CLOCKHIST`), one reading every 15 min while asleep | `main/clock.c`, `controller.c`, `axp_die_temp_c10()` | 0.20.2. Drop if the 1.75C's rate does not follow it; else it becomes the input of a correction |
| `BATTPACE` line in the USB log | `main/battery.c` | 0.20.2. Drop once the percentage while charging has been seen right on every board |
| Touch "not answering" event | `main/touch.c` | Keep the warning and the reset retry: it fired on the 2.06 on Dec 28 (menu open for 3 min) and brought the touch back |
| Verbose `ESP_LOGI` lines | `controller.c` screen ON/OFF with DMA heap figures, `faces.c` battery indicator, `clock.c` reference details | Demote to `ESP_LOGD` |

## Keep (product features, not cleanup)

- Crash capture (core dump partition, `CRASH` lines, ELF artifacts in CI).
- Reference history `CLOCKHIST` and calibration record `CLOCKCAL`.
- Two-part installer (keeps settings across updates).
- Making sure that a computer finds the watch (`main/usb_link.c`): pull-ups at every start, woken by the computer,
  appearing again when nothing answers.

## Other tidy-ups

- `docs/TIMEKEEPING.md`: move the lab history (runs 1-6) to an appendix; keep the design and current results at the top.
- 2.06 dials (410 px, numerals not scaled down): on Railroad the 5 and 7 and on Roman the VI run into the seconds
  sub-dial; on Calendar the day/month windows cover the 11 and 1 and the moon window covers the 6.
- Install page: the last sentence of "On the watch" is about stable 0.8.7. Remove it when stable moves on, with
  the `rebuild` case in `tools/stable.sh`.
