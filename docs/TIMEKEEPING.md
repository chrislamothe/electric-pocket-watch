# Electric Pocket Watch: Timekeeping Report and Rebuild Plan

Status as of 2026-11-23. Repository: `chrislamothe/electric-pocket-watch`, branch `main`, head `25d896d`
(watch firmware v0.15.0 clock layer; clock lab firmware v0.15.4).

This document is written to be handed to other tools. Each statement is labelled where it matters:
**[measured]** came from a device run, **[verified]** was checked against source code or vendor
documentation, **[inferred]** is a reasoned conclusion not yet proven, **[decision]** is agreed with the
owner, **[open]** is unresolved.

---

## 1. Requirements from the owner

1. Timekeeping is the most important function of the project. "It'd be a failure without it." [decision]
2. Battery life is the second priority; it must not be traded away silently for timekeeping. [decision]
3. **No added hardware.** The stock **ESP32-S3-Touch-AMOLED-1.75C is the main test platform** and must stay
   supported. Boards: 1.75C (no RTC chip), 1.75 / 1.75-B and 2.06 (PCF85063 RTC). [decision]
4. The timekeeping layer is to be rebuilt from the ground up, not patched. [decision]
5. The owner's specification ("Replacement Timekeeping Layer", 2026-11-21, revised with section 18
   "Calibrated Internal Clock Sleep") governs the design. Key points from it:
   - A clock service owns UTC; the libc clock is only a compatibility mirror.
   - Every published time comes from an accepted, identified source sample. No build-time or NVS
     timestamp is ever "present time".
   - Uncertainty is tracked and never shown as zero; unqualified accuracy is shown as degraded.
   - Only the service touches RTC hardware or applies UTC; network delivers measurements.
   - Sleep: prepare/resume handshake (not a lock held across sleep); each successful sleep invalidates
     the awake mapping.
   - RTC boards re-acquire from the RTC on wake; RTC writes only from a network/manual reference,
     verified by read-back and advancement.
   - 1.75C: software holdover model `R = g_a*A + g_s*S + b*N` (awake time, sleep time, number of
     sleeps), **fitted offline**, loaded as a qualified versioned record; **no online adaptive learner**
     in version one; **no silent scheduled Wi-Fi** to hide drift.
   - Pure model module with host tests; standalone clock firmware before UI integration; hardware
     acceptance per board. Proposed target: <= 2 s/day displayed error offline (to be agreed).
6. Observed symptom reported by the owner: **all boards lose about 15 minutes per day** (earlier also
   reported "about 12 minutes per day"; the 1.75-B was once reported at ~10 s/day before v0.13.1).
   Exact firmware versions and intervals for those observations are not recorded. [open]

## 2. Hardware and platform facts

| Item | Value | Status |
|---|---|---|
| SoC | ESP32-S3, ESP-IDF v5.5.5 | verified |
| ESP32 32 kHz crystal | Not fitted on these boards (GPIO15/16 used for I2C etc.) | verified (pin map) |
| Slow clock (sleep timebase) | `CONFIG_RTC_CLK_SRC_INT_8MD256` (RC_FAST / 256) in the watch build | verified |
| RTC chip | PCF85063 at I2C 0x51 on 1.75 / 1.75-B / 2.06; absent on 1.75C | verified |
| Awake timebase | 40 MHz crystal (esp_timer) | verified |

ESP-IDF v5.5.5 behaviour relevant to timekeeping [verified from source]:

- `components/esp_hw_support/sleep_modes.c`: before **every** light sleep the slow clock is
  re-calibrated over **`RTC_CLK_SRC_CAL_CYCLES` = 10 cycles**; after waking, esp_timer is advanced by
  slow-clock ticks x that calibration, then `esp_set_time_from_rtc()` updates libc time. esp_timer and
  libc time are therefore **not independent** of the sleep clock.
- `CONFIG_RTC_CLK_CAL_CYCLES` applies to boot calibration, **not** to the per-sleep calibration.
- `components/lwip/apps/sntp/sntp.c`: `sntp_sync_time()` is a **weak** function whose default calls
  `settimeofday()` and then the notification callback that `esp_netif_sntp_sync_wait()` waits on.
  Overriding it lets SNTP deliver a measurement without setting the clock (the wait must then be
  replaced).

## 3. History of the timekeeping code (what was tried)

| Version | Commit | Change | Outcome |
|---|---|---|---|
| <= v0.12 | - | libc time; RTC (1.75 boards) read only at cold boot; SNTP sets clock | Drifts between syncs |
| v0.13.1 | dac957c | Hourly step of system clock to PCF85063 (edge-timed); second-aligned RTC writes | Patch; owner reports large daily loss on all boards |
| v0.14.0 | af3bb5a | `timesvc.c`: one module, lock, monotonic scheduling, wake check, recovery policy, online drift learning | Patch; superseded |
| v0.15.0 | 1f8728e | **New clock layer from scratch**: `clock.c` + `clock_rtc.c` (see section 5) | Compiles on all boards; not run on hardware; does not yet conform to the spec (section 6) |
| v0.15.1-4 | 2c363f5..8f746c5 | **Clock lab firmware** (`clocklab.c`) for measurement | Two runs completed (section 4) |

## 4. Measurements (clock lab)

### 4.1 Method [verified: `main/clocklab.c`]

Lab firmware (`CONFIG_WATCH_CLOCK_LAB=y`, no UI, same peripheral power-down as the watch) runs blocks of
a single activity. Each block is bracketed by an SNTP measurement taken through the overridden
`sntp_sync_time()` hook (UTC plus the esp_timer instant it arrived; the clock is never set), radio off
in between. Every `esp_light_sleep_start()` is timed with esp_timer immediately before and after;
S = summed successful sleep windows, N = count. Requested durations are not used. Error =
(esp_timer elapsed) - (network elapsed); negative = the watch loses time. On PCF85063 boards the RTC is
read on its seconds rollover at both ends (not yet run on such a board). Results persist in NVS and
print over USB.

SNTP endpoint noise: awake blocks scatter by roughly +-0.3 s over 30 min, i.e. a few hundred ppm on a
30-minute block. Treat single-block ppm values below ~300 ppm as noise.

