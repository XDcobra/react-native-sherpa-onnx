#!/usr/bin/env bash
# Run collect_one_sherpa_release_stream.sh for every entry in a streams JSON config.
#
# Usage:
#   collect_all_sherpa_model_streams.sh [--config <file>]
#   collect_all_sherpa_model_streams.sh [--config <file>] --print-git-paths
#
# Default config: scripts/ci/sherpa_asr_model_release_streams.json (ASR + QNN).
# TTS: --config sherpa_tts_model_release_streams.json
# Speech enhancement: --config sherpa_speech_enhancement_model_release_streams.json
# Source separation: --config sherpa_separation_model_release_streams.json
# Speaker embedding: --config sherpa_speaker_embedding_model_release_streams.json
# Speaker diarization: --config sherpa_diarization_model_release_streams.json
# Keyword spotting: --config sherpa_kws_model_release_streams.json
# (paths relative to this dir or repo root, or absolute).
#
# Set COLLECT_SIGNATURES=true to collect ONNX/ORT signatures.
# COLLECT_CONFIG_SCOPE selects all, the primary release, or the remaining releases.
# --print-git-paths prints newline-separated paths to git-add (deduped), then exits.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
CONFIG_REL="sherpa_asr_model_release_streams.json"
PRINT_PATHS=0

while [[ $# -gt 0 ]]; do
  case $1 in
    --config)
      CONFIG_REL="${2:-}"
      [[ -n "$CONFIG_REL" ]] || { echo "--config requires a file path" >&2; exit 1; }
      shift 2
      ;;
    --print-git-paths)
      PRINT_PATHS=1
      shift
      ;;
    *)
      echo "Unknown option: $1 (use --config FILE and/or --print-git-paths)" >&2
      exit 1
      ;;
  esac
done

resolve_config_path() {
  local rel="$1"
  if [[ "$rel" = /* ]]; then
    echo "$rel"
    return
  fi
  if [[ -f "$SCRIPT_DIR/$rel" ]]; then
    echo "$SCRIPT_DIR/$rel"
    return
  fi
  if [[ -f "$REPO_ROOT/$rel" ]]; then
    echo "$REPO_ROOT/$rel"
    return
  fi
  echo ""
}

CONFIG="$(resolve_config_path "$CONFIG_REL")"
[[ -n "$CONFIG" && -f "$CONFIG" ]] || { echo "Config not found: $CONFIG_REL" >&2; exit 1; }

if ! command -v jq >/dev/null 2>&1; then
  echo "jq is required (install jq or use CI)." >&2
  exit 1
fi

case "${COLLECT_CONFIG_SCOPE:-all}" in
  all) rows="$(jq -c '.streams' "$CONFIG")" ;;
  primary) rows="$(jq -c '.streams[:1]' "$CONFIG")" ;;
  remaining) rows="$(jq -c '.streams[1:]' "$CONFIG")" ;;
  *) echo "Invalid COLLECT_CONFIG_SCOPE: $COLLECT_CONFIG_SCOPE" >&2; exit 1 ;;
esac

if [[ "$PRINT_PATHS" -eq 1 ]]; then
  {
    jq -r '.[] | .structure_file, .expected_csv, .secondary_expected_csv | strings' <<< "$rows"
    jq -r '.[] | select(.collect_signatures != false) | .structure_file | sub("-structure.txt$"; "-signatures.json")' <<< "$rows"
    jq -r '.[] | .license_csv | strings' <<< "$rows"
    jq -r '.[] | .license_csv | strings | select(startswith("android/src/main/assets/model_licenses/")) | ("ios/Resources/model_licenses/" + (split("/") | .[-1]))' <<< "$rows"
  } | sort -u
  exit 0
fi

GITHUB_REPO="$(jq -r '.repo // "k2-fsa/sherpa-onnx"' "$CONFIG")"

n="$(jq 'length' <<< "$rows")"
for ((i = 0; i < n; i++)); do
  row="$(jq -c ".[$i]" <<< "$rows")"
  tag="$(echo "$row" | jq -r '.release_tag')"
  tree="$(echo "$row" | jq -r '.tree_cache_dir')"
  struct="$(echo "$row" | jq -r '.structure_file')"
  expected="$(echo "$row" | jq -r '.expected_csv')"
  secondary_expected="$(echo "$row" | jq -r '.secondary_expected_csv | strings')"
  lic="$(echo "$row" | jq -r '.license_csv | strings')"
  sid="$(echo "$row" | jq -r '.id // empty')"

  args=(
    "$SCRIPT_DIR/collect_one_sherpa_release_stream.sh"
    --repo-root "$REPO_ROOT"
    --github-repo "$GITHUB_REPO"
    --release-tag "$tag"
    --structure-file "$struct"
    --expected-csv "$expected"
    --tree-cache-dir "$tree"
  )
  if [[ "${COLLECT_SIGNATURES:-false}" == true && "$(echo "$row" | jq -r '.collect_signatures != false')" == true ]]; then
    args+=(--signatures-file "${struct%-structure.txt}-signatures.json")
  fi
  if [[ -n "$secondary_expected" ]]; then
    args+=(--secondary-expected-csv "$secondary_expected")
  fi
  if [[ -n "$lic" ]]; then
    args+=(--license-csv "$lic")
  fi
  if [[ -n "$sid" ]]; then
    args+=(--stream-id "$sid")
  fi
  bash "${args[@]}"
done

echo "=== All streams processed ($n) config=$(basename "$CONFIG") ==="
