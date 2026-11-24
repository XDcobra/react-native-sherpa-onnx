#!/usr/bin/env bash
# Runs the compositor golden tests on Metal inside the booted iOS simulator:
# builds the same suite as ctest's compose_metal_golden_test (plus googletest)
# for arm64-apple-ios-simulator with xcrun clang and runs it with
# `xcrun simctl spawn booted`. Boots nothing and creates no simulator: boot an
# existing one first (Simulator.app or `xcrun simctl boot <udid>`).
#
# Usage: scripts/compose/run_metal_goldens_ios_sim.sh [out-dir]
#   out-dir default: /Volumes/SSD/tmp/gpu-g2/ios-sim
# Env: GOOGLETEST_SOURCE_DIR (default: test/cpp/build/_deps/googletest-src).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
OUT="${1:-/Volumes/SSD/tmp/gpu-g2/ios-sim}"
GTEST="${GOOGLETEST_SOURCE_DIR:-$ROOT/test/cpp/build/_deps/googletest-src}"
[[ -f "$GTEST/googletest/src/gtest-all.cc" ]] || {
  echo "no googletest at $GTEST (configure test/cpp first, or set GOOGLETEST_SOURCE_DIR)" >&2
  exit 2
}
xcrun simctl list devices booted | grep -q "(Booted)" || {
  echo "no booted simulator; boot an existing one first" >&2
  exit 2
}

SDK="$(xcrun --sdk iphonesimulator --show-sdk-path)"
TARGET=arm64-apple-ios15.1-simulator
V="$ROOT/android/src/main/cpp/video"
T="$ROOT/test/cpp/compose"
mkdir -p "$OUT/obj"
FLAGS=(-target "$TARGET" -isysroot "$SDK" -O2 -std=c++17
  -I"$V" -I"$T" -I"$ROOT/ios/videobuffer/compose"
  -I"$GTEST/googletest/include" -I"$GTEST/googletest")
SRCS=(
  "$T/golden/compose_golden_test.cpp" "$T/reference_renderer.cpp"
  "$V/compose/ColorMath.cpp" "$V/compose/ColorStage.cpp" "$V/compose/Scene.cpp"
  "$V/compose/SceneBuilder.cpp" "$V/compose/CanvasFormat.cpp" "$V/compose/ShaderUniforms.cpp"
  "$V/compose/Renderer.cpp" "$V/core/Timeline.cpp" "$V/encode/ExportPlan.cpp"
  "$GTEST/googletest/src/gtest-all.cc" "$GTEST/googletest/src/gtest_main.cc"
)
MM=("$T/golden/golden_metal_main.mm" "$ROOT/ios/videobuffer/compose/MetalGpuDevice.mm")
for s in "${SRCS[@]}"; do
  xcrun clang++ "${FLAGS[@]}" -c "$s" -o "$OUT/obj/$(basename "$s").o"
done
for s in "${MM[@]}"; do
  xcrun clang++ "${FLAGS[@]}" -fobjc-arc -c "$s" -o "$OUT/obj/$(basename "$s").o"
done
xcrun clang++ -target "$TARGET" -isysroot "$SDK" "$OUT"/obj/*.o \
  -framework Metal -framework CoreVideo -framework Foundation -o "$OUT/compose_metal_golden_sim"
echo "== run in $(xcrun simctl list devices booted | grep "(Booted)" | head -1 | sed 's/^ *//')"
xcrun simctl spawn booted "$OUT/compose_metal_golden_sim" | tee "$OUT/results.txt"
