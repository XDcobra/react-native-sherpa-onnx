#!/usr/bin/env bash
# Runs the G4 encoder-output harness on one Android device: decoder ->
# SurfaceTexture -> compositor -> encoder input Surface (or readback into NV12
# buffers, the API 24-25 path) -> file, for H.264 and HEVC, 1/2/3/10-frame
# clips, a mid-GOP range, long exports (pipelined and serial) and the 10-bit
# refusals. The files come back to this host and are checked here,
# independently, with ffprobe / ffmpeg (scripts/compose/verify_encode.py).
#
# Builds test/cpp/compose/android (target compose_enc_golden) with the NDK,
# compiles DecoderSurfaceTexture + EncGoldenMain to a dex, pushes them with the
# fixtures to /data/local/tmp, runs them in app_process (a JVM, no app, no
# Metro), pulls the outputs and removes everything it pushed.
#
# Usage: scripts/compose/run_encode_goldens.sh <adb-serial> [out-dir]
#   out-dir default: /Volumes/SSD/tmp/gpu-g4/enc-<serial>
# Env: ANDROID_NDK_HOME, GOOGLETEST_SOURCE_DIR (as run_st_goldens.sh),
#      ENC_EXTRA_FIXTURES=<dir> with the 1080p / 4K identity clips
#        (id1080_h264_bf.mp4, id1080_hevc_bf.mp4, id4k_h264_bf.mp4,
#        id4k_hevc_bf.mp4, id1080_hevc10_hlg.mp4) for the long 1080p / 4K
#        exports and throughput; ENC_CASES=<file> replaces the case list.
# Refuses to run on a locked device (keyguard showing) and never wakes it.
set -euo pipefail

SERIAL="${1:?usage: run_encode_goldens.sh <adb-serial> [out-dir]}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
OUT="${2:-/Volumes/SSD/tmp/gpu-g4/enc-$SERIAL}"
ADB=(adb -s "$SERIAL")
REMOTE=/data/local/tmp/compose_enc
FIX="$ROOT/test/fixtures/videobuffer"
EXTRA="${ENC_EXTRA_FIXTURES:-}"

die() { echo "encode goldens: $*" >&2; exit 2; }

[[ "$("${ADB[@]}" get-state 2>/dev/null)" == "device" ]] || die "$SERIAL is not connected"
if "${ADB[@]}" shell dumpsys window 2>/dev/null | grep -q "isKeyguardShowing=true"; then
  die "$SERIAL is locked (keyguard showing); unlock it first, nothing was run"
fi

ABI="$("${ADB[@]}" shell getprop ro.product.cpu.abi | tr -d '\r')"
case "$ABI" in arm64-v8a | x86_64) ;; *) die "unsupported ABI $ABI" ;; esac
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
NDK_VERSION="$(sed -n "s/.*ndkVersion : '\([0-9.]*\)'.*/\1/p" "$ROOT/example/android/build.gradle" | head -1)"
NDK="${ANDROID_NDK_HOME:-$SDK/ndk/$NDK_VERSION}"
[[ -f "$NDK/build/cmake/android.toolchain.cmake" ]] || die "no NDK at $NDK"
PLATFORM_JAR="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)"
D8="$(ls -d "$SDK"/build-tools/*/d8 | sort -V | tail -1)"
GTEST="${GOOGLETEST_SOURCE_DIR:-}"
if [[ -z "$GTEST" && -f "$ROOT/test/cpp/build/_deps/googletest-src/CMakeLists.txt" ]]; then
  GTEST="$ROOT/test/cpp/build/_deps/googletest-src"
fi
LIBYUV="$ROOT/android/build/prebuilt-downloads/libyuv-aar-extract/jni/$ABI/libyuv.so"
[[ -f "$LIBYUV" ]] || die "no prebuilt libyuv at $LIBYUV (run an Android build once)"

BUILD="$OUT/build-$ABI"
STAGE="$OUT/stage"
rm -rf "$STAGE" "$OUT/out" && mkdir -p "$BUILD" "$STAGE/out" "$OUT/out"
echo "== build ($ABI, NDK $(basename "$NDK"))"
cmake -S "$ROOT/test/cpp/compose/android" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-24 -DANDROID_STL=c++_static \
  -DLIBYUV_SO="$LIBYUV" -DCMAKE_BUILD_TYPE=Release ${GTEST:+-DGOOGLETEST_SOURCE_DIR="$GTEST"} \
  >"$OUT/cmake.log"
