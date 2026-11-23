#!/usr/bin/env bash
# Fails when the checked-in shader outputs (compose/shaders/generated) are not
# what scripts/shaders/build.sh makes from the current sources.
#  1. Always (no tools needed): the inputs hash in MANIFEST matches the
#     sources, and the outputs hash matches the generated files (no hand edits).
#  2. With the pinned glslang / SPIRV-Cross installed: a fresh build into a
#     temporary directory is identical to the checked-in files.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
GEN="$ROOT/android/src/main/cpp/video/compose/shaders/generated"
MANIFEST="$GEN/MANIFEST"
fail() { echo "shaders: $*" >&2; echo "shaders: run scripts/shaders/build.sh" >&2; exit 1; }

[[ -f "$MANIFEST" ]] || fail "no $MANIFEST"
want_in="$(sed -n 's/^inputs-sha256 //p' "$MANIFEST")"
want_out="$(sed -n 's/^outputs-sha256 //p' "$MANIFEST")"
have_in="$("$ROOT/scripts/shaders/hash.sh" inputs)"
have_out="$("$ROOT/scripts/shaders/hash.sh" outputs "$GEN")"
[[ "$have_in" == "$want_in" ]] || fail "sources changed since the last build (inputs hash)"
[[ "$have_out" == "$want_out" ]] || fail "generated files were edited (outputs hash)"
echo "shaders: hashes match"

pinned_glslang="$(sed -n 's/^glslang //p' "$MANIFEST")"
pinned_rev="$(sed -n 's/^spirv-cross .* revision //p' "$MANIFEST")"
if command -v glslang >/dev/null && command -v spirv-cross >/dev/null &&
   [[ "$(glslang --version | sed -n 's/^Glslang Version: [0-9]*://p' | head -1)" == "$pinned_glslang" ]] &&
   [[ "$(spirv-cross --revision 2>&1 | sed -n 's/.*Timestamp: *//p' | head -1)" == "$pinned_rev" ]]; then
  tmp="$(mktemp -d "${TMPDIR:-/tmp}/compose-shaders-check.XXXXXX")"
  trap 'rm -rf "$tmp"' EXIT
  "$ROOT/scripts/shaders/build.sh" "$tmp/generated" >/dev/null
  diff -r "$tmp/generated" "$GEN" >/dev/null || {
    diff -r "$tmp/generated" "$GEN" | head -40 >&2
    fail "a fresh build differs from the checked-in files"
  }
  echo "shaders: fresh build identical"
else
  echo "shaders: pinned glslang $pinned_glslang / spirv-cross $pinned_rev not installed; full rebuild check skipped"
fi
