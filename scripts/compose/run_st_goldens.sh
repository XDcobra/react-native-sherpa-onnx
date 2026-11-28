#!/usr/bin/env bash
# Runs the G3 SurfaceTexture goldens and the colour probe on one Android device:
# every decoder -> SurfaceTexture -> external texture -> renderer -> readback,
# against an independent decode of the fixtures (ffmpeg on this host), plus
# the upload path and the probe of every decoder on every bundled clip.
#
# Builds test/cpp/compose/android (target compose_st_golden) with the NDK,
# compiles the Java side (DecoderSurfaceTexture + StGoldenMain) to a dex, pushes
# both with the fixtures and their references to /data/local/tmp, runs them in
# app_process (a JVM, no app, no Metro) and removes everything it pushed.
#
# Usage: scripts/compose/run_st_goldens.sh <adb-serial> [out-dir]
#   out-dir default: /Volumes/SSD/tmp/gpu-g3/st-<serial>
# Env: ANDROID_NDK_HOME, GOOGLETEST_SOURCE_DIR (as run_gles_goldens.sh),
#      ST_GTEST_FILTER (passed as --gtest_filter), ST_FIXTURES (a subset),
#      ST_FORCE_DRIVER=1 (the driver-RGB plan even where GL_EXT_YUV_target fits,
#      so a device with the extension covers the driver path too),
#      ST_FORCE_NDK=1 (the NDK ASurfaceTexture latch wherever it exists),
#      ST_UNDO_IDENTITY=1 (red run of the undo checks: the undo left out).
# Refuses to run on a locked device (keyguard showing) and never wakes it.
set -euo pipefail

SERIAL="${1:?usage: run_st_goldens.sh <adb-serial> [out-dir]}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
OUT="${2:-/Volumes/SSD/tmp/gpu-g3/st-$SERIAL}"
ADB=(adb -s "$SERIAL")
REMOTE=/data/local/tmp/compose_st
FIX="$ROOT/test/fixtures/videobuffer"
FIXTURES=(gpu_colour_bt601.mp4 gpu_colour_bt709.mp4 gpu_colour_bt2020.mp4
  gpu_colour_bt709_full.mp4 gpu_hevc_bt709.mp4 gpu_hevc10_bt2020.mp4 gpu_1080p.mp4
  gpu_vp9_bt709.webm range_full.mp4 range_limited.mp4 hevc_main10.mp4 h264_720p_5s_b.mp4
  h264_16x32.mp4)
MAX_FRAMES=10
# ST_FIXTURES="a.mp4 b.mp4" runs a subset.
if [[ -n "${ST_FIXTURES:-}" ]]; then read -r -a FIXTURES <<<"$ST_FIXTURES"; fi

die() { echo "st goldens: $*" >&2; exit 2; }

[[ "$("${ADB[@]}" get-state 2>/dev/null)" == "device" ]] || die "$SERIAL is not connected"
if "${ADB[@]}" shell dumpsys window 2>/dev/null | grep -q "isKeyguardShowing=true"; then
  die "$SERIAL is locked (keyguard showing); unlock it first, nothing was run"
fi

ABI="$("${ADB[@]}" shell getprop ro.product.cpu.abi | tr -d '\r')"
case "$ABI" in
  arm64-v8a | x86_64) ;;
  *) die "unsupported ABI $ABI" ;;
esac
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
NDK_VERSION="$(sed -n "s/.*ndkVersion : '\([0-9.]*\)'.*/\1/p" "$ROOT/example/android/build.gradle" | head -1)"
NDK="${ANDROID_NDK_HOME:-$SDK/ndk/$NDK_VERSION}"
[[ -f "$NDK/build/cmake/android.toolchain.cmake" ]] || die "no NDK at $NDK"
PLATFORM_JAR="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)"
D8="$(ls -d "$SDK"/build-tools/*/d8 | sort -V | tail -1)"
[[ -f "$PLATFORM_JAR" && -x "$D8" ]] || die "no android.jar / d8 in $SDK"
GTEST="${GOOGLETEST_SOURCE_DIR:-}"
if [[ -z "$GTEST" && -f "$ROOT/test/cpp/build/_deps/googletest-src/CMakeLists.txt" ]]; then
  GTEST="$ROOT/test/cpp/build/_deps/googletest-src"
fi
LIBYUV="$ROOT/android/build/prebuilt-downloads/libyuv-aar-extract/jni/$ABI/libyuv.so"
[[ -f "$LIBYUV" ]] || die "no prebuilt libyuv at $LIBYUV (run an Android build once)"

BUILD="$OUT/build-$ABI"
STAGE="$OUT/stage"
rm -rf "$STAGE" && mkdir -p "$BUILD" "$STAGE"
echo "== build ($ABI, NDK $(basename "$NDK"))"
cmake -S "$ROOT/test/cpp/compose/android" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-24 -DANDROID_STL=c++_static \
  -DLIBYUV_SO="$LIBYUV" -DCMAKE_BUILD_TYPE=Release ${GTEST:+-DGOOGLETEST_SOURCE_DIR="$GTEST"} \
  >"$OUT/cmake.log"
