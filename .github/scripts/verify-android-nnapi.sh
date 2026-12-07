#!/usr/bin/env bash
# Fail unless the given sherpa-onnx Android libraries were built with the NNAPI path.
#
# Usage: verify-android-nnapi.sh <lib.so>...
#
# sherpa-onnx compiles its NNAPI code only when "nnapi_provider_factory.h" is found at
# the top of the ONNX Runtime include directory (session.cc: __has_include). Without it
# the build still succeeds, and the engines log "This onnxruntime has no NNAPI support.
# Fallback to cpu!" and run on cpu. The difference is visible in the binary: a library
# with the path contains "Use nnapi", one without contains "no NNAPI support".
set -euo pipefail

status=0
for lib in "$@"; do
  if [ ! -f "$lib" ]; then echo "::error::missing library: $lib"; status=1; continue; fi
  lib_status=0
  if ! grep -aq 'Use nnapi' "$lib"; then
    echo "::error::$lib has no NNAPI path (string 'Use nnapi' missing): nnapi_provider_factory.h was not found at the top of the ONNX Runtime headers"
    status=1; lib_status=1
  fi
  if grep -aq 'no NNAPI support' "$lib"; then
    echo "::error::$lib was built without NNAPI (string 'no NNAPI support' present)"
    status=1; lib_status=1
  fi
  if [ "$lib_status" = 0 ]; then echo "ok: $lib: NNAPI path compiled in"; fi
done
exit "$status"
