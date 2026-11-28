#!/bin/zsh
# S3: the Composition screen's timeline strip on an Android device. Pushes a
# project file and a request (example/src/screens/composition/timelineBench.ts),
# runs the strip's auto-scroll through the load ("loading") and afterwards
# ("steady"), and records the display's own frame statistics (gfxinfo,
# SurfaceFlinger) and the process memory for exactly those spans, driven by the
# app's `[S3] ...` log markers (no polling: the log is read as a stream).
#
# usage: run_timeline_bench.sh <adb serial> <apk or skip-install> <outdir> <project file> [request.json]
# Then: python3 scripts/compose/timeline_summary.py <outdir>
#
# Hold the device lock around a run (lockf -k .../native.lock).
set -u
S=$1; APK=$2; OUT=$3; CLIP=$4; REQ=${5:-}
PKG=com.xdcobra.sherpaonnxexample
DEV=/sdcard/Android/data/$PKG/files/s3-timeline
A=(adb -s $S)
mkdir -p $OUT
log() { echo "[$(date +%H:%M:%S)] $*" | tee -a $OUT/session.txt; }
if $A shell dumpsys window | grep -q "isKeyguardShowing=true"; then log "locked; abort"; exit 3; fi
ORIG=$($A shell settings get system screen_off_timeout | tr -d '\r')
$A shell settings put system screen_off_timeout 1800000
trap '$A shell settings put system screen_off_timeout $ORIG; $A shell am force-stop $PKG' EXIT
if [[ "$APK" != skip-install ]]; then
  log "install $APK"
  $A install -r $APK > $OUT/install.txt 2>&1 || { $A uninstall $PKG >/dev/null 2>&1; $A install $APK > $OUT/install.txt 2>&1; } || { log "install failed"; cat $OUT/install.txt; exit 1; }
fi
# A fresh install asks for these at start; the dialog would cover the bench screen.
$A shell pm grant $PKG android.permission.RECORD_AUDIO 2>/dev/null
$A shell pm grant $PKG android.permission.POST_NOTIFICATIONS 2>/dev/null
$A shell am start -n $PKG/.MainActivity >/dev/null; sleep 8; $A shell am force-stop $PKG
$A shell rm -rf $DEV; $A shell mkdir -p $DEV/in
$A push $CLIP $DEV/in/ > $OUT/push.txt 2>&1
if [[ -z "$REQ" ]]; then
  echo "{\"clip\": \"$(basename $CLIP)\", \"scrollDpPerSec\": 600, \"steadyMs\": 15000}" > $OUT/request.json
  REQ=$OUT/request.json
fi
$A push $REQ $DEV/request.json >/dev/null
$A shell getprop ro.product.model > $OUT/device.txt
$A shell wm size >> $OUT/device.txt
$A shell dumpsys SurfaceFlinger --list > $OUT/layers_before.txt 2>&1
$A logcat -c
snap() { # name: memory and cpu of the app right now
  $A shell dumpsys meminfo $PKG > $OUT/mem_$1.txt 2>&1 </dev/null
  $A shell top -b -n 1 -H -o PID,TID,%CPU,ARGS 2>/dev/null </dev/null | head -25 > $OUT/top_$1.txt
}
# The log is read from a FIFO so the logcat process can be stopped when the
# run is over (a process substitution would keep the script waiting for it).
FIFO=$OUT/logcat.fifo
rm -f $FIFO; mkfifo $FIFO
perl -e 'alarm shift; exec @ARGV' 1500 adb -s $S logcat -v time ReactNativeJS:V '*:S' > $FIFO &
LP=$!
exec 3< $FIFO
log "start"
$A shell am start -n $PKG/.MainActivity >/dev/null
while read -r line <&3; do
  case "$line" in
    *"[S3] loading begin"*)
      $A shell dumpsys gfxinfo $PKG reset > /dev/null </dev/null; snap start; log "loading begin" ;;
    *"[S3] loading end"*)
      $A shell dumpsys gfxinfo $PKG > $OUT/gfx_loading.txt </dev/null; snap loading; log "loading end" ;;
    *"[S3] steady begin"*)
      $A shell dumpsys gfxinfo $PKG reset > /dev/null </dev/null; log "steady begin" ;;
    *"[S3] steady end"*)
      $A shell dumpsys gfxinfo $PKG > $OUT/gfx_steady.txt </dev/null
      $A shell dumpsys gfxinfo $PKG framestats > $OUT/gfx_steady_framestats.txt </dev/null
      LAYER=$($A shell dumpsys SurfaceFlinger --list </dev/null | tr -d '\r' | grep "$PKG" | grep -v "Background\|Bounds\|Surface(\|ActivityRecord\|InputSink" | head -1)
      echo "$LAYER" > $OUT/layer.txt
      $A shell dumpsys SurfaceFlinger --latency "$LAYER" > $OUT/sf_latency_steady.txt 2>&1 </dev/null
      snap steady; log "steady end" ;;
    *"[S3] error"*) log "$line" ;;
    *"[S3] finished"*) log "finished"; break ;;
  esac
  echo "$line" >> $OUT/logcat_s3.txt
done
kill $LP 2>/dev/null; exec 3<&-; rm -f $FIFO
$A shell ls -la $DEV > $OUT/device_files.txt 2>&1
$A pull $DEV/result.json $OUT/result.json > $OUT/pull.txt 2>&1 || log "no result.json: $(cat $OUT/pull.txt)"
$A shell rm -rf $DEV
$A shell am force-stop $PKG
log "session end"