### 4.2 Run 1: 1.75C, RC_FAST/256 (current watch configuration), 3 cycles, 13.4 h [measured]

| Block | Sleep length | Error per sleep | Rate (3 cycles) |
|---|---|---|---|
| AWAKE | none, 30 min | - | -42, -58, +258 ppm (noise) |
| FIFTH | 0.2 s x 3000 | -1.5 ms | -7524, -7429, -7480 ppm |
| SEC | 1 s x 1800 | -7.5 ms | -7570, -7491, -7508 ppm |
| MIN | 60 s x 60 | -449 ms | -7545, -7487, -7422 ppm |
| PROD | 900 s x 4 | -6.08 s | -6644, -6707, -6914 ppm |
| LONG | 1800 s x 2 | -9.29 s | -4864, -5504, -5114 ppm |

Battery 4.06 V -> 3.89 V over the run; no trend of error with voltage visible.

### 4.3 Run 2: 1.75C, RC_SLOW (136 kHz), 2 cycles, ~14 h [measured]

| Block | Sleep length | Cycle 0 | Cycle 1 |
|---|---|---|---|
| AWAKE | none | -34 ppm | +12 ppm |
| SEC | 1 s x 1800 | +6 ppm | +95 ppm |
| PROD | 900 s x 4 | +2061 ppm | +3310 ppm |
| LONG | 1800 s x 2 | +5827 ppm | +4140 ppm |
| HOUR | 3600 s x 1 | +7971 ppm | +9588 ppm |
| 3HOUR | 10800 s x 1 | +8208 ppm | +7267 ppm |

### 4.4 Findings

1. **The loss happens only in light sleep.** Awake timekeeping is within measurement noise. [measured]
2. **No per-transition error.** 0.2 s, 1 s and 60 s sleeps show the same rate on RC_FAST; the `b*N`
   term is effectively zero for this platform. [measured]
3. **The error depends on how long each sleep lasts, and restarts at every sleep entry.** RC_FAST starts
   about -7500 ppm and eases with length (-6750 at 15 min, -5160 at 30 min). RC_SLOW starts near
   0 ppm and rises to about +8000 ppm within an hour, with a lower 3 h average than 1 h. [measured]
   Both oscillators therefore speed up relative to their awake calibration as a sleep continues; the
   cause (regulator settling, thermal) is [inferred], not observed.
4. **Repeatability:** RC_FAST short sleeps +-1 %, 15 min +-2 %, 30 min +-6 % between cycles. RC_SLOW
   15 min +-23 %. Long sleeps are not reliably correctable on either. [measured]
5. **This explains the reported loss.** The 1.75-B wakes every 1 s (PWR polling) and the 1.75C every
   15 min (battery log): both run at -6700 to -7500 ppm, i.e. about 10 min/day. [measured rate,
   inferred link to the reports; the remaining gap to "15 min/day" is unexplained] [open]
6. **Design lever:** short sleeps. RC_SLOW at 1 s is nearly correct uncorrected (+6 / +95 ppm, only two
   samples); RC_FAST at 1 s is a stable -7500 ppm that one constant can correct. [measured, small n]
7. On RTC boards the sleep clock's error is irrelevant to displayed time **if** the RTC is re-read on
   every wake before drawing. The RTC's own accuracy is not yet measured. [inferred / open]

### 4.5 Run 3: 1.75C, RC_FAST/256, short sleeps, 3 cycles, ~12 h [measured]

| Sleep length | Cycle 0 | Cycle 1 | Cycle 2 (ppm of sleep time) |
|---|---|---|---|
| 0.25 s x 7200 | -7469 | -7504 | -7464 |
| 0.5 s x 3600 | -7546 | -7502 | -7501 |
| 1 s x 1800 | -7572 | -7515 | -7643 |
| 2 s x 900 | -7573 | -7500 | -7570 |
| 5 s x 360 | -7534 | -7550 | -7564 |
| 10 s x 180 | -7546 | -7518 | -7524 |
| 30 s x 60 | -7514 | -7446 | -7481 |
| Awake 15 min | +125 | +113 | +31 (ppm overall; endpoint noise ~+-100 ms) |

Findings:
- Every sleep from 0.25 s to 60 s (runs 1 and 3, two days, n = 30 blocks) runs at **-7516 ppm,
  sd 48 ppm**; run 1 mean -7495, run 3 mean -7526. The sd matches the SNTP endpoint noise
  (+-100 ms over a 30 min block = +-55 ppm), so the oscillator's own spread is at or below that. [measured]
- No dependence on sleep length within 0.25-60 s; the drift seen in runs 1-2 starts between 60 s
  and 15 min. [measured]
- Implied correction for sleep windows: multiply measured sleep time by 1/(1 - 7516e-6) = 1.0075733.
  [measured mean; to be validated]
- Design consequence [decision pending owner]: on the 1.75C, use RC_FAST/256, cap every light
  sleep at 30 s (one extra wake per 30 s, negligible battery), and apply the constant above via the
  holdover record. RC_SLOW is not needed for this path.

### 4.6 Running next

Lab format 4 (v0.15.5): AWAKE 15 min, then 6 x 2 h blocks of 30 s sleeps with a 5 s awake spell every
10 min (watch-like), PMIC die temperature logged at each block end. Purpose: confirm the constant
over 2 h blocks (endpoint noise ~+-15 ppm) and look for temperature dependence (desk run and a
warm/pocket run).

### 4.7 Run 4: 1.75C, RC_FAST/256, validation, 12.5 h [measured]

6 blocks of 2 h, each 240 x 30 s sleeps with a 5 s awake spell every 20 sleeps (69 s awake per
block). PMIC die temperature 28.9-30.7 C throughout (first AWAKE reading invalid: ADC not yet enabled).

| Block | P30a | P30b | P30c | P30d | P30e | P30f |
|---|---|---|---|---|---|---|
| ppm of sleep time | -7400 | -7449 | -7449 | -7447 | -7450 | -7430 |

