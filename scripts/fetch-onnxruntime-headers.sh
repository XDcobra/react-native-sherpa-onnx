#!/usr/bin/env bash
# Fetch only include/ of the pinned third_party/onnxruntime submodule commit
# (shallow, blobless, sparse), for packing the npm package without checking
# out the whole ONNX Runtime tree. The iOS pod compiles against these headers.
#
# Usage: scripts/fetch-onnxruntime-headers.sh [dest]   (default: third_party/onnxruntime)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-$ROOT/third_party/onnxruntime}"
HEADER="include/onnxruntime/core/session/onnxruntime_cxx_api.h"

if [ -f "$DEST/$HEADER" ]; then
  echo "ONNX Runtime headers already present in $DEST"
  exit 0
fi

SHA="$(git -C "$ROOT" rev-parse HEAD:third_party/onnxruntime)"
URL="$(git -C "$ROOT" config -f .gitmodules submodule.third_party/onnxruntime.url)"
echo "Fetching include/ of $URL @ $SHA"

mkdir -p "$DEST"
cd "$DEST"
git init -q
git remote add origin "$URL" 2>/dev/null || git remote set-url origin "$URL"
git sparse-checkout set --no-cone /include/
git fetch -q --depth 1 --filter=blob:none origin "$SHA"
git checkout -q FETCH_HEAD
test -f "$HEADER"
echo "ONNX Runtime headers: $DEST/include"
