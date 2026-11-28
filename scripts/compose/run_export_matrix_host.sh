#!/usr/bin/env bash
# G5 export matrix on the macOS host (ctest export_matrix_host_test): makes the
# input clips, runs every case through VideoExportSession::Run (VideoToolbox,
# FFmpeg, libvpx on Metal) and checks the files independently with ffprobe /
# ffmpeg (scripts/compose/export_matrix.py verify).
# Usage: run_export_matrix_host.sh <export_matrix_host binary> <work dir> [--extra|--canvas|--colour]
#   --colour runs the E25 HDR / Log / LUT cases (scripts/compose/colour_matrix.py).
#   --canvas runs the E23 canvas / fit / crop cases instead (sizes against
#   getExportOutputSize, pictures against an ffmpeg rendering).
#   --extra adds the 1080p / 4K throughput cases (GPU and CPU export), clips
#   from $EXPORT_MATRIX_EXTRA_CLIPS (id1080_* / id4k_* identity clips).
set -euo pipefail
BIN="${1:?binary}"
DIR="${2:?work dir}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
PY=(python3 -I "$ROOT/scripts/compose/export_matrix.py")
rm -rf "$DIR" && mkdir -p "$DIR"
if [[ "${3:-}" == "--colour" ]]; then
  # E25: HDR / Log / LUT cases (scripts/compose/colour_matrix.py).
  CPY=(python3 -I "$ROOT/scripts/compose/colour_matrix.py")
  "${CPY[@]}" clips "$DIR" >/dev/null
  "${CPY[@]}" cases "$DIR"
  rc=0
  "$BIN" "$DIR" || rc=$?
  "${CPY[@]}" verify "$DIR" "$DIR/out/results.json" --out "$DIR/out" || rc=1
  exit $rc
fi
"${PY[@]}" clips "$DIR" >/dev/null
if [[ "${3:-}" == "--canvas" ]]; then
  "${PY[@]}" cases "$DIR" --canvas
elif [[ "${3:-}" == "--extra" ]]; then
  cp "${EXPORT_MATRIX_EXTRA_CLIPS:?}"/id{1080,4k}_{h264,hevc}_bf.mp4 "$DIR/"
  "${PY[@]}" cases "$DIR" --extra
else
  "${PY[@]}" cases "$DIR"
fi
rc=0
"$BIN" "$DIR" || rc=$?
"${PY[@]}" verify "$DIR" "$DIR/out/results.json" --out "$DIR/out" || rc=1
exit $rc