cmake --build "$BUILD" --target compose_st_golden -j 8 >"$OUT/build.log" ||
  { tail -40 "$OUT/build.log" >&2; die "build failed"; }

echo "== java"
rm -rf "$OUT/classes" && mkdir -p "$OUT/classes"
javac -nowarn -source 11 -target 11 -cp "$PLATFORM_JAR" -d "$OUT/classes" \
  "$ROOT/android/src/main/java/com/sherpaonnx/video/gpu/DecoderSurfaceTexture.java" \
  "$ROOT/test/cpp/compose/android/java/com/sherpaonnx/video/gpu/test/StGoldenMain.java" 2>"$OUT/javac.log"
"$D8" --min-api 24 --lib "$PLATFORM_JAR" --output "$STAGE" $(find "$OUT/classes" -name '*.class')
mv "$STAGE/classes.dex" "$STAGE/st_golden.dex"

echo "== fixtures and references"
# The SDK's reading of a stream's tags (FfmpegDemuxer::MapColorSpace).
for f in "${FIXTURES[@]}"; do
  IFS='|' read -r cs prim trc range pix h < <(ffprobe -v error -select_streams v:0 \
    -show_entries stream=color_space,color_primaries,color_transfer,color_range,pix_fmt,height \
    -of default=nw=1:nk=0 "$FIX/$f" | awk -F= '{v[$1]=$2} END {print v["color_space"] "|" v["color_primaries"] "|" v["color_transfer"] "|" v["color_range"] "|" v["pix_fmt"] "|" v["height"]}')
  python3 -I - "$cs" "$prim" "$trc" "$range" "$pix" "$h" "$MAX_FRAMES" >"$STAGE/$f.info" <<'PY'
import sys
cs, prim, trc, rng, pix, h, maxf = sys.argv[1:8]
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
print(f"bitdepth={10 if '10' in pix else 8}\nframes={maxf}")
PY
  case "$pix" in yuv420p | yuvj420p | yuv420p10le) ;; *) die "$f decodes as $pix" ;; esac
  # Native decoder output: no -pix_fmt, so nothing converts the range.
  ffmpeg -y -hide_banner -loglevel error -i "$FIX/$f" -frames:v "$MAX_FRAMES" -f rawvideo \
    "$STAGE/$f.ref.yuv"
  read -r w hh < <(ffprobe -v error -select_streams v:0 -show_entries stream=width,height \
    -of csv=p=0:s=x "$FIX/$f" | tr x ' ')
  frames="$(python3 -I -c 'import os,sys; w,h,b=int(sys.argv[1]),int(sys.argv[2]),int(sys.argv[3]); print(os.path.getsize(sys.argv[4]) // ((w*h + 2*((w+1)//2)*((h+1)//2))*b))' \
    "$w" "$hh" "$([[ $pix == *10* ]] && echo 2 || echo 1)" "$STAGE/$f.ref.yuv")"
  [[ "$frames" -gt 0 ]] || die "$f: no reference frames"
  sed -i '' "s/^frames=.*/frames=$frames/" "$STAGE/$f.info"
  cp "$FIX/$f" "$STAGE/"
  echo "$f" >>"$STAGE/fixtures.txt"
done
cp "$BUILD/libcompose_st_golden.so" "$LIBYUV" "$STAGE/"

cleanup() { "${ADB[@]}" shell rm -rf "$REMOTE" >/dev/null 2>&1 || true; }
trap cleanup EXIT
"${ADB[@]}" shell rm -rf "$REMOTE"
"${ADB[@]}" push "$STAGE" "$REMOTE" >/dev/null

echo "== run"
set +e
"${ADB[@]}" shell "cd $REMOTE && ${ST_FORCE_DRIVER:+ST_FORCE_DRIVER=1} ${ST_FORCE_NDK:+ST_FORCE_NDK=1} ${ST_UNDO_IDENTITY:+ST_UNDO_IDENTITY=1} LD_LIBRARY_PATH=$REMOTE CLASSPATH=$REMOTE/st_golden.dex \
  app_process $REMOTE com.sherpaonnx.video.gpu.test.StGoldenMain $REMOTE \
  ${ST_GTEST_FILTER:+--gtest_filter=$ST_GTEST_FILTER}" | tr -d '\r' >"$OUT/run.txt"
rc=${PIPESTATUS[0]}
set -e
grep -E "^(GPU|CAPS|DECODER|PROBE|GOLDEN|STATS|UNDO|FATAL)|\[  (PASSED|FAILED|SKIPPED) |tests ran" "$OUT/run.txt" || true
{
  echo "device $SERIAL ($("${ADB[@]}" shell getprop ro.product.model | tr -d '\r'), API $("${ADB[@]}" shell getprop ro.build.version.sdk | tr -d '\r'), $ABI)"
  grep -hE "^(GPU|CAPS|DECODER|PROBE)" "$OUT/run.txt" | sort -u
} >"$OUT/probe.txt"
echo "== results in $OUT (run.txt, probe.txt)"
exit "$rc"
