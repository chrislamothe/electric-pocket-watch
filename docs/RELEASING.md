# Making a version stable

A stable version is a build that was worn, not one that was rebuilt afterwards. The page serves the very
files that were tested.

## Before

0. No warning in the `host-tests` job of the build: it compares the built-in time zones (`main/tz.c`) with the current
   database, and clock changes do get abolished (four regions did in 2026).
1. Install the test build on one watch of each board. Note the build id that the page shows
   ("0.20.2 (build abc1234)"): the build run of that commit is the one to release.
2. On each watch: a Wi-Fi network saved that is in range every night, auto sync and auto-calibrate on.
3. Wear them for a week without installing anything else.
4. Send each watch's log (Settings > System > Send log over USB, "Download Logs" or "Copy all" on the page). It
   passes when:
   - no `CRASH` line for this version, no boot in `EVLOG` that nobody asked for;
   - at least three `CLOCKHIST` lines with a clock check, each error within what the watch claimed, and
     from the second day under 2 s at every check on the 1.75C (every 6 hours; under 5 s a day away from its
     network), 1 s a day on the boards with a clock chip;
   - on the boards with a clock chip `follows=1,newest_ok=1` in the `RTCTRIM` line, and in the `RTCREG` lines no
     `odd_starts` beyond the battery changes there have been (`now=0000...`: the chip has the settings it should);
   - `rejected`, `panel_on_fail` and `touch_sleep_fail` near 0 in the `SYSTEM,sleep` line;
   - plugged into a computer three times with the screen off, it was found every time: `USBLOG` lines with
     `pc,computer`. `look,computer` means that the computer did not wake it, `none` that it never answered.
5. On each watch, once: hold PWR for about 7 seconds. The power must cut; PWR starts it again.

## The release

Change the one line in `site/stable.txt` and push:

```
v0.20.2 0.20.2 RUN_ID 175c 175 206
```

that is: release tag, version, the build run that was tested, the boards that passed. The `stable` job
(`tools/stable.sh`) makes the GitHub release from that run's files, checks the version inside them, and the
page then offers them under "Stable". Artifacts of a run expire after 90 days, a release does not.

In the same commit: remove the sentence about the previous stable version at the end of
`site/index.html`. Afterwards: set the repository description on GitHub if the list of boards changed.

## Going back

Put the previous line back in `site/stable.txt`. Its release still exists, so nothing is built.
The settings survive in both directions from 0.8.7 on.

## Reading a crash

`gh workflow run decode.yml -f from=RUN_ID_OR_TAG -f board=175 -f addrs="0x42... 0x42..."`
