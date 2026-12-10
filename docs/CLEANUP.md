# Cleanup list

Diagnostics and scaffolding added while stabilising timekeeping and battery life. Remove, shrink or
put behind a debug setting once the 2.06 drain is fixed and 0.16.x is promoted to stable. Add to
this list whenever something temporary goes in.

## Remove when its job is done

| Item | Where | Added | Remove when |
|---|---|---|---|
| Rail test (block rotation, Settings item, `RAILLAB` lines) | `main/raillab.c/.h`, `controller.c` hooks, `settings_ui.c` `on_raillab`, `battlog.c` `raillab_dump()`, `main.c` `raillab_init()` | 0.16.3 | The 2.06 drain cause is found and a permanent "output off during sleep" replaces it |
| Sleep test (block rotation, deep-sleep block, quiet boot, Settings item, `SLEEPLAB` lines) | `main/sleeplab.c/.h`; hooks in `main.c` (`sleeplab_early`, `sleeplab_init`, boot-sync skip), `controller.c` (screen on/off, tick, quiet boot), `settings_ui.c` `on_sleeplab`, `battlog.c` `sleeplab_dump()` | 0.16.7 | The 1.75 / 2.06 sleep drain is found and the fix is permanent |
| Panel re-standby helper | `lowpower_panel_restandby()` in `main/lowpower.c` | 0.16.7 | With the sleep test |
| `sleeplab` NVS namespace on 1.75 / 2.06 units | NVS | 0.16.7 | Erase once on boot in the cleanup build |
| Rail test Settings item | removed in 0.16.7 (results still dumped) | 0.16.7 | Remove the rest with the rail test |
| Crash-decode workflow | `.github/workflows/decode.yml` | 0.16.6 | Keep: useful for any crash log |
| Raw AXP register access | `axp_reg_get/set()` in `main/axp.c/.h` | 0.16.3 | With the rail test (keep only if the permanent fix needs it) |
| Panel wake-failure accessor | `lowpower_wake_failures()` | 0.16.3 | With the rail test |
| `raillab` NVS namespace on 2.06 units | NVS | 0.16.3 | Erase once on boot in the cleanup build |
| Clock lab firmware | `main/clocklab.c/.h`, `CONFIG_WATCH_CLOCK_LAB`, `sdkconfig.lab*`, `WATCH_NAME` switch in `version.h` | 0.15.x | Timekeeping confirmed on all boards; move to a separate branch/workflow |
| Lab CI jobs (6 builds per run) and the Clock lab card | `.github/workflows/build.yml` `lab` matrix, `site/index.html` | 0.15.x | With the clock lab |
| `clocklab` NVS namespace on units that ran a lab | NVS | 0.15.x | Erase once on boot |
| Stale 0.15 sleep-learning key `slp_ppm10` | NVS `watch` namespace | 0.15.0 | Erase once on boot |

## Shrink or put behind a "Diagnostics" setting (off by default)

| Item | Where | Notes |
|---|---|---|
| Event log (RTC-memory ring, 96 entries) and its dump at every boot | `main/evlog.c`, calls throughout | Keep the mechanism; drop chatty events (`btn`, `btn_end`, `off`, `usb_re`, `touch_na`, `wifi_sc`) and the boot-time dump |
| Per-screen-off `off` events | `lowpower.c` | Covered by the battery-log columns |
| Battery log 15-minute wakes | `main/battlog.c` | ~0.04 mAh/day; consider hourly or diagnostics-only |
| Interval sleep stats packed into the boot-only `reset/pon/poff` fields (flag 0x10) | `battlog.c` | Replace with a proper record format v2 (versioned) |
| `SYSTEM` block in the USB log: AXP register dump, I2C scan, heap, raw battery | `battlog.c` `system_dump()`, `axp_dump()` | Keep version/battery/sleep summary; AXP dump and I2C scan diagnostics-only |
| Touch "not answering" event and reset retry | `main/touch.c` | Keep the warning for real I2C errors; drop the retry if it never fires |
| Verbose `ESP_LOGI` lines | `controller.c` screen ON/OFF with DMA heap figures, `faces.c` battery indicator, `clock.c` reference details | Demote to `ESP_LOGD` |

## Keep (product features, not cleanup)

- Crash capture (core dump partition, `CRASH` lines, ELF artifacts in CI).
- Reference history `CLOCKHIST` and calibration record `CLOCKCAL`.
- Two-part installer (keeps settings across updates).
- USB re-announce after a plug-in during sleep.

## Other tidy-ups

- `docs/TIMEKEEPING.md`: move the lab history (runs 1-6) to an appendix; keep the design and current results at the top.
- Stable build warning `stage1_loop defined but not used` (old stable code) disappears when stable moves to 0.16.x.