Findings:
- **Within a run the rate is extremely stable**: -7445 ppm, sd 8.5 ppm over P30b-f (first block
  -7400, possibly settling after the awake block). With a constant fitted on the same day the
  residual would be under 1 s/day. [measured]
- **Between runs the constant moves**: run 1 short sleeps -7495, run 3 -7526 (its 30 s blocks -7480),
  run 4 -7438 ppm. Span ~90 ppm across three days, i.e. a single fixed constant leaves up to
  about +-45 ppm (~+-4 s/day). [measured]
- The cause of the run-to-run shift is not known; temperature is the leading candidate but run 4
  covered only ~2 C. [open]
- Consequence: for <= 2 s/day on the 1.75C, either (a) a temperature term, if a wider-temperature run
  shows the shift tracks temperature, or (b) an occasional independent reference (e.g. the optional
  daily sync) that re-measures the current constant. (b) works whatever the cause. [inferred]

### 4.8 Earlier plan for run 3 (superseded)

Lab format 3 (v0.15.4): AWAKE 15 min, then 30 min each of 0.25, 0.5, 1, 2, 5, 10, 30 s sleeps, 3 cycles
(~12 h). Planned: 1.75C on RC_SLOW (variant B) and 1.75-B on RC_FAST (variant A, also measures RTC rate)
in parallel; swap the variants the next night to separate oscillator from chip-to-chip effects.
USB status now prints battery mV, % and charge state; the lab powers off when done (press PWR on USB to
read results, because USB cannot enumerate while the chip light-sleeps).

## 5. Current code (v0.15.0 clock layer)

- `main/clock_rtc.c` (PCF85063 driver, `pcf_*`): single-burst 7-byte calendar reads, full BCD/date
  validation, typed status (`PCF_OK/ABSENT/BUS/STOPPED/OSC_LOST/BAD_DATA/NO_TICK/VERIFY`), rollover
  detection with bracket width, write with STOP / load / release at S+0.492 s (datasheet 0.5078 s first
  increment) / restart on every path / read-back verification.
- `main/clock.c`: time = anchor (UTC at an esp_timer instant) + esp_timer elapsed; lock-free reads;
  states UNSET / ESTIMATED / READY; sources NONE / RETAINED / RTC / NETWORK; SNTP via overridden
  `sntp_sync_time()`; RTC read before each screen wake is drawn, refined on rollover afterwards and at
  least hourly; RTC written only from network time; sleep-error learning (online EMA) and correction;
  daily automatic Wi-Fi sync (weekly on RTC boards); faces show "Time not set" when UNSET.
- `main/clocklab.c`: measurement firmware (section 4); removed in 0.16.9, in git history (v0.15.1-0.16.8).

## 6. Gap analysis: v0.15.0 against the owner's spec

Does not conform (must change):

- Online adaptive learning of the sleep error (spec 18.9 forbids in v1).
- Single additive ppm correction; no exact inverse gain, no fixed-point remainder carry (18.1, 18.4).
- Correction ignores sleep-length dependence (now known to be the dominant effect).
- `M_before` taken in prepare, not immediately before `esp_light_sleep_start()` (18.4).
- No uncertainty tracking or `uncertainty_known` (invariant 10, 18.5).
- No versioned calibration record / lifecycle (18.7).
- Silent daily Wi-Fi sync on by default (18.5, 18.8).
- Retained-over-reset time published as usable estimate without verification (18.4).
- Mutex held across light sleep instead of a prepare/resume handshake (section 10).
- Mutex-based ownership with SNTP applied in the network task, not a service task with a request
  queue (invariant 2, section 10).
- Hourly 1.3 s RTC edge poll on housekeeping wakes (sections 8, 11).
- STOP-release alignment used before simple verified writes were validated (section 9).
- No pure model module, no host tests, no standalone clock firmware gate (milestones 1-4).

Conforms: SNTP weak-hook override; typed, validated RTC driver; faces keyed on epoch second plus
generation; "Time not set" instead of a build-time dial; RTC written only from network time.

## 7. Plan

### Phase 1 - Characterise (in progress)
- Complete lab format 3 on 1.75C and 1.75-B, both oscillators, swapped on a second night.
- Add PMIC die temperature to the lab record as a coarse proxy; run once on a desk and once warm
  (pocket) to expose temperature dependence.
- Output: choice of slow-clock source and sleep length for the 1.75C; correction constant with spread;
  PCF85063 rate on the 1.75-B.

### Phase 2 - Clock core off the watch
- `clock_model.c/.h`: pure C, no OS/I2C. Signed 64-bit microseconds; UTC intervals (low/high); anchor;
  session id; generation; `uncertainty_known`; fixed-point gains with remainder carry.
- `internal_holdover.c/.h` (1.75C): model fitted from lab data. Given finding 3, the model is
  **per-sleep-duration**, not a single rate: the watch will cap each sleep at the chosen short length
  (e.g. 1 s) and apply the qualified correction for that length. Exact inverse gain. `b` retained in the
  model but expected ~0.
- Calibration record: versioned, checksummed, config fingerprint (oscillator, sleep length, SDK,
  firmware), states UNCALIBRATED / COLLECTING / CANDIDATE / QUALIFIED / INVALIDATED; loaded over USB.
- Offline fit tool (Python): weighted least squares from lab CSV; refuses ill-conditioned data.
- Host tests in CI covering spec 15 and 18.10 cases using the real model code.

### Phase 2b - Calibration policy [decision, 2026-11-24]
- No always-running adaptive service yet. During normal operation the watch only **collects**
  low-cost observations (A, S, N, sleep regime, PMIC temperature, reference endpoints) on wakes and
  references that already happen: no extra wakeups, no flash writes per sleep.
- Candidate models are **fitted offline** from those observations and lab data.
- **Automatic promotion** on the watch is added only if held-out tests show it improves accuracy;
  until then the current qualified model stays active.
- Auto-calibration, if built, is **opt-in**.
- 1.75C: an optional, visible daily Wi-Fi reference is a candidate tradeoff. Its energy is not
  measured (0.14 mAh/sync assumed 100 mA for 5 s); measure association time, failures and current
  first, and prefer reusing an already-scheduled sync.
