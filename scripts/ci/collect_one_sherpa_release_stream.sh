#!/usr/bin/env bash
# Fetch one GitHub release from k2-fsa/sherpa-onnx (or --github-repo), refresh tree listings,
# aggregate structure + expected CSV, optionally run update_model_license_csv.sh (in this directory).
# Paths are relative to repository root (--repo-root).
#
# Tree-cache skip policy: skip download only when tree-cache/<safe>.txt exists AND the stored
# updated_at matches the GitHub release asset (from test/fixtures *-structure.txt "# updated_at:"
# lines, persisted across CI runs). Re-uploads change updated_at and trigger a refresh. Assets
# without a stored updated_at are always re-downloaded. Signature collection also requires
# a current per-asset signature for that updated_at.
# Failed assets are listed in the stream's tree-cache/failures.txt and the CI step summary.
#
# Env: ASSET_LIMIT (0 = no limit), GITHUB_TOKEN / GH_TOKEN,
#      COLLECT_JOBS — concurrent asset workers (default 4),
#      COLLECT_MIN_FREE_KIB — optional disk floor (requires COLLECT_JOBS=1),
#      COLLECT_EXTRACT_TMPDIR — optional existing directory for model extraction,
#      COLLECT_RELEASE_ASSETS — optional snapshot from collect_release_assets.sh,
#      PART_INDEX / PART_COUNT — zero-based partition of the selected assets,
#      COLLECT_METADATA_ONLY=true — update CSVs from the published structure,
#      COLLECT_DEFER_LICENSES=true — write expected CSVs before license lookups.
set -euo pipefail

GITHUB_REPO="k2-fsa/sherpa-onnx"
REPO_ROOT=""
RELEASE_TAG=""
STRUCTURE_FILE=""
EXPECTED_CSV=""
SECONDARY_EXPECTED_CSV=""
TREE_CACHE_DIR=""
LICENSE_CSV=""
STREAM_ID=""
SIGNATURES_FILE=""

usage() {
  echo "Usage: $0 --repo-root <dir> --release-tag <tag> --structure-file <rel> --expected-csv <rel> \\"
  echo "         --tree-cache-dir <rel> [--secondary-expected-csv <rel>] [--github-repo owner/name] [--license-csv <rel>] [--stream-id <id>] [--signatures-file <rel>]"
  exit 1
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --repo-root) REPO_ROOT="$2"; shift 2 ;;
    --github-repo) GITHUB_REPO="$2"; shift 2 ;;
    --release-tag) RELEASE_TAG="$2"; shift 2 ;;
    --structure-file) STRUCTURE_FILE="$2"; shift 2 ;;
    --expected-csv) EXPECTED_CSV="$2"; shift 2 ;;
    --secondary-expected-csv) SECONDARY_EXPECTED_CSV="$2"; shift 2 ;;
    --tree-cache-dir) TREE_CACHE_DIR="$2"; shift 2 ;;
    --license-csv) LICENSE_CSV="$2"; shift 2 ;;
    --stream-id) STREAM_ID="$2"; shift 2 ;;
    --signatures-file) SIGNATURES_FILE="$2"; shift 2 ;;
    *) echo "Unknown option: $1"; usage ;;
  esac
done

[[ -n "$REPO_ROOT" && -n "$RELEASE_TAG" && -n "$STRUCTURE_FILE" && -n "$EXPECTED_CSV" && -n "$TREE_CACHE_DIR" ]] || usage

