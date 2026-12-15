#!/usr/bin/env bash
# Builds EVERY target of test/cpp/CMakeLists.txt (not one target per workflow) and runs ctest, so a
# target that stopped compiling (a missing include dir, a renamed constant) fails here instead of
# staying unnoticed until somebody builds that one target.
#
# Configuration comes from the environment (nothing machine specific is stored in the repo):
#   HOST_BUILD_DIR                 build directory (default: ${TMPDIR:-/tmp}/sherpa-host-tests-build)
#   SHERPA_ONNX_HOST_LIBDIR        directory with the sherpa-onnx host libraries (optional; without
#                                  it the targets that need them are not configured)
#   SHERPA_ONNX_HOST_ORT_ROOT      pre-extracted ONNX Runtime root with include/ and lib/ (optional)
#   GOOGLETEST_SOURCE_DIR          existing googletest source tree (optional; else fetched)
#   HOST_CMAKE_ARGS                extra arguments for the cmake configure step (e.g.
#                                  "-DSHERPA_ONNX_HOST_ENABLE_LEXBOR=OFF"), word-split
#   HOST_JOBS                      parallel jobs (default: 6)
#   SHERPA_ONNX_HOST_CHECK_PACKED_TIMING=1  enforce the packed JNI time budget on an idle host
#   HOST_SKIP_CTEST=1              build only
#   HOST_CTEST_ARGS                extra arguments for ctest, word-split
# The exit status is non-zero when any target fails to build or any test fails.
set -u

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
src="$here/../../test/cpp"
build="${HOST_BUILD_DIR:-${TMPDIR:-/tmp}/sherpa-host-tests-build}"
jobs="${HOST_JOBS:-6}"

args=()
[ -n "${SHERPA_ONNX_HOST_LIBDIR:-}" ] && args+=("-DSHERPA_ONNX_HOST_LIBDIR=$SHERPA_ONNX_HOST_LIBDIR")
[ -n "${SHERPA_ONNX_HOST_ORT_ROOT:-}" ] && args+=("-DSHERPA_ONNX_HOST_ORT_ROOT=$SHERPA_ONNX_HOST_ORT_ROOT")
[ -n "${GOOGLETEST_SOURCE_DIR:-}" ] && args+=("-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$GOOGLETEST_SOURCE_DIR")
# shellcheck disable=SC2206
[ -n "${HOST_CMAKE_ARGS:-}" ] && args+=(${HOST_CMAKE_ARGS})

mkdir -p "$build" || exit 2
cmake -S "$src" -B "$build" "${args[@]}" || { echo "host tests: configure failed" >&2; exit 2; }

log="$build/build-all.log"
# -k: keep going, so one run lists every target that does not compile.
cmake --build "$build" -j "$jobs" -- -k >"$log" 2>&1
build_rc=$?
if [ $build_rc -ne 0 ]; then
  echo "host tests: build failed (full log: $log). Failing targets:" >&2
  grep -E "^(make|gmake|ninja)\[?[0-9]*\]?: \*\*\* \[CMakeFiles/[^/]+\.dir/" "$log" |
    sed -E 's#.*CMakeFiles/([^/]+)\.dir/.*#  \1#' | sort -u >&2
  grep -E "error:|Error " "$log" | head -40 >&2
fi

test_rc=0
if [ "${HOST_SKIP_CTEST:-0}" != "1" ] && [ $build_rc -eq 0 ]; then
  # shellcheck disable=SC2086
  (cd "$build" && ctest --output-on-failure -j "$jobs" ${HOST_CTEST_ARGS:-}) || test_rc=$?
fi

[ $build_rc -ne 0 ] && exit 1
[ $test_rc -ne 0 ] && exit 3
exit 0
