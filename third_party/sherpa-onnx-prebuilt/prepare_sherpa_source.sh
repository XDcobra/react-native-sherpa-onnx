#!/usr/bin/env bash
# Prepare the sherpa-onnx source a prebuilt is built from: a scratch clone of the
# submodule commit with every file of patches/ applied on top. The submodule checkout
# itself is never modified.
#
# Usage (sourced by build_sherpa_onnx.sh, build_sherpa_onnx_ios.sh and build_sherpa_onnx_host.sh):
#   prepare_sherpa_source <submodule-dir> <work-dir>
#
# The commit built must be the one this SDK commit records for third_party/sherpa-onnx
# (git rev-parse HEAD:third_party/sherpa-onnx); any other commit stops the build. Patches
# are applied in file-name order (patches/README.md). A patch that does not apply stops
# the build: the submodule moved past what the patch expects, or upstream already
# contains it (delete the patch file then).
#
# prepare_sherpa_source also adds add_compile_definitions(SHERPA_ONNX_THROW_ON_FATAL) (patches/0003) to the
# scratch copy's CMakeLists.txt, so every target defines it; BUILD_INFO records it as defines=.
#
# After a successful prepare, write_sherpa_build_info <file> [key=value ...] records the
# commit and the applied patches (name and sha256) in <file>, which the Gradle build and
# scripts/setup-ios-framework.sh verify before they use the prebuilt. The host build
# (build_sherpa_onnx_host.sh, for the host tests of test/cpp) writes the same record; it is
# verified by test/cpp/cmake/verify_sherpa_host_lib.cmake at configure time and as a ctest fixture.

