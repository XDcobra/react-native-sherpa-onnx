#!/usr/bin/env bash
# ios/Frameworks/FFmpeg.xcframework holds one of two FFmpeg flavors (audio-only,
# video-SW) but each flavor has its own version stamp. setup-ios-framework.sh
# must not trust a stamp that the installed xcframework contradicts, and must
# keep a framework that matches. A fake `curl` records whether a download was
# attempted; nothing touches the network.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SCRIPT="${SETUP_IOS_FRAMEWORK_SCRIPT:-$ROOT/scripts/setup-ios-framework.sh}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/ffmpeg-ios-stamp-test.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
FAILURES=0

make_framework() { # <frameworks-dir> <name> <lib-path> <header-path>
  local fw="$1/$2"
  for slice in ios-arm64 ios-arm64_x86_64-simulator; do
    mkdir -p "$fw/$slice/$(dirname "$3")" "$fw/ios-arm64_x86_64-simulator/$(dirname "$4")"
    : > "$fw/$slice/$3"
  done
  : > "$fw/ios-arm64_x86_64-simulator/$4"
}

# $1 case name, $2 want vsw (0/1), $3 installed flavor (plain/vsw), $4 VERSION.txt version,
# $5 stamp file name, $6 stamp, $7 tag, $8 expected: keep | download
run_case() {
  local name="$1" want_vsw="$2" flavor="$3" content="$4" stamp_file="$5" stamp="$6" tag="$7" expect="$8"
  local proj="$WORK/$name"
  local fws="$proj/ios/Frameworks"
  mkdir -p "$proj/scripts" "$fws" "$proj/third_party/sherpa-onnx-prebuilt" \
           "$proj/third_party/libyuv_prebuilt" "$proj/third_party/ffmpeg_prebuilt" "$WORK/bin"
  echo "sherpa-onnx-ios-v1.0.0-1" > "$proj/third_party/sherpa-onnx-prebuilt/IOS_RELEASE_TAG"
  echo "libyuv-ios-v1-1" > "$proj/third_party/libyuv_prebuilt/IOS_RELEASE_TAG"
  if [ "$want_vsw" = 1 ]; then
    echo "ffmpeg-vsw-ios-v$tag" > "$proj/third_party/ffmpeg_prebuilt/IOS_VSW_RELEASE_TAG"
  else
    echo "ffmpeg-ios-v$tag" > "$proj/third_party/ffmpeg_prebuilt/IOS_RELEASE_TAG"
  fi
  make_framework "$fws" sherpa_onnx.xcframework SherpaOnnxC.framework/SherpaOnnxC SherpaOnnxC.framework/Headers/sherpa-onnx/c-api/cxx-api.h
  make_framework "$fws" libyuv.xcframework libyuv.a Headers/libyuv/convert.h
  make_framework "$fws" FFmpeg.xcframework libffmpeg.a Headers/libavcodec/avcodec.h
  echo "1.0.0-1" > "$fws/.framework-version-sherpa-onnx"
  echo "1-1" > "$fws/.framework-version-libyuv"
  if [ "$flavor" = vsw ]; then
    printf 'ffmpeg-vsw version: v%s\nVIDEO_SW_DECODERS=1\nBuilt on: 2026-11-21 06:14:57 UTC\n' "$content" > "$fws/FFmpeg.xcframework/VERSION.txt"
  else
    printf 'ffmpeg version: v%s\nBuilt on: 2026-11-21 06:14:57 UTC\n' "$content" > "$fws/FFmpeg.xcframework/VERSION.txt"
  fi
  echo "$stamp" > "$fws/$stamp_file"
  # A fake curl: record the call and fail, so a download attempt is visible and harmless.
  cat > "$WORK/bin/curl" <<CURL
#!/bin/sh
echo "\$@" >> "$proj/curl.log"
exit 22
CURL
  chmod +x "$WORK/bin/curl"
  : > "$proj/curl.log"
  local vsw_env=0
  [ "$want_vsw" = 1 ] && vsw_env=1
  PATH="$WORK/bin:$PATH" SHERPA_ONNX_PROJECT_ROOT="$proj" SHERPA_ONNX_DISABLE_LIBARCHIVE=1 \
    SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS="$vsw_env" bash "$SCRIPT" >"$proj/out.log" 2>&1 </dev/null
  local called=keep
  [ -s "$proj/curl.log" ] && called=download
  if [ "$called" = "$expect" ]; then
    echo "ok   $name ($expect)"
  else
    echo "FAIL $name: expected $expect, got $called"
    sed 's/^/     /' "$proj/out.log" | head -20
    FAILURES=$((FAILURES + 1))
  fi
}

# The installed framework is what the stamp says.
run_case plain_matches        0 plain 8.1.3-2 .framework-version-ffmpeg     8.1.3-2 8.1.3-2 keep
run_case vsw_matches          1 vsw   9.1-2   .framework-version-ffmpeg-vsw 9.1-2   9.1-2   keep
# The real case: a video-SW 9.1 framework is installed, the plain stamp is old.
run_case plain_wants_vsw_dir  0 vsw   9.1-2   .framework-version-ffmpeg     8.1.3-2 8.1.3-2 download
run_case vsw_wants_plain_dir  1 plain 8.1.3-2 .framework-version-ffmpeg-vsw 9.1-2   9.1-2   download
# The stamp is for the flavor wanted but the directory holds another version.
run_case stamp_vs_content     1 vsw   8.1.3-2 .framework-version-ffmpeg-vsw 9.1-2   9.1-2   download
# The tag moved on: the stamp differs from the tag as before.
run_case tag_moved            0 plain 8.1.3-2 .framework-version-ffmpeg     8.1.3-2 9.1-2   download

if [ "$FAILURES" -ne 0 ]; then
  echo "$FAILURES case(s) failed"
  exit 1
fi
echo "all cases passed"
