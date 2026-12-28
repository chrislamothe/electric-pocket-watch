#!/bin/bash
# CI, job "stable": puts the firmware named in site/stable.txt into stable-out/firmware-stable-<board>.bin.
# "<tag> <version> <run id> <board>...": that build run's own files, from the GitHub release <tag>. The release
#   is made here if there is none yet, so making a version stable is one commit to stable.txt.
# "<ref> <version> rebuild <board>": built again from that ref (0.8.7, older than the releases).
set -euo pipefail
read -r REF VER RUN BOARDS < site/stable.txt
echo "stable: $REF, version $VER, from: $RUN, boards: $BOARDS"
OUT=$PWD/stable-out
mkdir -p "$OUT"

if [ "$RUN" = rebuild ]; then
  git worktree add stable-src "origin/$REF" 2>/dev/null || git worktree add stable-src "$REF"
  # Same path inside the container: a worktree refers to its repository by absolute path.
  docker run --rm -v "$PWD:$PWD" -w "$PWD/stable-src" espressif/idf:v5.5.5 bash -c '
    set -e
    git config --global --add safe.directory "*"
    . "$IDF_PATH/export.sh" > /dev/null
    if [ -f sdkconfig.stage2 ]; then              # layout before v0.10.0
      OPT=(-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.stage2")
    else
      OPT=(-D "BOARD=$0")
    fi
    idf.py -B b -D SDKCONFIG=b/sdkconfig "${OPT[@]}" set-target esp32s3
    idf.py -B b -D SDKCONFIG=b/sdkconfig "${OPT[@]}" build
    idf.py -B b -D SDKCONFIG=b/sdkconfig merge-bin -o merged-stable.bin
    cp "$(find . -name merged-stable.bin | head -1)" "$1"
    chmod a+r "$1"
  ' "$BOARDS" "$OUT/firmware-stable-$BOARDS.bin"
else
  if ! gh release view "$REF" > /dev/null 2>&1; then
    SHA=$(gh api "repos/$GH_REPO/actions/runs/$RUN" -q .head_sha)
    echo "no release $REF yet: making it from run $RUN (commit $SHA)"
    gh run download "$RUN" -n firmware-all -D fw
    gh run download "$RUN" -p 'elf-*' -D elf
    mkdir -p rel
    for B in $BOARDS; do
      grep -qaF "$VER" "fw/firmware-$B.bin" || { echo "firmware-$B.bin of run $RUN is not version $VER"; exit 1; }
      cp "fw/firmware-$B.bin" "fw/dependencies.$B.lock" rel/
      cp "elf/elf-$B/electric_pocket_watch.elf" "rel/electric_pocket_watch-$B.elf"
    done
    (cd rel && sha256sum -- * > ../SHA256SUMS && mv ../SHA256SUMS .)
    gh release create "$REF" rel/* --target "$SHA" --title "Electric Pocket Watch $VER" --notes \
"Install from https://chrislamothe.github.io/electric-pocket-watch/ (Chrome or Edge on a computer).

These are the files that were tested on the watches, from [build run $RUN](https://github.com/$GH_REPO/actions/runs/$RUN):
- \`firmware-<board>.bin\`: whole image for esptool at 0x0. This way of installing also erases the settings.
- \`electric_pocket_watch-<board>.elf\`: turns a crash backtrace into source lines.
- \`dependencies.<board>.lock\`: the component versions used."
  fi
  gh release download "$REF" -D got
  (cd got && sha256sum -c SHA256SUMS)
  for B in $BOARDS; do
    cp "got/firmware-$B.bin" "$OUT/firmware-stable-$B.bin"
  done
fi
ls -l "$OUT"