- RTC boards: RTC reads on wakes that already happen are useful observations of the sleep clock,
  but repeated reads of the same RTC cannot establish the RTC's absolute accuracy. Offset-register
  calibration needs independent references over long intervals. Sleep-clock calibration is not
  needed on these boards while the RTC restores time directly.
- Model scope: duration effects justify separate regimes (short sleeps <= 60 s; long sleeps), not
  a per-length model; no temperature term unless measurements require it.

### Phase 3 - Service and integration
- One clock service task with a bounded request queue; lock-free snapshot reads.
- Sleep prepare/resume handshake with token; no lock across sleep; `M_before`/`M_after` taken adjacent to
  `esp_light_sleep_start()`.
- RTC boards: coarse RTC read before the first time-bearing frame on every display wake; optional phase
  refine only on display wakes; no polling on housekeeping wakes.
- SNTP measurement delivered to the service (hook already done); results distinguish received /
  accepted / persisted.
- 1.75C: holdover from qualified record; DEGRADED with `uncertainty_known = false` until qualified;
  automatic sync only as an explicit, visible setting.
- Controller: 1.75C screen-off sleep split into the qualified short sleep length.
- Remove online learning, the mutex-across-sleep, and old paths in the same change.

### Phase 4 - Acceptance per board
- 24-72 h offline, no network correction during the interval, first displayed time after wake checked
  against a reference; resets, PMIC power-off, button wakes, rollovers.
- Target <= 2 s/day on RTC boards; 1.75C target set from measured residual and battery cost, reported to
  the owner for decision.

### Phase 5 - Resume battery work
- Time acceptance tests become required regression gates.

## 8. Open questions and decisions needed

1. Which firmware versions and intervals produced the "15 min/day on all boards" observation? [open]
2. The <= 2 s/day target for the 1.75C: confirm, or set from Phase 1 results. 2 s/day is about 23 ppm;
   short-sleep spread measured so far is +-70 ppm (RC_FAST) and unknown for RC_SLOW (2 samples). [open]
3. Battery cost of 1 s sleep slicing on the 1.75C: estimated around 1 % (a few ms awake per second);
   to be measured. [inferred]
4. Temperature sensitivity: not yet measured. [open]
5. Whether an opt-in daily Wi-Fi sync is acceptable for the 1.75C as a visible setting. [open]

## 9. Raw data

Format: `format,variant,cycle,block,name,n_ok,n_rej,req_ms,S_us,ref0_utc,ref0_mono,ref1_utc,ref1_mono,rtc0_s,rtc0_mono,rtc1_s,rtc1_mono,mv0,mv1`
(variant 1 = RC_FAST/256, 2 = RC_SLOW; times in microseconds; error = (ref1_mono-ref0_mono) - (ref1_utc-ref0_utc)).

Run 1 (1.75C, RC_FAST/256):
```
1,1,0,0,AWAKE,0,0,0,0,1795297905850034,15935979,1795299720990017,1831000139,0,0,0,0,4055,4015
1,1,0,1,LONG,2,0,1800000,3599991673,1795299727208045,1837218883,1795303353954739,5446453466,0,0,0,0,4009,4023
1,1,0,2,MIN,60,0,60000,3600006302,1795303360983808,5453479282,1795306994848404,9060183047,0,0,0,0,4008,4018
1,1,0,3,SEC,1800,0,1000,1800172867,1795307000865606,9066192583,1795308827567217,10879266377,0,0,0,0,4004,4016
1,1,0,4,FIFTH,3000,0,200,600296469,1795308839428605,10891128668,1795309455995948,11503179422,0,0,0,0,4001,4014
1,1,0,5,PROD,4,0,900000,3600000445,1795309544905512,11592089375,1795313260713748,15283978246,0,0,0,0,3995,4006
1,1,1,0,AWAKE,0,0,0,0,1795313274257535,15297613210,1795315136362682,17159610048,0,0,0,0,3970,3964
1,1,1,1,LONG,2,0,1800000,3600000219,1795315160054068,17183374365,1795318794756358,20798262445,0,0,0,0,3947,3973
1,1,1,2,MIN,60,0,60000,3600006014,1795318801991000,20805520852,1795322439987716,24416563113,0,0,0,0,3939,3968
1,1,1,3,SEC,1800,0,1000,1800171479,1795322449834535,24426393605,1795324274480483,26237554330,0,0,0,0,3953,3965
1,1,1,4,FIFTH,3000,0,200,600290695,1795324282221218,26245237035,1795324898551146,26857107511,0,0,0,0,3950,3964
1,1,1,5,PROD,4,0,900000,3600000423,1795324909210291,26867859804,1795328548405752,30482910272,0,0,0,0,3948,3958
1,1,2,0,AWAKE,0,0,0,0,1795331075493999,33007439353,1795332884299718,34816711321,0,0,0,0,3908,3899
1,1,2,1,LONG,2,0,1800000,3600000159,1795332894125110,34826747041,1795336536185192,38450396080,0,0,0,0,3893,3915
1,1,2,2,MIN,60,0,60000,3600006198,1795336559419574,38473639371,1795340194767485,42082268871,0,0,0,0,3897,3912
1,1,2,3,SEC,1800,0,1000,1800170361,1795340203585511,42090683546,1795342022794607,43896376264,0,0,0,0,3878,3909
1,1,2,4,FIFTH,3000,0,200,600291279,1795342031651627,43905233260,1795342645500285,44514591929,0,0,0,0,3894,3907
1,1,2,5,PROD,4,0,900000,3600000439,1795342654719406,44523813843,1795346284510097,48128715446,0,0,0,0,3893,3903
```