prepare_sherpa_source() {
  local src="$1" work="$2"
  local patch_dir
  patch_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/patches"
  local sha repo_root recorded
  sha="$(git -C "$src" rev-parse HEAD)" || { echo "Error: $src is not a git checkout of sherpa-onnx." >&2; return 1; }
  repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
  recorded="$(git -C "$repo_root" rev-parse HEAD:third_party/sherpa-onnx 2>/dev/null)" || {
    echo "Error: cannot read the sherpa-onnx commit recorded by this SDK checkout (git rev-parse HEAD:third_party/sherpa-onnx in $repo_root)." >&2
    return 1
  }
  if [ "$sha" != "$recorded" ]; then
    echo "Error: $src is at sherpa-onnx $sha, but this SDK commit records $recorded." >&2
    echo "  Run: git submodule update --init third_party/sherpa-onnx   (or point SHERPA_ONNX_SOURCE_DIR at a checkout of $recorded)" >&2
    return 1
  fi
  if [ -n "$(git -C "$src" status --porcelain --untracked-files=no 2>/dev/null)" ]; then
    echo "Warning: $src has uncommitted changes; they are not built (only commit $sha plus patches/ is)." >&2
  fi

  if [ ! -d "$work/.git" ]; then
    rm -rf "$work"
    mkdir -p "$(dirname "$work")"
    git clone -q --no-checkout "$src" "$work" || return 1
  fi
  # An unchanged scratch tree (same commit, same patch files, completed earlier) is kept as it is:
  # re-applying the patches would rewrite the patched files and force a recompile of everything that
  # includes them on every incremental build.
  local key_file="$work/.git/sherpa-prepared-state" key p
  key="$sha"
  for p in "$patch_dir"/*.patch; do
    [ -f "$p" ] && key="$key $(basename "$p"):$(shasum -a 256 "$p" | cut -d' ' -f1)"
  done
  key="$key define:SHERPA_ONNX_THROW_ON_FATAL"
  SHERPA_PREPARED_COMMIT="$sha"
  SHERPA_PREPARED_PATCHES=""
  SHERPA_BUILD_DEFINES="SHERPA_ONNX_THROW_ON_FATAL"
  for p in "$patch_dir"/*.patch; do
    [ -f "$p" ] && SHERPA_PREPARED_PATCHES="$SHERPA_PREPARED_PATCHES $p"
  done
  if [ -f "$key_file" ] && [ "$(cat "$key_file")" = "$key" ] \
     && grep -q '^add_compile_definitions(SHERPA_ONNX_THROW_ON_FATAL)' "$work/CMakeLists.txt"; then
    echo "sherpa-onnx source: $work (unchanged: submodule commit $sha plus the patches of patches/)"
    return 0
  fi
  rm -f "$key_file"
  SHERPA_PREPARED_PATCHES=""

  # Re-create the source tree at the submodule commit; build directories (untracked,
  # named build*) stay for incremental rebuilds, files a patch added are removed.
  git -C "$work" fetch -q "$src" "$sha" 2>/dev/null || true
  git -C "$work" checkout -q -f --detach "$sha" || { echo "Error: cannot check out $sha in $work" >&2; return 1; }
  git -C "$work" reset -q --hard "$sha"
  git -C "$work" clean -fdq -e 'build*' -e '*.zip'

  local applied=""
  for p in "$patch_dir"/*.patch; do
    [ -f "$p" ] || continue
    if ! git -C "$work" apply --check "$p" 2>/dev/null; then
      echo "Error: patch does not apply to sherpa-onnx $sha: $(basename "$p")" >&2
      git -C "$work" apply --check "$p" >&2 || true
      echo "  Rebase the patch onto the submodule commit, or delete it if upstream contains it (patches/README.md)." >&2
      return 1
    fi
    git -C "$work" apply "$p" || return 1
    applied="$applied $(basename "$p")"
    SHERPA_PREPARED_PATCHES="$SHERPA_PREPARED_PATCHES $p"
    echo "Applied patch: $(basename "$p")"
  done
  echo "sherpa-onnx source: $work (submodule commit $sha;${applied:- no patches})"

  # Every prebuilt of the SDK is built with SHERPA_ONNX_THROW_ON_FATAL (patch 0003): a fatal
  # model or QNN error then throws std::runtime_error instead of ending the process with _Exit.
  # The define is added to the scratch copy's top-level CMakeLists.txt, so it reaches every
  # target, platform and generator (the environment's CXXFLAGS are not honoured by the toolchains).
  grep -q '^add_compile_definitions(SHERPA_ONNX_THROW_ON_FATAL)' "$work/CMakeLists.txt" || \
  perl -0pi -e 's/^(project\(.*?\)[^\n]*\n)/$1add_compile_definitions(SHERPA_ONNX_THROW_ON_FATAL)\n/m' "$work/CMakeLists.txt"
  grep -q '^add_compile_definitions(SHERPA_ONNX_THROW_ON_FATAL)' "$work/CMakeLists.txt" \
    || { echo "Error: could not add SHERPA_ONNX_THROW_ON_FATAL to $work/CMakeLists.txt" >&2; return 1; }
  SHERPA_BUILD_DEFINES="SHERPA_ONNX_THROW_ON_FATAL"
  echo "$key" > "$key_file"
}

# write_sherpa_build_info <file> [key=value ...]
# Records the commit and the patches of the last prepare_sherpa_source in <file>.
write_sherpa_build_info() {
  local out="$1"; shift
  local p
  {
    echo "# sherpa-onnx prebuilt built by third_party/sherpa-onnx-prebuilt (verified by the SDK build; see docs/internal/PREBUILT_RESOLUTION.md)"
    echo "sherpa_onnx_commit=$SHERPA_PREPARED_COMMIT"
    echo "defines=${SHERPA_BUILD_DEFINES:-}"
    local kv
    for kv in "$@"; do echo "$kv"; done
    for p in $SHERPA_PREPARED_PATCHES; do
      echo "patch=$(basename "$p") sha256=$(shasum -a 256 "$p" | cut -d' ' -f1)"
    done
  } > "$out"
}
