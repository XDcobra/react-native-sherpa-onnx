#!/usr/bin/env bash
# Print the eligible assets in GitHub release order as name|url|updated_at|size.
set -euo pipefail

repo="$1"
tag="$2"
token="${GITHUB_TOKEN:-${GH_TOKEN:-}}"
auth=()
if [[ -n "$token" ]]; then
  auth=(-H "Authorization: Bearer ${token}" -H "Accept: application/vnd.github+json")
fi

resp="$(curl -fsSL --retry 3 --connect-timeout 30 --speed-limit 1024 --speed-time 120 \
  "${auth[@]}" "https://api.github.com/repos/${repo}/releases/tags/${tag}")"
if ! jq -e '.assets | type == "array"' <<< "$resp" > /dev/null; then
  echo "::error::Invalid release asset list for $repo/$tag" >&2
  exit 1
fi
if (( $(jq '.assets | length' <<< "$resp") >= 1000 )); then
  echo "::warning::Release $tag reached the 1000-asset GitHub limit. Add any continuation release to the stream config." >&2
fi
jq -r '
  .assets[] | select(.name | endswith(".tar.bz2") or endswith(".onnx") or endswith(".ort"))
  | "\(.name)|\(.browser_download_url)|\(.updated_at)|\(.size)"
' <<< "$resp"