Run 2 (1.75C, RC_SLOW):
```
2,2,0,0,AWAKE,0,0,0,0,1795374053585887,2428873386,1795375864172283,4239398586,0,0,0,0,4143,4066
2,2,0,1,SEC,1800,0,1000,1800175382,1795375872513161,4247858552,1795377680445500,6055800895,0,0,0,0,4061,4072
2,2,0,2,PROD,4,0,900000,3600000451,1795377686275511,6061694315,1795381284798365,9667634992,0,0,0,0,4059,4066
2,2,0,3,LONG,2,0,1800000,3600000234,1795381290753895,9673650064,1795384875104851,13278887033,0,0,0,0,4054,4061
2,2,0,4,HOUR,1,0,3600000,3600000183,1795384881042779,13284826596,1795388459873189,16892183422,0,0,0,0,4049,4058
2,2,0,5,3HOUR,1,0,10800000,10800000123,1795388468849231,16901092908,1795399188607362,27708842817,0,0,0,0,4046,4049
2,2,1,0,AWAKE,0,0,0,0,1795399194780990,27714967608,1795401025618472,29545827496,0,0,0,0,4032,4022
2,2,1,1,SEC,1800,0,1000,1800183933,1795401034865406,29555065114,1795402866470179,31386840821,0,0,0,0,4019,4036
2,2,1,2,PROD,4,0,900000,3600000454,1795402872262626,31392577028,1795406468759557,35000977408,0,0,0,0,4021,4033
2,2,1,3,LONG,2,0,1800000,3600000233,1795406476409430,35008657494,1795410068861013,38615983007,0,0,0,0,4004,4030
2,2,1,4,HOUR,1,0,3600000,3600000179,1795410074431632,38621614739,1795413649437929,42230899328,0,0,0,0,4018,4026
2,2,1,5,3HOUR,1,0,10800000,10800000127,1795413658134034,42239650004,1795424388254103,53047749230,0,0,0,0,4015,4013
```

## Lab runs 5 and 6 (2026-11-26 .. 11-29, 1.75C, RC_FAST/256)

**Run 5 (lab 0.15.10, format 5, cold pack):** six 2 h blocks of 30 s sleeps, PMIC die 3..27 C.
Sleep-time error -7570, -7566, -7557, -7512, -7477, -7516 ppm. The first five fit about +5 ppm/C
(residual within 8 ppm); the last breaks the line (fit on all six: +3.8 ppm/C, residual sd 19).

**Run 6 (lab 0.15.10, format 5, indoors, 52 h):** 26 identical 2 h blocks with the ESP32
temperature-sensor driver installed and read at every awake spell.
- Mean -7020.4 ppm, sd 20.4 (1.8 s/day), range -7065..-6965.
- No correlation with either sensor over the small range seen (ESP32 18..20 C, PMIC 27..28.5 C).
- Correcting each block with the mean of the previous 24 h leaves sd 11.5 ppm, max 31 ppm.
- The ESP32 sensor reads in 1 C steps.

**Finding [measured, cause unconfirmed]:** -7020 ppm is about 480 ppm away from every earlier run
(-7445..-7570), none of which installed the temperature-sensor driver. On the ESP32-S3,
`temperature_sensor_install` calls `temperature_sensor_power_acquire()`, and each read enables the
RC_FAST digital clock. Lab format 6 (0.15.11) rotates none / installed / read / RTC_PERIPH-on in 1 h
blocks to test this. The watch firmware does not use the sensor, so its constant is the
"none" figure.

## v0.16.0 clock layer (2026-11-30)

Decision [owner, 2026-11-29]: stop characterisation; build the clock on the measured facts and
validate on the watch firmware itself. Rationale: run 6 showed the sleep-clock error depends on
the firmware configuration (~480 ppm with the temperature-sensor driver), so a lab constant can only
be a starting point and every record must be tied to the configuration that produced it.

What changed against section 6 (gap analysis):

| Gap | v0.16.0 |
|---|---|
| Online adaptive learning | Removed. Record changes only by held-out promotion, "Auto-calibrate" setting, on by default from 0.16.1 [owner, 2026-11-30]. |
| Single additive ppm, no exact inverse / carry | `cm_sleep_correction_us`: T - B = -B e / (1 + e), remainder carried; host-tested. |
| Sleep-length dependence | 1.75C sleeps capped at 30 s (measured constant regime, runs 1/3/4). |
| `M_before` in prepare | `clock_light_sleep()` stamps esp_timer adjacent to `esp_light_sleep_start()`. |
| No uncertainty | Anchor carries uncertainty + `known`; shown on Settings > Time (main-menu "Time" line turns red when unknown or > 60 s). The faces showed "approx." in 0.16.0; removed in 0.16.1 [owner, 2026-11-30]. |
| No versioned record | `cm_cal_t`: version, configuration fingerprint (board, slow clock, cap, IDF, firmware minor), state, sealed. |
| Silent daily sync | Visible setting, on by default from 0.16.1 [owner, 2026-11-30]: daily (1.75C) / weekly (RTC boards), saved network only, screen off only. Each sync is a recorded reference, so it measures drift instead of hiding it. Boot sync kept. |
| Retained time unverified | Sealed RTC-memory record, gap <= 10 min, uncertainty grown by 1 % of the gap + 1 s. |
| Mutex across sleep | Handshake: sleep refused only while the service is in an RTC transaction; no lock held in sleep. |
| SNTP applied in the network task | Measurement posted to the service; the network task waits for applied/persisted. |
| Hourly 1.3 s RTC poll | Removed; RTC read only on display wakes (coarse before the first frame, edge refine after). |
| No pure model / host tests | `main/clock_model.c`, `tests/host` (41 checks), CI job gating the Pages deploy. |

Calibration lifecycle (1.75C): default record -7480 ppm, sd 60 ppm, CANDIDATE. Every network or
manual reference closes an interval; intervals with >= 2 h asleep are checked against the record
(bound = 2 sd x sleep + 20 ppm x awake + both reference uncertainties). Two consecutive passes
qualify it; a fail returns it to CANDIDATE. With Auto-calibrate on, a fail triggers a fit of up to 8
past intervals; it replaces the record only if it predicts the newest interval (not in the fit)
better. History of the last 32 references (NVS) is printed as CLOCKHIST lines with the USB log.

Still open: offline record loading over USB (not built; auto-calibration covers it), measured
battery cost of the 30 s cap (estimated < 0.1 mAh/day), on-watch acceptance per board (Phase 4).

## 0.16.8: RTC boards between screen wakes