cmake --build "$BUILD" --target compose_enc_golden -j 8 >"$OUT/build.log" ||
  { grep -E "error" "$OUT/build.log" | head -40 >&2; die "build failed"; }

echo "== java"
rm -rf "$OUT/classes" && mkdir -p "$OUT/classes"
javac -nowarn -source 11 -target 11 -cp "$PLATFORM_JAR" -d "$OUT/classes" \
  "$ROOT/android/src/main/java/com/sherpaonnx/video/gpu/DecoderSurfaceTexture.java" \
  "$ROOT/test/cpp/compose/android/java/com/sherpaonnx/video/gpu/test/EncGoldenMain.java" 2>"$OUT/javac.log"
"$D8" --min-api 24 --lib "$PLATFORM_JAR" --output "$STAGE" $(find "$OUT/classes" -name '*.class')
mv "$STAGE/classes.dex" "$STAGE/enc_golden.dex"

# name|fixture|start|count|codec|mode|serial|bits[|encoder]
#   encoder (optional): that encoder by name instead of the first hardware one
#   that takes the size (e.g. a software encoder for the input A/B).
#   mode: auto (the rule: Surface on API 26+), readback (the API 24-25 path:
#   NV12 buffers from a PBO ring), surface10force (a 10-bit Surface on an
#   encoder without FEATURE_HdrEditing, to show what the refusal prevents),
#   upload / upload_readback (CPU frames + plane upload instead of the
#   SurfaceTexture, so the chroma is reconstructed by our shader, not the
#   driver's external sampler).
CASES="$STAGE/cases.txt"
if [[ -n "${ENC_CASES:-}" ]]; then
  cp "$ENC_CASES" "$CASES"
else
  {
    for n in 1 2 3 10; do
      echo "h264_720p_$n|h264_720p_5s_b.mp4|0|$n|h264|auto|0|8"
      echo "hevc_720p_$n|h264_720p_5s_b.mp4|0|$n|hevc|auto|0|8"
      echo "hevc_320_$n|mkv_hevc_bf_3s.mkv|0|$n|hevc|auto|0|8"
    done
    echo "h264_720p_midgop|h264_720p_5s_b.mp4|17|15|h264|auto|0|8"
    echo "h264_720p_long|h264_720p_5s_b.mp4|0|150|h264|auto|0|8"
    echo "h264_720p_long_serial|h264_720p_5s_b.mp4|0|150|h264|auto|1|8"
    echo "hevc_720p_long|h264_720p_5s_b.mp4|0|150|hevc|auto|0|8"
    echo "hevc_320_long|mkv_hevc_bf_3s.mkv|0|90|hevc|auto|0|8"
    echo "h264_320_long|mkv_h264_bf_10s.mkv|0|300|h264|auto|0|8"
    echo "h264_320_long_serial|mkv_h264_bf_10s.mkv|0|300|h264|auto|1|8"
    echo "h264_720p_readback_3|h264_720p_5s_b.mp4|0|3|h264|readback|0|8"
    echo "h264_720p_readback_long|h264_720p_5s_b.mp4|0|150|h264|readback|0|8"
    echo "hevc_320_readback_10|mkv_hevc_bf_3s.mkv|0|10|hevc|readback|0|8"
    echo "colour_bt709|gpu_colour_bt709.mp4|0|2|h264|auto|0|8"
    echo "colour_bt601|gpu_colour_bt601.mp4|0|2|h264|auto|0|8"
    echo "hevc10_refused|gpu_hevc10_bt2020.mp4|0|2|hevc|auto|0|10"
    if [[ -n "$EXTRA" ]]; then
      for c in h264 hevc; do
        echo "${c}_1080p_long|id1080_${c}_bf.mp4|0|300|$c|auto|0|8"
        echo "${c}_1080p_long_serial|id1080_${c}_bf.mp4|0|300|$c|auto|1|8"
        echo "${c}_4k_long|id4k_${c}_bf.mp4|0|90|$c|auto|0|8"
        echo "${c}_4k_long_serial|id4k_${c}_bf.mp4|0|90|$c|auto|1|8"
      done
      echo "h264_1080p_readback_long|id1080_h264_bf.mp4|0|300|h264|readback|0|8"
      echo "hevc10_1080p_refused|id1080_hevc10_hlg.mp4|0|10|hevc|auto|0|10"
      echo "hevc10_1080p_force|id1080_hevc10_hlg.mp4|0|10|hevc|surface10force|0|10"
    fi
  } >"$CASES"
