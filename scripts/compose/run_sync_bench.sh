#!/usr/bin/env zsh
# S1: the A/V sync run of the composition preview on one Android device (or the
# emulator) through the example app's Composition screen. Each run is one
# `<preset>:<durationMs>` ("long" = one composition of the clap clip's pattern for
# that long, a seam every 2 s; "bed" / "track" / "overlay" / "clip" loop the short
# presets; "clip" is the plain clip, the preview before compositions). The app
# logs `[P5-SYNC] t=…` every 10 s (the preview's own A/V offset against the audio
# output's timestamps, drift, dropped frames, underruns) and writes
# `p5-sync/result.json`; then `scripts/compose/sync_summary.py <out>/<run>` fits
# the drift.
#
# usage: scripts/compose/run_sync_bench.sh <adb-serial> <apk> <out-dir> <preset:ms>... [-- skip-install]
# Refuses a locked device (keyguard showing) and never wakes it. The caller holds
# the native lock. The runs wait on the app's `finished` marker (one bounded
# logcat read), never on polling.
set -u
S=$1; APK=$2; OUT=$3; shift 3
SKIP=""
RUNS=()
for a in "$@"; do
  if [[ "$a" == "--" ]]; then continue; fi
  if [[ "$a" == "skip-install" ]]; then SKIP=skip-install; else RUNS+=("$a"); fi
done
PKG=com.xdcobra.sherpaonnxexample
DEV=/sdcard/Android/data/$PKG/files/p5-sync
A=(adb -s $S)
mkdir -p $OUT
log() { echo "[$(date +%H:%M:%S)] $*" | tee -a $OUT/session.txt; }
if [[ "$S" != emulator-* ]] && $A shell dumpsys window | grep -q "isKeyguardShowing=true"; then log "locked; abort"; exit 3; fi
ORIG=$($A shell settings get system screen_off_timeout | tr -d '\r')
$A shell settings put system screen_off_timeout 1800000
trap '$A shell settings put system screen_off_timeout $ORIG; $A shell am force-stop $PKG' EXIT
if [[ -z "$SKIP" ]]; then
  log "install $APK"
  $A install -r $APK > $OUT/install.txt 2>&1 || { $A uninstall $PKG >/dev/null 2>&1; $A install $APK > $OUT/install.txt 2>&1; } || { log "install failed"; cat $OUT/install.txt; exit 1; }
fi
# A fresh install asks for these at start; the dialog would cover the bench screen.
$A shell pm grant $PKG android.permission.RECORD_AUDIO 2>/dev/null
$A shell pm grant $PKG android.permission.POST_NOTIFICATIONS 2>/dev/null
[[ -n "$SKIP" ]] || { $A shell am start -n $PKG/.MainActivity >/dev/null; sleep 8; $A shell am force-stop $PKG; }
for run in "${RUNS[@]}"; do
  preset=${run%%:*}; ms=${run##*:}
  R=$OUT/$preset-$ms
  mkdir -p $R
  $A shell rm -rf $DEV; $A shell mkdir -p $DEV
  echo "{\"preset\":\"$preset\",\"durationMs\":$ms,\"logEveryMs\":10000,\"functionChecks\":${FUNCTION:-false},\"parityChecks\":${PARITY:-false},\"updateChecks\":${UPDATE:-false}${PEAKS_CLIP:+,\"peaksClip\":\"$(basename $PEAKS_CLIP)\"}}" > $R/request.json
  $A push $R/request.json $DEV/request.json >/dev/null
  # PEAKS_CLIP=<file>: a stereo AAC clip whose `computeAudioPeaks` result is logged (`[P5-SYNC] peaks ...`)
  [[ -n "${PEAKS_CLIP:-}" ]] && $A push $PEAKS_CLIP $DEV/ >/dev/null
  $A logcat -c
  $A logcat -v time > $R/logcat.txt 2>&1 &
  LC=$!
  $A shell dumpsys cpuinfo > $R/cpuinfo_before.txt 2>&1
  log "run $preset ${ms} ms"
  $A shell am start -n $PKG/.MainActivity >/dev/null
  perl -e 'alarm shift; exec @ARGV' $(( ms / 1000 + 180 )) $A logcat -v time -m 1 -e "P5-SYNC\\] finished" > $R/finished.txt 2>&1 || log "no finished marker for $run"
  $A shell dumpsys cpuinfo > $R/cpuinfo_after.txt 2>&1
  kill $LC 2>/dev/null
  $A pull $DEV/result.json $R/result.json >/dev/null; $A pull $DEV $R/dev >/dev/null 2>&1
  $A shell rm -rf $DEV
  $A shell am force-stop $PKG
  log "done $run"
done
log "session end"