0.16.7 logs (1.75B) showed the time bridge between screen wakes running on the 1.75C's sleep-clock
default (-7480 ppm) while the 1.75's sleep clock is about -5300 ppm: about +8 s an hour until the next
wake re-read the RTC. The face was always right (every wake re-anchors before the first frame), but
an automatic sync with the screen off compared the network against the bridge and logged its drift
as clock error ("+15.9 s after 2.0 h"). 0.16.8: per-board defaults (board.h BOARD_SLEEP_CAL_PPB:
1.75C -7480, 1.75 -5300, 2.06 -6700 ppm), a stored default is replaced by today's default, and the
automatic sync re-anchors on the RTC before it starts.

## 0.18: RTC trim on the 1.75 / 1.75-B / 2.06 (2026-12-21)

Measured from the sync histories (network checks, time the RTC kept since its last network write):

| Board | Intervals | Rate | Spread | Over the 7-day sync interval |
|---|---|---|---|---|
| 2.06 | 10 (6-69 h) | -23.1 ppm | 1.8 ppm | -14 s |
| 1.75-B | 6 (8-145 h) | -35.8 ppm | 1.1 ppm | -22 s |

The firmware assumed a 25 ppm bound: every 1.75-B check and 2 of 11 2.06 checks were outside the
uncertainty the watch stated. [measured]

0.18:
- The PCF85063 offset register (02h) is set in MODE 1: 4.069 ppm per LSB, correction every 4 minutes,
  two's complement -64..+63, a positive code slows the clock (NXP PCF85063A data sheet, offset register
  and calibration example). [verified]
- The code is fitted from the history (`cm_rtc_fit`: span-weighted mean of the newest 10 checks of
  6 h or more, outliers over 15 ppm from the median dropped, needs 2 checks and 24 h) and changed only
  right after a network write, so each interval has one code; each check records the code read from the
  chip. Expected codes: 2.06 -6, 1.75-B -9 (residual about +1.5 ppm). [inferred]
- Rate bound: 50 ppm until measured; then the residual rate plus 2 sd, at least 5 ppm.
- The register returns to 0 when the chip loses power: it is re-applied at start-up and after every
  RTC write. Settings > Time > reset calibration sets it to 0.
- The 0.17 history is converted at first start; old checks count with code 0.
- Log: `RTCTRIM` line; `CLOCKHIST` gains `rtc_span_s,rtc_code`; System page: "RTC drift ... trim ...",
  and "Last check" is the RTC's error over its span.

## 0.19: network time measured; a watch learns its own rate (2026-12-27)

**Finding [measured]:** syncs seconds apart disagreed by up to 0.65 s (CLOCKHIST pairs, all three boards:
2.06 +638 ms after 39 s, 1.75-B -484 ms after 14 s, 1.75C +665 ms after 42 s). Cause [verified in the
source]: lwIP's SNTP client is built with `SNTP_COMP_ROUNDTRIP=0` in ESP-IDF 5.5.5 and takes the server's
transmit time as "now" when the reply arrives. The clock was set late by the return trip, which on Wi-Fi in
modem sleep includes the time the reply waits at the access point. The code claimed +-100 ms for it.

| | 0.18 | 0.19 |
|---|---|---|
| Network time | one SNTP reply, as is | `main/ntp.c`: four servers, all four timestamps, shortest round trip, confirmed by a second server; Wi-Fi power save off |
| Error of a sync [simulated, delays as in the logs] | mean -118 ms, worst -611 ms | mean 0, rms 4 ms, worst 10 ms |
| Uncertainty of a reference | 100 ms, fixed | half the round trip + the server's own + 1 ms |
| Sync interval, RTC boards | 7 days | 1 day; 6.5 h until the trim is measured (two checks) |
| Sync interval, 1.75C | 1 day | 1 day; 1, 2, 4... h until the record is qualified |
| 1.75C record replaced | after a failed check, fit of up to 8 intervals, at least 3 | at any check where the fit of the last 4 predicts the newest interval better, from the second interval on |
| Interval that can judge | 2 h asleep | 30 min asleep, if its references place the rate within 40 ppm |
| Seconds hand | up to 250 ms late | redrawn on the second |

Why the 1.75C learns now: the default (-7480 ppm) is one watch's value, and three other measurements in this
file differ from it by hundreds of ppm. Simulated units, worst error over two to four weeks of wear with
Wi-Fi at night [simulated]:

| This unit against the default | 0.18 rule | 0.19 |
|---|---|---|
| +15 ppm | 5.7 s | 2.4 s |
| +600 ppm | 51.7 s | 1.7-3.1 s |
| -900 ppm | 77.5 s | 4.0 s |

A watch that leaves its Wi-Fi right after the first sync has nothing to learn from until it is back: half a
day at -600 ppm is 25 s, at -1500 ppm 64 s, then seconds. The boards with a clock chip stayed within 2.4 s
in the same runs (62 days, crystals at -23 and -36 ppm).

Also fixed:
- The daily sync ran only with the screen off. The screen stays on while charging, so a watch that charged
  every night next to its Wi-Fi never synced then. It now also runs on the charger once the screen has dimmed.
- Setting by hand moved the open interval along with the minute buttons, so without Wi-Fi an error of more
  than half a minute between two settings was never learned (+600 ppm unit: about 110 s wrong every two days,
  for ever; now 5 s after the second setting).
- An interval more than 5000 ppm off the record is a time zone change or a mistake, not drift, and does not
  count.
- RTC boards: a time set by hand was lost if the screen went off within 3 s (the RTC still held the old
  time). The uncertainty of the time last written is kept and shown.
- RTC rate bound before a trim: 80 ppm (was 50; the two units measured are at -23 and -36).
- Intervals between references from before 0.19 count with 0.7 s of uncertainty; RTC checks between them
  only from 24 h on.
- The calibration's fingerprint no longer contains the firmware version (`SLEEP_PATH` in `clock.c`).

Policy numbers (window 4, sd at least 25 ppm, one-interval sd 60 ppm) come from a Monte Carlo run with
the day-to-day wander of runs 1-6 (sd 20 ppm).

## 0.19.3: what the trim did on two watches, and a check that it works (2026-12-27)

