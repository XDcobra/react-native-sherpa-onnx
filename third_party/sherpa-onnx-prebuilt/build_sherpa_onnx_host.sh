#!/usr/bin/env bash
# Build the sherpa-onnx C API libraries (libsherpa-onnx-c-api, libsherpa-onnx-cxx-api, shared) for the
# macOS/Linux host, for the sherpa-dependent host tests (test/cpp, -DSHERPA_ONNX_HOST_LIBDIR=<out>/lib).
#
# Usage:
#   ./build_sherpa_onnx_host.sh <out-dir>
#
# The source is the submodule commit with every file of patches/ applied (prepare_sherpa_source.sh, in a
# scratch copy; the submodule is never modified). Output:
#   <out-dir>/lib/libsherpa-onnx-c-api.{dylib,so}, libsherpa-onnx-cxx-api.{dylib,so}
#   <out-dir>/lib/BUILD_INFO.txt   commit + patch sha256s + platform=host + onnxruntime=<version>,
#                                  checked by test/cpp/CMakeLists.txt at configure time
#   <out-dir>/source, <out-dir>/build   scratch source and build trees (incremental rebuilds)
#
# ONNX Runtime: the version of third_party/onnxruntime_prebuilt/VERSIONS (ONNXRUNTIME_VERSION), the one the
# host tests use (SHERPA_ONNX_HOST_ORT_VERSION), downloaded from the official release into <out-dir>.
# SHERPA_ONNX_HOST_ORT_ROOT=<dir with include/ and lib/> uses a pre-extracted copy instead (then set
# ONNXRUNTIME_VERSION to its version). Requires: git, cmake, a C++ compiler, curl or cmake's downloader.

set -euo pipefail

if [ $# -ne 1 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
  sed -n '2,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  [ $# -eq 1 ] && exit 0 || exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
mkdir -p "$1"
OUT_DIR="$(cd "$1" && pwd)"
SHERPA_SUBMODULE="${SHERPA_ONNX_SOURCE_DIR:-$REPO_ROOT/third_party/sherpa-onnx}"
SRC_DIR="$OUT_DIR/source"
BUILD_DIR="$OUT_DIR/build"
LIB_OUT="$OUT_DIR/lib"

ORT_VERSION="${ONNXRUNTIME_VERSION:-}"
if [ -z "$ORT_VERSION" ]; then
  ORT_VERSION="$(sed -n 's/^ONNXRUNTIME_VERSION=//p' "$REPO_ROOT/third_party/onnxruntime_prebuilt/VERSIONS" | head -1 | tr -d '\r')"
fi
[ -n "$ORT_VERSION" ] || { echo "Error: ONNX Runtime version unknown (ONNXRUNTIME_VERSION in third_party/onnxruntime_prebuilt/VERSIONS)." >&2; exit 1; }

case "$(uname -s)-$(uname -m)" in
  Darwin-arm64) ORT_PKG="onnxruntime-osx-arm64"; LIB_EXT="dylib" ;;
  Darwin-x86_64) ORT_PKG="onnxruntime-osx-x86_64"; LIB_EXT="dylib" ;;
  Linux-x86_64) ORT_PKG="onnxruntime-linux-x64"; LIB_EXT="so" ;;
  Linux-aarch64) ORT_PKG="onnxruntime-linux-aarch64"; LIB_EXT="so" ;;
  *) echo "Error: unsupported host $(uname -s)-$(uname -m)." >&2; exit 1 ;;
esac

[ -f "$SHERPA_SUBMODULE/CMakeLists.txt" ] || { echo "Error: sherpa-onnx source not found at $SHERPA_SUBMODULE (git submodule update --init third_party/sherpa-onnx)." >&2; exit 1; }

source "$SCRIPT_DIR/prepare_sherpa_source.sh"
prepare_sherpa_source "$SHERPA_SUBMODULE" "$SRC_DIR"
# A failed build must not leave the record of an earlier one next to the libraries.
rm -f "$LIB_OUT/BUILD_INFO.txt"

ORT_ROOT="${SHERPA_ONNX_HOST_ORT_ROOT:-}"
if [ -z "$ORT_ROOT" ]; then
  ORT_ROOT="$OUT_DIR/$ORT_PKG-$ORT_VERSION"
  if [ ! -f "$ORT_ROOT/include/onnxruntime_c_api.h" ]; then
    TGZ="$OUT_DIR/$ORT_PKG-$ORT_VERSION.tgz"
    URL="https://github.com/microsoft/onnxruntime/releases/download/v$ORT_VERSION/$ORT_PKG-$ORT_VERSION.tgz"
    [ -f "$TGZ" ] || curl -fL --retry 3 -o "$TGZ" "$URL"
    tar -xzf "$TGZ" -C "$OUT_DIR"
  fi
fi
[ -f "$ORT_ROOT/include/onnxruntime_c_api.h" ] || { echo "Error: no ONNX Runtime (include/onnxruntime_c_api.h) in $ORT_ROOT." >&2; exit 1; }
ls "$ORT_ROOT"/lib/libonnxruntime.* >/dev/null 2>&1 || { echo "Error: no libonnxruntime in $ORT_ROOT/lib." >&2; exit 1; }

export SHERPA_ONNXRUNTIME_INCLUDE_DIR="$ORT_ROOT/include"
export SHERPA_ONNXRUNTIME_LIB_DIR="$ORT_ROOT/lib"

cmake -S "$SRC_DIR" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=ON \
  -DSHERPA_ONNX_ENABLE_C_API=ON \
  -DSHERPA_ONNX_ENABLE_TESTS=OFF \
  -DSHERPA_ONNX_ENABLE_BINARY=OFF \
  -DSHERPA_ONNX_BUILD_C_API_EXAMPLES=OFF \
  -DSHERPA_ONNX_ENABLE_PORTAUDIO=OFF \
  -DSHERPA_ONNX_ENABLE_WEBSOCKET=OFF \
  -DSHERPA_ONNX_ENABLE_PYTHON=OFF \
  -DSHERPA_ONNX_ENABLE_JNI=OFF
cmake --build "$BUILD_DIR" --target sherpa-onnx-c-api sherpa-onnx-cxx-api -j "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

mkdir -p "$LIB_OUT"
for name in sherpa-onnx-c-api sherpa-onnx-cxx-api; do
  src="$BUILD_DIR/lib/lib$name.$LIB_EXT"
  [ -e "$src" ] || { echo "Error: $src was not built." >&2; exit 1; }
  rm -f "$LIB_OUT/lib$name.$LIB_EXT"
  cp -fL "$src" "$LIB_OUT/"
done

write_sherpa_build_info "$LIB_OUT/BUILD_INFO.txt" "platform=host" "onnxruntime=$ORT_VERSION"
echo "Build complete: $LIB_OUT"
cat "$LIB_OUT/BUILD_INFO.txt"
