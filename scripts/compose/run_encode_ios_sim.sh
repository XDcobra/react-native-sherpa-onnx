#!/usr/bin/env bash
# Runs the G4 encode test (test/cpp/compose/golden/encode_vt_metal_test.mm:
# VideoToolbox decode -> Metal -> VideoToolbox pool / readback encode) inside
# the booted iOS simulator. Built without FFmpeg, so the simulator run checks
# packet counts and pts in process; the files and their pixels are judged on
# the macOS host (ctest compose_encode_metal_test), since the simulator's
# H.264 decoder returns wrong chroma (G0).
# Boots nothing and creates no simulator: boot an existing one first.
#
# Usage: scripts/compose/run_encode_ios_sim.sh [out-dir]
#   out-dir default: /Volumes/SSD/tmp/gpu-g4/ios-sim
# Env: GOOGLETEST_SOURCE_DIR (default: test/cpp/build/_deps/googletest-src).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
OUT="${1:-/Volumes/SSD/tmp/gpu-g4/ios-sim}"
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
I="$ROOT/ios/videobuffer"
rm -rf "$OUT/obj" "$OUT/out" && mkdir -p "$OUT/obj" "$OUT/out"
FLAGS=(-target "$TARGET" -isysroot "$SDK" -O2 -std=c++17
  -I"$V" -I"$T" -I"$T/golden" -I"$I/compose" -I"$I" -I"$ROOT/android/src/main/cpp"
  -I"$GTEST/googletest/include" -I"$GTEST/googletest")
SRCS=(
  "$V/compose/ColorMath.cpp" "$V/compose/ColorStage.cpp" "$V/compose/CubeLut.cpp" "$V/compose/LutTextures.cpp" "$V/compose/Scene.cpp"
  "$V/compose/CanvasFormat.cpp" "$V/compose/ShaderUniforms.cpp" "$V/compose/Renderer.cpp"
  "$V/compose/ExternalColour.cpp" "$V/compose/GpuDecodeSession.cpp" "$V/compose/FrameUpload.cpp"
  "$V/compose/EncodePipeline.cpp" "$V/compose/ReadbackSink.cpp" "$V/compose/EncoderColour.cpp"
  "$V/encode/EncoderInputMode.cpp" "$V/core/Timeline.cpp" "$V/core/AlignedBuffer.cpp"
  "$V/demux/BitstreamUtil.cpp" "$V/demux/StreamHdr.cpp"
  "$GTEST/googletest/src/gtest-all.cc" "$GTEST/googletest/src/gtest_main.cc"
)
ARC=("$T/golden/encode_vt_metal_test.mm" "$I/compose/MetalGpuDevice.mm"
  "$I/compose/PixelBufferFrames.mm" "$I/compose/PixelBufferSink.mm")
for s in "${SRCS[@]}"; do
  xcrun clang++ "${FLAGS[@]}" -c "$s" -o "$OUT/obj/$(basename "$s").o"
done
for s in "${ARC[@]}"; do
  xcrun clang++ "${FLAGS[@]}" -fobjc-arc -c "$s" -o "$OUT/obj/$(basename "$s").o"
done
for s in "$I/VideoToolboxDecoder.mm" "$I/VideoToolboxEncoder.mm"; do
  xcrun clang++ "${FLAGS[@]}" -c "$s" -o "$OUT/obj/$(basename "$s").o"
done
xcrun clang++ -target "$TARGET" -isysroot "$SDK" "$OUT"/obj/*.o \
  -framework Metal -framework CoreVideo -framework Foundation -framework AVFoundation \
  -framework CoreMedia -framework VideoToolbox -o "$OUT/compose_encode_sim"
echo "== run in $(xcrun simctl list devices booted | grep "(Booted)" | head -1 | sed 's/^ *//')"
SIMCTL_CHILD_GOLDEN_FIXTURES="$ROOT/test/fixtures/videobuffer" SIMCTL_CHILD_ENCODE_OUT="$OUT/out" \
  xcrun simctl spawn booted "$OUT/compose_encode_sim" | tee "$OUT/results.txt"