First checks with the 0.18 trim, each after about six days without a sync [measured, 0.18.0 logs]:

| Board | Trim | Span | Error | At the rate before the trim |
|---|---|---|---|---|
| 1.75-B | -9 | 150.7 h | +0.39 s | -19 s |
| 2.06 | -6 | 146.4 h | -29.05 s | -12 s |

The 1.75-B settles that the offset register works as the data sheet says: 19 s would have been lost, 0.4 s were
gained. The 2.06 lost about 30 s that neither its known rate nor the trim explains. It is the first interval
with a new battery. Two explanations are left, **neither proven**:

- Time lost at one moment. Against the sleep timer the RTC ran at its old rate for the first 42 h (+5 ppm; +24
  expected from the trim, -33 if it had run slow all along; the method scatters by about 25 ppm). After that
  come 89 h untouched, a flat battery, 15 h switched off and two presses of PWR on the empty cell. The RTC did
  not report a stopped oscillator and the firmware did not write to it.
- A crystal that has run about 57 ppm slower since the battery was changed.

The next checks tell them apart (after 6.5 h: about 0 s, or -1.3 s), and the watch copes with both. The trim
stays.

What 0.19.3 does about it:

- **The trim has to prove itself** (`cm_rtc_follows`). Each check is compared with the few before it at a clearly
  different code (4 steps or more): the rate must have moved at least half as far as the register says. If
  three quarters of the comparisons over two checks or more say no, the trim goes back to 0 and only checks
  without trim count. Those also show whether it was the crystal that changed: then the trim comes back with
  the new rate. If not, it is tried again when the old checks have left the history (32 entries).
- **A check that does not fit is repeated after 6.5 h**, not after a day; so are the first two after a change of
  the trim by more than one step. Until a check fits again, the watch claims no better than what the last one
  showed.
- The accuracy it states allows 5 ppm for the temperature on top of the rate left over (it was 5 ppm in all).
- A power-off waits for an access to the RTC to end. While the chip is set its counters are stopped, and it
  stays on when the watch is off: in 0.19.2 a power-off at 33 of 201 moments in the 4 s around a sync left it
  stopped, now at none [simulated].
- Log: `RTCTRIM` has `follows` and `newest_ok`, `EVLOG` has `rtctrim off`, and a sync on these boards prints
  "after 24.2 h on the RTC with trim -6".

The learning loop over 1000 crystals from -60 to +20 ppm, 120 checks each [simulated, `test_rtc_loop`]:

| RTC | Error a day | Without a trim |
|---|---|---|
| works as documented | 0.17 s | 2.10 s |
| loses up to 30 s in one check of 30 | 0.17 s | 2.13 s |
| crystal changes by 15-75 ppm once | 0.25 s | 3.44 s |
| ignores the trim | 2.08 s | 2.08 s |
| works the wrong way round | 2.19 s | 2.12 s |

Without the check the last kind runs away: 17 s a day after two weeks in the full simulation of 0.19.2.

## 0.19.6: another rate since the battery was changed (2026-12-28)

The next checks of the 2.06 settle the open question of 0.19.3: no time was lost at one moment, the chip runs slower,
and steadily so [measured, 0.19.5 log]:

| Checks | Trim | Span | Error | Rate seen | Rate without the trim, if the chip follows it |
|---|---|---|---|---|---|
| 10, until Dec 14 | 0 | 6-69 h | | -23 ppm | -23 ppm |
| Dec 21 to 27 | -6 | 146.4 h | -29.05 s | -55.1 ppm | -79.5 ppm |
| Dec 27 | -6 | 1.1 h | -0.21 s | -53.2 ppm | -77.6 ppm |
| Dec 27 to 28 | -6 | 6.5 h | -1.29 s | -55.0 ppm | -79.4 ppm |

The battery was changed on Dec 14 and Dec 21. 4.75 s a day instead of the 0.1 s that the trim should leave.

**0.19.5 drew the wrong conclusion.** It compared these checks with those before the battery change, where the trim
was 0: -23 ppm had become -55, though the trim should have made it +1. "The chip does not follow its trim": trim
off at 03:55.

**What changed the rate: a register.** 0.19.6 found CAP_SEL in Control_1 (00h) set at its first start on this watch
(`RTCREG ... last=cap_sel ... found=01...`) [measured, 0.19.6 log]. The bit switches the chip's load capacitors from
7 pF to 12.5 pF:

- That slows a 32 kHz crystal by some 40 to 100 ppm [inferred from typical crystal data]; the step here is 56 ppm.
  Waveshare's own driver selects 12.5 pF and sets an offset of -13 steps to go with it, +56 ppm [verified,
  waveshare/pcf85063a 2.1.0].
- The last two checks before the register was put right, both without trim, show the same rate: -77.7 ppm over 4.2 h
  and -77.5 ppm over 0.9 h. So the chip does follow its trim (-6 made it +23 ppm faster; the register says +24).

How the bit got set is not known. According to the data sheet some chips, with a low probability, come up with
corrupted registers when their supply comes back before it has fallen to zero; they then need a software reset
[verified, NXP PCF85063A, "Software reset"; the Linux driver sends it since 2025]. The supply falls slowly, because
the chip hardly draws current [inferred], so a quick battery change is such a case. Our driver never sent that reset,
and wrote Control_1 back as it had found it. That also holds for a new board, where the factory firmware may have left
the chip at 12.5 pF.

What 0.19.6 does about it:

- **At every start the chip's registers are read** (`pcf_init`). If it has lost its time: software reset. If it has
  kept its time but has another CAP_SEL or interrupts switched on: its settings are written again. Every write of
  the time also writes Control_1 as it should be.
- **After other load capacitors everything is measured again**: trim 0, and the checks from before count only where
  a new one agrees with them. One new check at the old rate is enough (6.5 h), otherwise two.
- **Checks are compared within one power session of the chip.** A session ends when the chip has lost its power or
  its load capacitors were put right (`rtc_run` in `CLOCKHIST`).
- **The newest check says which rate holds now** (`cm_rtc_fit`), as soon as the one before it or most of the others
  agree with it. Until 0.19.5 it was the median of the last ten: after a change of the rate the old checks
  outvoted the new ones for days.