RELEASE_ASSETS="${COLLECT_RELEASE_ASSETS:-}"
if [[ -n "$RELEASE_ASSETS" && "$RELEASE_ASSETS" != /* ]]; then
  RELEASE_ASSETS="$(pwd)/$RELEASE_ASSETS"
fi
REPO_ROOT="$(cd "$REPO_ROOT" && pwd)"
cd "$REPO_ROOT"

CI_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

_abs_tree="$REPO_ROOT/$TREE_CACHE_DIR"
_abs_structure="$REPO_ROOT/$STRUCTURE_FILE"
_abs_expected="$REPO_ROOT/$EXPECTED_CSV"
_abs_secondary_expected=""
if [[ -n "$SECONDARY_EXPECTED_CSV" ]]; then
  _abs_secondary_expected="$REPO_ROOT/$SECONDARY_EXPECTED_CSV"
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/sherpa-collect.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
ASSET_LIST="$WORK/asset-list.txt"
FAILURES_FILE="$WORK/failures.txt"
PREVIOUS_STRUCTURES="$WORK/previous-structures.txt"
: > "$FAILURES_FILE"
: > "$PREVIOUS_STRUCTURES"

_GH_TOKEN="${GITHUB_TOKEN:-${GH_TOKEN:-}}"
_ASSET_LIMIT="${ASSET_LIMIT:-0}"
_MIN_FREE_KIB="${COLLECT_MIN_FREE_KIB:-0}"
_SIGNATURE_SCRIPT="$CI_DIR/onnx_signature.py"
_FATAL_ASSET_EXIT=42 # Matches FATAL_ASSET_EXIT in onnx_signature.py.
[[ "$_ASSET_LIMIT" =~ ^[0-9]+$ && "$_MIN_FREE_KIB" =~ ^[0-9]+$ ]] || exit 1
PART_INDEX="${PART_INDEX:-0}"
PART_COUNT="${PART_COUNT:-1}"
if ! [[ "$PART_INDEX" =~ ^(0|[1-9][0-9]*)$ && "$PART_COUNT" =~ ^[1-9][0-9]*$ ]] ||
  (( PART_INDEX >= PART_COUNT )); then
  echo "::error::Invalid asset partition $PART_INDEX of $PART_COUNT" >&2
  exit 1
fi

echo "=== collect_one_sherpa_release_stream: tag=$RELEASE_TAG tree-cache=$TREE_CACHE_DIR ==="

CURL_ARGS=(-fsSL --retry 3 --connect-timeout 30 --speed-limit 1024 --speed-time 120)
if [[ -z "$RELEASE_ASSETS" ]]; then
  RELEASE_ASSETS="$WORK/release-assets.txt"
  bash "$CI_DIR/collect_release_assets.sh" "$GITHUB_REPO" "$RELEASE_TAG" > "$RELEASE_ASSETS"
fi
jq -Rnr --argjson limit "$_ASSET_LIMIT" --argjson index "$PART_INDEX" --argjson count "$PART_COUNT" '
  [inputs] | if $limit == 0 then . else .[:$limit] end
  | to_entries[] | select(.key % $count == $index) | .value
' < "$RELEASE_ASSETS" > "$ASSET_LIST"
echo "  Asset list: $(wc -l < "$ASSET_LIST" | tr -d ' ') assets (limit $_ASSET_LIMIT)"

mkdir -p "$_abs_tree"

if [[ -f "$_abs_structure" ]]; then
  cur=""
  safe=""
  while IFS= read -r line || [[ -n "$line" ]]; do
    line="${line%$'\r'}"
    if [[ "$line" =~ ^#\ Asset:\ (.+)$ ]]; then
      cur="${BASH_REMATCH[1]}"
      printf '%s\n' "$cur" >> "$PREVIOUS_STRUCTURES"
      safe="${cur//\//-}"
      safe="${safe//\\/-}"
      : > "${_abs_tree}/${safe}.txt"
      rm -f "${_abs_tree}/${safe}.updated_at"
    elif [[ "$line" =~ ^#\ updated_at:\ (.+)$ ]] && [[ -n "$safe" ]]; then
      printf '%s' "${BASH_REMATCH[1]}" > "${_abs_tree}/${safe}.updated_at"
    elif [[ -n "$cur" ]]; then
      printf '%s\n' "$line" >> "${_abs_tree}/${safe}.txt"
    fi
  done < "$_abs_structure"
  echo "  Parsed existing structure into ${_abs_tree}"
else
  echo "  No existing structure file; tree-cache will be filled from downloads only"
fi

write_release_metadata() {
  if [[ ! -s "$ASSET_LIST" ]]; then
    echo "  No assets; skipping expected CSV and license update"
    return 0
  fi

  mkdir -p "$(dirname "$_abs_expected")"
  if [[ ! -f "$_abs_expected" ]]; then
    echo "asset_name,model_type" > "$_abs_expected"
  fi
  tmp="$(mktemp)"
  echo "asset_name,model_type" > "$tmp"
  while IFS='|' read -r asset _; do
    [[ -z "$asset" ]] && continue
    asset="${asset%$'\r'}"
    esc="${asset//./\\.}"
    line="$(grep -E "^(\"${esc}\"|${esc})," "$_abs_expected" 2>/dev/null | head -1 || true)"
    if [[ -n "$line" ]]; then
      echo "$line" >> "$tmp"
    else
      echo "${asset}," >> "$tmp"
    fi
  done < "$ASSET_LIST"
  mv "$tmp" "$_abs_expected"
  echo "  Expected CSV rows: $(($(wc -l < "$_abs_expected" | tr -d ' ') - 1)) data (+ header)"

  if [[ -n "$_abs_secondary_expected" ]]; then
    mkdir -p "$(dirname "$_abs_secondary_expected")"
    if [[ ! -f "$_abs_secondary_expected" ]]; then
      echo "asset_name,model_type" > "$_abs_secondary_expected"
    fi
    tmp_secondary="$(mktemp)"
    echo "asset_name,model_type" > "$tmp_secondary"
    while IFS='|' read -r asset _; do
      [[ -z "$asset" ]] && continue
      asset="${asset%$'\r'}"
      esc="${asset//./\\.}"
      line="$(grep -E "^(\"${esc}\"|${esc})," "$_abs_secondary_expected" 2>/dev/null | head -1 || true)"
      if [[ -n "$line" ]]; then
        echo "$line" >> "$tmp_secondary"
      else
        echo "${asset}," >> "$tmp_secondary"
      fi
    done < "$ASSET_LIST"
    mv "$tmp_secondary" "$_abs_secondary_expected"
    echo "  Secondary expected CSV rows: $(($(wc -l < "$_abs_secondary_expected" | tr -d ' ') - 1)) data (+ header)"
  fi

  if [[ -n "$LICENSE_CSV" && "${COLLECT_DEFER_LICENSES:-false}" != true ]]; then
    _abs_license="$REPO_ROOT/$LICENSE_CSV"
    echo "  License CSV: $LICENSE_CSV"
    if [[ "${COLLECT_METADATA_ONLY:-false}" == true ]]; then
      while IFS='|' read -r name url timestamp _; do
        safe="${name//\//-}"
        safe="${safe//\\/-}"
        meta_file="$_abs_tree/$safe.updated_at"
        if [[ -f "$meta_file" && -f "$_abs_tree/$safe.txt" && "$(< "$meta_file")" == "$timestamp" ]]; then
          printf '%s|%s|%s\n' "$name" "$url" "$timestamp"
        fi
      done < "$ASSET_LIST" > "$WORK/license-assets.txt"
    else
      cut -d '|' -f 1-3 "$ASSET_LIST" > "$WORK/license-assets.txt"
    fi
    _lic_args=(
      --asset-list "$WORK/license-assets.txt"
      --tree-cache-dir "$_abs_tree"
      --csv "$_abs_license"
    )
    if [[ -n "$STREAM_ID" ]]; then
      _lic_args+=(--stream-id "$STREAM_ID")
    fi
    bash "$CI_DIR/update_model_license_csv.sh" "${_lic_args[@]}"
  fi
}

if [[ "${COLLECT_METADATA_ONLY:-false}" == true ]]; then
  write_release_metadata
  exit 0
fi

mkdir -p "$WORK/dl" "$WORK/x"

_COLLECT_JOBS="${COLLECT_JOBS:-4}"
if ! [[ "$_COLLECT_JOBS" =~ ^[1-9][0-9]*$ ]]; then
  echo "::warning::COLLECT_JOBS='$_COLLECT_JOBS' is not a positive integer; using 4" >&2
  _COLLECT_JOBS=4
fi
if (( _MIN_FREE_KIB > 0 && _COLLECT_JOBS != 1 )); then
  echo "::error::COLLECT_MIN_FREE_KIB requires COLLECT_JOBS=1" >&2
  exit 1
fi
echo "  Parallel asset workers: ${_COLLECT_JOBS}"

_big_asset_bytes=1000000000
if [[ -n "$SIGNATURES_FILE" ]]; then
  # onnx.load can peak at about twice the inline model size, even with external data disabled.
  _big_asset_bytes=300000000
  _abs_signatures="$REPO_ROOT/$SIGNATURES_FILE"
  _schema="$(python3 -I "$_SIGNATURE_SCRIPT" --schema)"
  python3 -I "$_SIGNATURE_SCRIPT" --seed "$_abs_signatures" "$_abs_tree"
fi

collect_one_asset() (
  local name="$1" url="$2" asset_updated_at="$3" asset_size="$4"
  local safe cache_file meta_file sig_file stored dl asset_work available
  local -a DL_ARGS

  safe="${name//\//-}"
  safe="${safe//\\/-}"
  cache_file="${_abs_tree}/${safe}.txt"
  meta_file="${_abs_tree}/${safe}.updated_at"
  sig_file="${_abs_tree}/${safe}.sig.json"
  stored=""
  if [[ -f "$meta_file" ]]; then
    stored="$(cat "$meta_file")"
  fi
  if [[ -f "$cache_file" && -n "$asset_updated_at" && "$stored" == "$asset_updated_at" ]]; then
    if [[ -z "$SIGNATURES_FILE" ]] || jq -e --argjson schema "$_schema" --arg ts "$asset_updated_at" \
      '.schema == $schema and .updated_at == $ts and (.files | type == "object")' "$sig_file" >/dev/null 2>&1; then
      echo "  Skip (unchanged): $name"
      return 0
    fi
    echo "  Re-process (signature missing or stale): $name"
  elif [[ -f "$cache_file" ]]; then
    echo "  Re-process (release timestamp missing or changed): $name"
  fi

  if (( asset_size > _big_asset_bytes && _COLLECT_JOBS > 1 )); then
    exec 9>"$WORK/big.lock"
    if command -v flock >/dev/null; then
      flock -x 9
    else
      python3 -I -c 'import fcntl; fcntl.flock(9, fcntl.LOCK_EX)'
    fi
  fi
  if (( _MIN_FREE_KIB > 0 )); then
    available="$(df -Pk "$WORK" | awk 'NR == 2 { print $4 }')"
    if (( available - (asset_size + 1023) / 1024 < _MIN_FREE_KIB )); then
      echo "::error::Disk space floor would be exceeded by $name" >&2
      return "$_FATAL_ASSET_EXIT"
    fi
  fi

  dl="$WORK/dl/$safe"
  asset_work="$WORK/x/$safe"
  trap 'rm -rf "$asset_work" "$dl"' EXIT
  mkdir -p "$asset_work"
  DL_ARGS=("${CURL_ARGS[@]}" --max-filesize "$asset_size")
  if [[ -n "$_GH_TOKEN" && "$url" == https://github.com/* ]]; then
    DL_ARGS+=(-H "Authorization: Bearer ${_GH_TOKEN}" -H "Accept: application/octet-stream")
  fi
  echo "  Download: $name"
  curl "${DL_ARGS[@]}" -o "$dl" "$url" || return 1
  if [[ "$(wc -c < "$dl" | tr -d ' ')" != "$asset_size" ]]; then
    echo "::warning::Unexpected download size for $name (expected $asset_size bytes)" >&2
    return 1
  fi

  if [[ "$name" == *.tar.bz2 ]]; then
    tar -tjf "$dl" > "$asset_work/structure.txt"
  else
    printf '%s\n' "./" "./$name" > "$asset_work/structure.txt"
  fi
  if [[ -n "$SIGNATURES_FILE" ]]; then
    python3 -I "$_SIGNATURE_SCRIPT" "$dl" --updated-at "$asset_updated_at" \
      --extract-dir "${COLLECT_EXTRACT_TMPDIR:-$asset_work}" --min-free-bytes "$((_MIN_FREE_KIB * 1024))" > "$asset_work/signature.json"
    mv "$asset_work/signature.json" "$sig_file"
  fi
  mv "$asset_work/structure.txt" "$cache_file"
  printf '%s' "$asset_updated_at" > "$meta_file"
  echo "  Collected: $name"
)

# Reap each worker before publishing. Keep the old fixtures for assets that fail.
_collect_pids=()
_collect_names=()
_collect_fatal=0
_wait_for_asset() {
  local status=0 failed_name="${_collect_names[0]}"
  wait "${_collect_pids[0]}" || status=$?
  if (( status != 0 )); then
    printf '%s\n' "$failed_name" >> "$FAILURES_FILE"
    if (( status == _FATAL_ASSET_EXIT )); then
      _collect_fatal=1
    else
      echo "::warning::Asset collection failed for $failed_name (exit $status)" >&2
    fi
  fi
  _collect_pids=("${_collect_pids[@]:1}")
  _collect_names=("${_collect_names[@]:1}")
}

while IFS='|' read -r name url asset_updated_at asset_size; do
  [[ -z "$name" ]] && continue
  if (( ${#_collect_pids[@]} >= _COLLECT_JOBS )); then
    _wait_for_asset
  fi
  if (( _collect_fatal )); then
    break
  fi
  collect_one_asset "$name" "$url" "$asset_updated_at" "$asset_size" &
  _collect_pids+=("$!")
  _collect_names+=("$name")
done < "$ASSET_LIST"
while (( ${#_collect_pids[@]} )); do
  _wait_for_asset
done
cp "$FAILURES_FILE" "$_abs_tree/failures.txt"
if [[ -s "$FAILURES_FILE" && -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  {
    printf '### Asset failures for %s/%s\n\n' "$GITHUB_REPO" "$RELEASE_TAG"
    sed 's/^/    /' "$FAILURES_FILE"
    printf '\n'
  } >> "$GITHUB_STEP_SUMMARY"
fi
if (( _collect_fatal )); then
  echo "::error::Fatal asset collection failure for $RELEASE_TAG" >&2
  exit 1
fi

if [[ -n "$SIGNATURES_FILE" ]]; then
  python3 -I "$_SIGNATURE_SCRIPT" --aggregate "$RELEASE_TAG" "$ASSET_LIST" "$_abs_tree" \
    --failures-file "$FAILURES_FILE" --previous-fixture "$_abs_signatures" > "$WORK/signatures.json"
  mkdir -p "$(dirname "$_abs_signatures")"
  mv "$WORK/signatures.json" "$_abs_signatures"
fi

mkdir -p "$(dirname "$_abs_structure")"
: > "$_abs_structure"
while IFS='|' read -r name _; do
  [[ -z "$name" ]] && continue
  name="${name%$'\r'}"
  if [[ -s "$FAILURES_FILE" ]] && grep -Fxq -- "$name" "$FAILURES_FILE" &&
    ! grep -Fxq -- "$name" "$PREVIOUS_STRUCTURES"; then
    continue
  fi
  safe="${name//\//-}"
  safe="${safe//\\/-}"
  cache_file="${_abs_tree}/${safe}.txt"
  meta_file="${_abs_tree}/${safe}.updated_at"
  [[ -f "$cache_file" ]] || continue
  echo "# Asset: $name" >> "$_abs_structure"
  if [[ -f "$meta_file" ]]; then
    echo "# updated_at: $(cat "$meta_file")" >> "$_abs_structure"
  fi
  cat "$cache_file" >> "$_abs_structure"
done < "$ASSET_LIST"
echo "  Wrote aggregated structure ($(wc -l < "$_abs_structure" | tr -d ' ') lines)"

if (( PART_COUNT == 1 )); then
  write_release_metadata
fi

echo "=== done: $RELEASE_TAG ==="
