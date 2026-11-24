#!/usr/bin/env bash
# Runs the compositor golden tests on the GLES backend of one Android device:
# builds test/cpp/compose/android with the NDK for the device's ABI, pushes the
# binary to /data/local/tmp, runs it (and once more without
# GL_EXT_texture_norm16 when the device has it, so both 10-bit plane paths
# run), collects the results and removes what it pushed. No app or Metro.
#
# Usage: scripts/compose/run_gles_goldens.sh <adb-serial> [out-dir]
#   out-dir default: /Volumes/SSD/tmp/gpu-g2/gles-<serial>
# Env: ANDROID_NDK_HOME (default: $ANDROID_HOME/ndk/<example ndkVersion>),
#      GOOGLETEST_SOURCE_DIR (default: test/cpp/build/_deps/googletest-src if present).
# Refuses to run on a locked device (keyguard showing) and never wakes it.
set -euo pipefail

SERIAL="${1:?usage: run_gles_goldens.sh <adb-serial> [out-dir]}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
OUT="${2:-/Volumes/SSD/tmp/gpu-g2/gles-$SERIAL}"
ADB=(adb -s "$SERIAL")
REMOTE=/data/local/tmp/compose_goldens

die() { echo "gles goldens: $*" >&2; exit 2; }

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
GTEST="${GOOGLETEST_SOURCE_DIR:-}"
if [[ -z "$GTEST" && -f "$ROOT/test/cpp/build/_deps/googletest-src/CMakeLists.txt" ]]; then
  GTEST="$ROOT/test/cpp/build/_deps/googletest-src"
fi

BUILD="$OUT/build-$ABI"
mkdir -p "$BUILD"
echo "== build ($ABI, NDK $(basename "$NDK"))"
cmake -S "$ROOT/test/cpp/compose/android" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release ${GTEST:+-DGOOGLETEST_SOURCE_DIR="$GTEST"} >"$OUT/cmake.log"
cmake --build "$BUILD" -j 8 >"$OUT/build.log" || { tail -40 "$OUT/build.log" >&2; die "build failed"; }

cleanup() { "${ADB[@]}" shell rm -rf "$REMOTE" >/dev/null 2>&1 || true; }
trap cleanup EXIT
"${ADB[@]}" shell mkdir -p "$REMOTE"
"${ADB[@]}" push "$BUILD/compose_gles_golden_test" "$REMOTE/" >/dev/null

run() {
  local name="$1" envs="$2"
  echo "== run: $name"
  set +e
  "${ADB[@]}" shell "cd $REMOTE && $envs ./compose_gles_golden_test" | tr -d '\r' >"$OUT/$name.txt"
  local rc=${PIPESTATUS[0]}
  set -e
  grep -E "^(GPU|CAPS|EGLWINDOW|GOLDEN)|\[  (PASSED|FAILED|SKIPPED) |tests ran" "$OUT/$name.txt" || true
  return "$rc"
}

status=0
run default "" || status=1
if grep -q "GL_EXT_texture_norm16=yes" "$OUT/default.txt"; then
  run no-norm16 "GOLDEN_NO_NORM16=1" || status=1
fi
{
  echo "device $SERIAL ($("${ADB[@]}" shell getprop ro.product.model | tr -d '\r'), API $("${ADB[@]}" shell getprop ro.build.version.sdk | tr -d '\r'), $ABI)"
  grep -hE "^(GPU|CAPS)" "$OUT/default.txt" | sort -u
} >"$OUT/caps.txt"
echo "== results in $OUT (caps.txt, default.txt$([[ -f $OUT/no-norm16.txt ]] && echo ', no-norm16.txt'))"
exit "$status"
