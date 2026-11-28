#!/usr/bin/env zsh
# G6 preview bench on one Android device (or the emulator) through the example
# app's Video preview screen: each case of the request plays a clip with one
# renderer (`legacy` / `compositor` / `auto`) and records the renderer's own
# counters; per case this script also reads the display's frame record
# (`dumpsys SurfaceFlinger --latency` of the app's SurfaceView layers) for
# exactly the measured span. Optional per case: the parity check (exact seek,
# the preview's picture against the export's frame) and timeline thumbnails.
#
# It waits on the app's log markers (`[G6-PREVIEW] measure <case>` /
# `measured <case>` / `finished`) with `logcat -m`, never by polling.
#
# Cases with `texts` (E26) also write <name>.preview.png / <name>.export.png, pulled to <out-dir>/out.
#
# usage: scripts/compose/run_preview_bench.sh <adb-serial> <apk> <out-dir> <request.json> [skip-install]
#   request.json: {"cases": [{"name", "clip", "renderer", "playMs", "startAtUs"?,
#                 "parityAtUs"?, "thumbnails"?: {"count", "maxSide"}}]};
#                 clips from test/fixtures/videobuffer or $PREVIEW_EXTRA_FIXTURES
#                 (the 1080p / 4K identity clips: id1080_h264_bf.mp4, ...).
#   then: scripts/compose/preview_latency.py <out-dir>
# PREVIEW_SHOTS=1 also saves a screenshot per case (shot_<case>.png) while it plays.
# Refuses to run on a locked device (keyguard showing) and never wakes it.
set -u
S=$1; APK=$2; OUT=$3; REQ=$4; SKIP=${5:-}
ROOT="$(cd "$(dirname "$0")/../.." && pwd -P)"
PKG=com.xdcobra.sherpaonnxexample
DEV=/sdcard/Android/data/$PKG/files/g6-preview
FIX=$ROOT/test/fixtures/videobuffer
EXTRA=${PREVIEW_EXTRA_FIXTURES:-}
A=(adb -s $S)
mkdir -p $OUT
log() { echo "[$(date +%H:%M:%S)] $*" | tee -a $OUT/session.txt; }
# One logcat line matching $1, waiting at most $2 s.
waitlog() { perl -e 'alarm shift; exec @ARGV' $2 $A logcat -v time -m 1 -e "$1" >> $OUT/markers.txt 2>&1; }
cases() { python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1]))["cases"]; print("\n".join(sorted({c["clip"] for c in d}) if sys.argv[2]=="clips" else [c["name"] for c in d]))' $REQ $1; }
if [[ "$S" != emulator-* ]] && $A shell dumpsys window | grep -q "isKeyguardShowing=true"; then log "locked; abort"; exit 3; fi
ORIG=$($A shell settings get system screen_off_timeout | tr -d '\r')
$A shell settings put system screen_off_timeout 1800000
trap '$A shell settings put system screen_off_timeout $ORIG; $A shell am force-stop $PKG' EXIT
if [[ -z "$SKIP" ]]; then
  log "install $APK"
  $A install -r $APK > $OUT/install.txt 2>&1 || { log "install failed"; cat $OUT/install.txt; exit 1; }
fi
# A fresh install asks for these at start; the dialog would cover the bench screen.
$A shell pm grant $PKG android.permission.RECORD_AUDIO 2>/dev/null
$A shell pm grant $PKG android.permission.POST_NOTIFICATIONS 2>/dev/null
[[ -n "$SKIP" ]] || { $A shell am start -n $PKG/.MainActivity >/dev/null; sleep 8; $A shell am force-stop $PKG; }
$A shell rm -rf $DEV; $A shell mkdir -p $DEV/in
for f in $(cases clips); do
  src=$FIX/$f; [[ -f $src || -z "$EXTRA" ]] || src=$EXTRA/$f
  $A push $src $DEV/in/ >/dev/null || log "push failed $f"
done
$A push $REQ $DEV/request.json >/dev/null
$A logcat -c
$A logcat -v time > $OUT/logcat.txt 2>&1 &
LC=$!
log "run"
$A shell am start -n $PKG/.MainActivity >/dev/null
for name in $(cases names); do
  waitlog "G6-PREVIEW\\] measure $name\$" 120 || { log "no measure marker for $name"; continue; }
  $A shell dumpsys SurfaceFlinger --latency-clear >/dev/null 2>&1
  # PREVIEW_SHOTS=1: a screenshot of the view while the case plays (the picture's aspect).
  [[ -n "${PREVIEW_SHOTS:-}" ]] && $A exec-out screencap -p > $OUT/shot_$name.png 2>/dev/null
  waitlog "G6-PREVIEW\\] measured $name\$" 120 || { log "no measured marker for $name"; continue; }
  $A shell dumpsys SurfaceFlinger --list > $OUT/layers_$name.txt 2>&1
  : > $OUT/latency_$name.txt
  grep -E "SurfaceView\[$PKG" $OUT/layers_$name.txt | tr -d '\r' | while IFS= read -r layer; do
    echo "== $layer" >> $OUT/latency_$name.txt
    $A shell dumpsys SurfaceFlinger --latency "\"$layer\"" >> $OUT/latency_$name.txt 2>&1 < /dev/null
  done
  log "measured $name"
done
waitlog "G6-PREVIEW\\] finished" 300 || log "no finished marker"
kill $LC 2>/dev/null
$A pull $DEV/result.json $OUT/result.json >/dev/null
$A pull $DEV/out $OUT/ >/dev/null 2>&1 || true   # E26: the preview / export pictures of cases with texts
$A shell rm -rf $DEV
log "session end"
