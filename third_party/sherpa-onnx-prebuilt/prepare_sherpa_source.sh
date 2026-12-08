#!/usr/bin/env bash
# Prepare the sherpa-onnx source a prebuilt is built from: a scratch clone of the
# submodule commit with every file of patches/ applied on top. The submodule checkout
# itself is never modified.
#
# Usage (sourced by build_sherpa_onnx.sh and build_sherpa_onnx_ios.sh):
#   prepare_sherpa_source <submodule-dir> <work-dir>
#
# Patches are applied in file-name order (patches/README.md). A patch that does not
# apply stops the build: the submodule moved past what the patch expects, or upstream
# already contains it (delete the patch file then).

prepare_sherpa_source() {
  local src="$1" work="$2"
  local patch_dir
  patch_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/patches"
  local sha
  sha="$(git -C "$src" rev-parse HEAD)" || { echo "Error: $src is not a git checkout of sherpa-onnx." >&2; return 1; }

  if [ ! -d "$work/.git" ]; then
    rm -rf "$work"
    mkdir -p "$(dirname "$work")"
    git clone -q --no-checkout "$src" "$work" || return 1
  fi
  # Re-create the source tree at the submodule commit; build directories (untracked,
  # named build*) stay for incremental rebuilds, files a patch added are removed.
  git -C "$work" fetch -q "$src" "$sha" 2>/dev/null || true
  git -C "$work" checkout -q -f --detach "$sha" || { echo "Error: cannot check out $sha in $work" >&2; return 1; }
  git -C "$work" reset -q --hard "$sha"
  git -C "$work" clean -fdq -e 'build*' -e '*.zip'

  local applied=""
  local p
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
    echo "Applied patch: $(basename "$p")"
  done
  echo "sherpa-onnx source: $work (submodule commit $sha;${applied:- no patches})"
}
