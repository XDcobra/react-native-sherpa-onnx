#!/usr/bin/env bash
# Fail unless the given sherpa-onnx libraries were built with SHERPA_ONNX_THROW_ON_FATAL.
#
# Usage: verify-sherpa-throw-on-fatal.sh <library>...
#
# With the define, SHERPA_ONNX_EXIT throws std::runtime_error("sherpa-onnx: fatal error (code ...")
# (patches/0003); without it the string is not in the binary and a fatal model or QNN error ends the
# process. Pass the libraries that contain the engine code (libsherpa-onnx-c-api, libsherpa-onnx-jni,
# or the static SherpaOnnxC binary), not the thin libsherpa-onnx-cxx-api wrapper.
set -euo pipefail

status=0
for lib in "$@"; do
  if [ ! -f "$lib" ]; then echo "::error::missing library: $lib"; status=1; continue; fi
  if grep -aq 'sherpa-onnx: fatal error (code ' "$lib"; then
    echo "ok: $lib: built with SHERPA_ONNX_THROW_ON_FATAL"
  else
    echo "::error::$lib was built without SHERPA_ONNX_THROW_ON_FATAL (string 'sherpa-onnx: fatal error (code ' missing): a fatal model or QNN error would end the app process"
    status=1
  fi
done
exit "$status"
