#!/usr/bin/env zsh
# The background check on iOS: the example app's sync bench plays (a composition preview, the
# plain clip preview, the PCM player or the audio mixer), the app goes to the background
# (Settings to the front) after 14 s, comes back 6 s later, and background_check.py says
# whether it plays on after the return (PLAYS / FROZEN / OTHER).
#
# usage: scripts/compose/run_background_check_ios.sh <device> <out-dir> <kind>...
#   device: `sim:<udid>` (a booted simulator) or `dev` (the iPhone pymobiledevice3 talks to;
#           PMD3=<path to pymobiledevice3>, default from PATH; developer image mounted).
#   kind:   bed   the bed composition preview (pauseOnBackground: false)
#           seek  bed, with a seek as the app leaves the foreground (inactive and background)
#           clip  the plain clip preview, with that seek
#           hold  bed with pauseOnBackground: true, the seek, and play() when the app is back
#           pcm   the PCM player on the clip's sound
#           mix   the audio mixer on the clip's sound
#           pcmhold, mixhold  the same, paused by the app in the background, played when back
# The example app must be installed. Without the `audio` background mode (the example app has
# none) iOS suspends the app in the background: a run that freezes shows FROZEN.
set -u
DEVICE=$1; OUT=$2; shift 2
BID=com.xdcobra.sherpaonnxexample
HERE=${0:A:h}
PMD3=${PMD3:-pymobiledevice3}
mkdir -p $OUT
log() { echo "[$(date +%H:%M:%S)] $*" | tee -a $OUT/session.txt; }
request() {
  local base='"durationMs":45000,"logEveryMs":1000'
  case $1 in
    bed) echo "{\"preset\":\"bed\",$base}" ;;
    seek) echo "{\"preset\":\"bed\",$base,\"seekOnBackground\":true}" ;;
    clip) echo "{\"preset\":\"clip\",$base,\"seekOnBackground\":true}" ;;
    hold) echo "{\"preset\":\"bed\",$base,\"pauseOnBackground\":true,\"playOnActive\":true,\"seekOnBackground\":true}" ;;
    pcm) echo "{$base,\"soundBackground\":\"pcm\"}" ;;
    mix) echo "{$base,\"soundBackground\":\"mix\"}" ;;
    pcmhold|mixhold) echo "{$base,\"soundBackground\":\"${1%hold}\",\"pauseOnBackground\":true,\"playOnActive\":true}" ;;
    *) return 1 ;;
  esac
}
if [[ $DEVICE == sim:* ]]; then
  U=${DEVICE#sim:}
  DATA=$(xcrun simctl get_app_container $U $BID data) || { log "app not installed"; exit 1; }
  stop_app() { xcrun simctl terminate $U $BID >/dev/null 2>&1; }
  stop_settings() { xcrun simctl terminate $U com.apple.Preferences >/dev/null 2>&1; }
  launch() { xcrun simctl launch $U $1 >/dev/null; }
  put() { rm -rf "$DATA/Documents/p5-sync"; mkdir -p "$DATA/Documents/p5-sync"; cp $1 "$DATA/Documents/p5-sync/request.json"; }
  done_yet() { [[ -f "$DATA/Documents/p5-sync/request.done.json" ]]; }
  get() { cp "$DATA/Documents/p5-sync/result.json" $1 2>/dev/null; }
else
  stop_app() { timeout 60 $PMD3 developer dvt pkill SherpaOnnxExample >/dev/null 2>&1; }
  stop_settings() { timeout 60 $PMD3 developer dvt pkill Preferences >/dev/null 2>&1; }
  launch() { timeout 60 $PMD3 developer dvt launch --no-kill-existing $1 >/dev/null 2>&1; }
  put() {
    local stage=$OUT/.stage; rm -rf $stage; mkdir -p $stage/p5-sync; cp $1 $stage/p5-sync/request.json
    timeout 60 $PMD3 apps rm $BID Documents/p5-sync >/dev/null 2>&1
    timeout 120 $PMD3 apps push $BID $stage/p5-sync Documents/ >/dev/null 2>&1
    rm -rf $stage
  }
  done_yet() {
    rm -f $OUT/.done.json
    timeout 60 $PMD3 apps pull $BID Documents/p5-sync/request.done.json $OUT/.done.json >/dev/null 2>&1
    [[ -f $OUT/.done.json ]]
  }
  get() { timeout 120 $PMD3 apps pull $BID Documents/p5-sync/result.json $1 >/dev/null 2>&1; rm -f $OUT/.done.json; }
fi
for kind in "$@"; do
  R=$OUT/$kind; mkdir -p $R
  request $kind > $R/request.json || { log "unknown kind $kind"; continue; }
  stop_app
  put $R/request.json
  t0=$(date +%s)
  launch $BID
  sleep 14
  log "$kind: Settings to the front"
  launch com.apple.Preferences
  sleep 6
  log "$kind: back to the app"
  launch $BID
  # The run renames its request when it is done: a bounded wait on that file.
  while (( $(date +%s) - t0 < 150 )); do done_yet && break; sleep 3; done
  get $R/result.json
  stop_settings
  log "$kind: $(python3 -I $HERE/background_check.py $R/result.json | cut -c1-300)"
done
log "session end"