- Checks count from 3 h on (it was 6 h), if both ends of a short one are good enough for 10 ppm.
- Log: `RTCREG` with the registers now, and as they were found at the last start with anything to put right.

The 0.19.5 log replayed in the full simulation, before the cause was known, 0.19.6 put on the watch where the log
ends [simulated]:

| If the cause is | Then | Error a day afterwards |
|---|---|---|
| CAP_SEL (it was) | put right at the first start, trim -6 after one or two checks | 0.1 s |
| the crystal | trim -20 at the first check | 0.2 s |
| a chip that ignores its trim | trim stays 0 | 4.7 s |
| a chip whose trim works backwards | trim 0 after two checks | 2.7 s |

In the last two cases the watch would have to correct the rate itself. That is not built: no chip here does either.

The learning loop as in 0.19.3 [simulated, `test_rtc_loop`]: a crystal that changes once now costs 0.21 s a day
(it was 0.25), also when the chip lost its power at that moment; the other cases are unchanged. Battery changes that
leave random registers behind: after each of six the watch was back at the right trim at once.

## 0.20: time zones (2026-12-28)

Until 0.19 the watch showed US Pacific time, through newlib's `TZ`. Now `main/tz.c` holds 58 cities in seven regions and
27 fixed offsets, with the rules of the IANA time zone database 2026f, and works out the offset itself
(`tz_offset_min`): the same code runs in the test, and no global setting has to change while a face is being drawn.

- `tests/host/test_tz.c` compares every city with the database for every half hour until the end of 2037 and on both sides
  of every change (`tz_expect.h`, written by `tools/tz_expect.py`) [verified].
- It also compares with the database of the machine that runs it. A difference shows as a warning in CI, not as a
  failure. When it does: change `main/tz.c`, `pip install -U tzdata`, `tools/tz_expect.py > tests/host/tz_expect.h`.
- The choice is kept by IANA name (NVS `watch`/`tz`), so the list can change. The time itself stays UTC; a new zone only
  changes what is shown.
- Left out, with rules of their own: Cuba, Greenland, Gaza and the West Bank, Easter Island, Lord Howe, Norfolk, the
  Chathams, Adak, Miquelon.

Also in 0.20: when the history of 32 references is full, the oldest one shorter than 3 h makes room, not simply the
oldest. On the 2.06 restarts had pushed out every check from before the battery change that could still be used.

0.20.1: a watch that is not set starts setting by hand from the day its firmware was built. With steps of a day that
would have taken hundreds of presses on a version a year old, so there are months now. Changing the day or the month
leaves the hands where they are, also across a clock change.

## 0.20.2: the 1.75C asks for the time every 6 hours (2026-12-31)

The 1.75C's own checks since Dec 7, each an interval of 1 to 24 h between two network times [measured]. e is the sleep
clock's error, "off" what was left of it after the correction in use:

| Interval | e | Off | A day |
|---|---|---|---|
| Dec 21 to 24, 3 x 24 h, hardly touched | -7485, -7454, -7467 ppm | -5, +27, +13 ppm | -0.4, +2.3, +1.1 s |
| Dec 28 9:18 to 13:28, 4 h, in use | -7455, -7442, -7444 ppm | +25, +28, +26 ppm | +2.1, +2.4, +2.2 s |
| Dec 28 13:28 to Dec 29 10:31, lying | -7513 ppm | -43 ppm | -3.7 s |
| Dec 29 to 31, 2 x 24 h, lying | -7500, -7507 ppm | -31, -38 ppm | -2.6, -3.3 s |

All within what the watch claimed, and within 5 s a day, but the rate moves by 70 ppm (6 s a day) between one state and
the other. None of the ways to learn it does better than 2-2.5 s a day on this series (the last value, the mean of all,
the last four): it is the oscillator. Temperature is the likely cause [inferred]: the cold-pack run above gave +4 to
+5 ppm a degree, which makes the difference 14 degrees, a pocket against a cool room. Not proven: the watch did not
record a temperature, and run 6 saw none of it within its 1.5 degrees.

What changed:

- Sync every 6 h instead of daily on the 1.75C (`AUTO_SYNC_NO_RTC_US`), so the same rate error has a quarter of the time.
  One takes about 5 s of Wi-Fi, 0.2 mAh: under 1 % of the battery for the three more a day. Away from the saved network
  nothing changes but two or three failed attempts.
- The record claims at least 35 ppm (1 sd; it was 25): the 14 intervals were 27 ppm off on average, 43 at most.
- The history keeps the mean temperature of the power chip for every interval (`temp_c` in `CLOCKHIST`, one reading
  every 15 min while asleep, with the battery record). If the rate follows it, a later version can correct for it.

The learning loop on its own (the real `clock_model.c`), 60 watches over 45 days each, +4.5 ppm a degree, 18 C lying and
30 C in the pocket by day; the error found at the syncs, typical (rms) and worst [simulated]:

| The watch is | 0.20.1, always in range | 0.20.2, always in range | 0.20.1, out 8 to 18 h | 0.20.2, out 8 to 18 h |
|---|---|---|---|---|
| lying | 0.5 s, 1.7 s | 0.1 s, 0.5 s | 0.5 s, 1.7 s | 0.2 s, 1.2 s |
| carried one day in three | 1.5 s, 3.4 s | 0.5 s, 1.6 s | 1.5 s, 3.6 s | 0.8 s, 2.9 s |
| carried every day | 0.5 s, 1.7 s | 0.5 s, 1.0 s | 0.5 s, 1.8 s | 0.7 s, 1.9 s |
| two weeks lying, two carried | 1.2 s, 3.9 s | 0.4 s, 1.5 s | 1.2 s, 4.1 s | 0.6 s, 2.9 s |
| 20 ppm from day to day, whatever the cause | 1.7 s, 6.6 s | 0.3 s, 1.6 s | 1.7 s, 6.1 s | 0.5 s, 3.1 s |

No check fell outside what the watch claimed. Averaging over 8 or 12 intervals instead of 4 changes nothing worth having.
