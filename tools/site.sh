#!/bin/bash
# CI, job "pages": tools/site.sh <firmware dir> <output dir> assembles the install page.
# Firmware dir: firmware-<board>.bin (this build) and firmware-stable-<board>.bin (tools/stable.sh).
set -euo pipefail
FW=$1; OUT=$2
VER=$(sed -n 's/.*WATCH_VERSION *"\(.*\)".*/\1/p' main/version.h)
SHA=${GITHUB_SHA:-local00}; SHA=${SHA:0:7}
mkdir -p "$OUT"
cp site/index.html "$OUT/"

# The manifest version carries the build id, so it never equals the version the watch reports and the
# installer always offers to install (same-version reinstall included). The firmware URLs carry it
# too, so a cached older binary is never flashed.
#
# Each merged image is installed as two parts that skip 0x9000-0x10000 (nvs, phy_init): bootloader +
# partition table (0x0-0x9000) and the app (from 0x10000). Written whole from 0x0, the 0xFF fill
# between them erased Wi-Fi, settings, the clock calibration and the sync history on every install.
# The installer's "erase device" choice still wipes all.
part() {                                              # part <merged image> <published name> <label>
  local size; size=$(stat -c%s "$1")
  [ "$size" -gt 65536 ] || { echo "$1: $size bytes, too small"; exit 1; }
  head -c 36864 "$1" > "$OUT/$2-boot.bin"
  tail -c +65537 "$1" > "$OUT/$2-app.bin"
  cp "$1" "$OUT/$2.bin"                               # whole image, for esptool or a full reflash
  sed -e "s/__VERSION__/$3/g" -e "s/__BOOT__/$2-boot.bin?v=$SHA/g" -e "s/__APP__/$2-app.bin?v=$SHA/g" \
      site/manifest.json > "$OUT/manifest-${2#firmware-}.json"
}

for B in 175c 175 206; do
  part "$FW/firmware-$B.bin" "firmware-$B" "$VER (build $SHA)"
done

# The page shows a stable button for every board that has a manifest-stable-<board>.json.
read -r _ SVER _ SBOARDS < site/stable.txt
for B in $SBOARDS; do
  part "$FW/firmware-stable-$B.bin" "firmware-stable-$B" "$SVER (stable, build $SHA)"
done
if [ -f "$OUT/manifest-stable-175c.json" ]; then       # addresses the page used before 0.19
  cp "$OUT/manifest-stable-175c.json" "$OUT/manifest-stable.json"
  cp "$OUT/manifest-stable-175c.json" "$OUT/manifest.json"
fi
sed -i -e "s/__VERSION__/$VER/g" -e "s/__STABLE__/$SVER/g" "$OUT/index.html"
ls -l "$OUT"
