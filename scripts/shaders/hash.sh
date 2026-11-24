#!/usr/bin/env bash
# SHA-256 over the shader build's inputs or outputs (paths and contents), for
# shaders/generated/MANIFEST. Needs no shader tools.
#   hash.sh inputs         sources, includes, the hand-written stage, the build scripts
#   hash.sh outputs <dir>  every generated file under <dir> except MANIFEST
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SRC_REL="android/src/main/cpp/video/compose/shaders"

sha() {
  if command -v sha256sum >/dev/null; then sha256sum | cut -d' ' -f1; else shasum -a 256 | cut -d' ' -f1; fi
}

emit() {  # emit <base dir> <relative paths...>
  local base="$1"; shift
  local f
  for f in "$@"; do
    printf '%s\n' "$f"
    cat "$base/$f"
  done
}

case "${1:-}" in
  inputs)
    cd "$ROOT"
    files="$( { ls "$SRC_REL"/*.vert "$SRC_REL"/*.frag "$SRC_REL"/*.glsl "$SRC_REL"/external/*;
                echo scripts/shaders/build.sh; echo scripts/shaders/hash.sh;
                echo scripts/shaders/tools.sh; } | LC_ALL=C sort )"
    # shellcheck disable=SC2086
    emit "$ROOT" $files | sha
    ;;
  outputs)
    dir="${2:?output dir}"
    cd "$dir"
    files="$(find . -type f ! -name MANIFEST | sed 's|^\./||' | LC_ALL=C sort)"
    # shellcheck disable=SC2086
    emit "$(pwd)" $files | sha
    ;;
  *)
    echo "usage: hash.sh inputs | outputs <dir>" >&2
    exit 2
    ;;
esac