fi

echo "== fixtures"
for f in $(cut -d'|' -f2 "$CASES" | sort -u); do
  src="$FIX/$f"
  [[ -f "$src" ]] || src="$EXTRA/$f"
  [[ -f "$src" ]] || { echo "missing fixture $f (skipped)"; continue; }
  IFS='|' read -r cs prim trc range pix h < <(ffprobe -v error -select_streams v:0 \
    -show_entries stream=color_space,color_primaries,color_transfer,color_range,pix_fmt,height \
    -of default=nw=1:nk=0 "$src" | awk -F= '{v[$1]=$2} END {print v["color_space"] "|" v["color_primaries"] "|" v["color_transfer"] "|" v["color_range"] "|" v["pix_fmt"] "|" v["height"]}')
  python3 -I - "$cs" "$prim" "$trc" "$range" "$pix" "$h" >"$STAGE/$f.info" <<'PY'
import sys
cs, prim, trc, rng, pix, h = sys.argv[1:7]
mat = {"bt709": 1, "smpte170m": 6, "bt470bg": 5, "bt2020nc": 9, "bt2020c": 10}.get(cs, 2)
pri = {"bt709": 1, "smpte170m": 6, "bt470bg": 5, "bt2020": 9}.get(prim, 2)
tr = {"bt709": 1, "smpte170m": 6, "bt2020-10": 14, "arib-std-b67": 18, "smpte2084": 16}.get(trc, 2)
rc = {"tv": 1, "pc": 2}.get(rng, 0)
if mat == 1: sdk = "709"
elif mat in (9, 10): sdk = "2020"
elif mat in (5, 6): sdk = "601"
else: sdk = "709" if int(h) >= 720 else "601"
print(f"matrix={mat}\nprimaries={pri}\ntransfer={tr}\nrange={rc}")
print(f"sdkmatrix={sdk}\nsdkrange={'full' if rc == 2 else 'limited'}")
print(f"bitdepth={10 if '10' in pix else 8}")
PY
  cp "$src" "$STAGE/"
done
cp "$BUILD/libcompose_enc_golden.so" "$LIBYUV" "$STAGE/"

cleanup() { "${ADB[@]}" shell rm -rf "$REMOTE" >/dev/null 2>&1 || true; }
trap cleanup EXIT
"${ADB[@]}" shell rm -rf "$REMOTE"
"${ADB[@]}" push "$STAGE" "$REMOTE" >/dev/null
"${ADB[@]}" shell mkdir -p "$REMOTE/out"  # adb push skips empty directories

echo "== run"
set +e
"${ADB[@]}" shell "cd $REMOTE && LD_LIBRARY_PATH=$REMOTE CLASSPATH=$REMOTE/enc_golden.dex \
  app_process $REMOTE com.sherpaonnx.video.gpu.test.EncGoldenMain $REMOTE" | tr -d '\r' >"$OUT/run.txt"
rc=${PIPESTATUS[0]}
set -e
grep -E "^(GPU|ENCODE|ENCPROBE|FATAL)|\[  (PASSED|FAILED) " "$OUT/run.txt" || true
"${ADB[@]}" pull "$REMOTE/out/." "$OUT/out" >/dev/null

echo "== verify (ffprobe / ffmpeg on this host)"
{
  echo "device $SERIAL ($("${ADB[@]}" shell getprop ro.product.model | tr -d '\r'), API $("${ADB[@]}" shell getprop ro.build.version.sdk | tr -d '\r'), $ABI)"
  grep -hE "^(GPU|CODEC enc|ENCPROBE)" "$OUT/run.txt" | sort -u
} >"$OUT/probe.txt"
set +e
python3 -I "$ROOT/scripts/compose/verify_encode.py" "$OUT/out" "$FIX" ${EXTRA:+"$EXTRA"} \
  --json "$OUT/verify.json" | tee "$OUT/verify.txt"
vrc=${PIPESTATUS[0]}
set -e
echo "== results in $OUT (run.txt, probe.txt, verify.txt, verify.json, out/)"
[[ $rc -eq 0 && $vrc -eq 0 ]]
