#!/bin/bash

# Script to download and manage iOS Frameworks (sherpa-onnx, FFmpeg)
# Can be called manually or by Podfile during pod install
# Usage:
#   ./scripts/setup-ios-framework.sh                    # Downloads/updates both frameworks (auto mode, no interactive)
#   ./scripts/setup-ios-framework.sh 1.12.24             # Downloads specific sherpa-onnx version (ffmpeg from its TAG)
#   ./scripts/setup-ios-framework.sh --force            # Re-download (atomic replace; keeps the old copy if download fails)
#   ./scripts/setup-ios-framework.sh --interactive       # Interactive mode with prompts
# To force re-download during pod install: SHERPA_ONNX_IOS_FORCE_DOWNLOAD=1 pod install
# sherpa-onnx: while third_party/sherpa-onnx-prebuilt/LOCAL_PREBUILTS_REQUIRED exists, only the local
# third_party/sherpa-onnx-prebuilt/sherpa_onnx.xcframework (build_sherpa_onnx_ios.sh) is installed, never a
# download, and the script fails when it is missing or built from another sherpa-onnx commit than the one
# this SDK records. Deleting the marker file returns sherpa-onnx to the IOS_RELEASE_TAG download.
# CocoaPods evaluates the podspec several times per install; FORCE downloads once per parent process.

set -e

# Resolve package root: explicit (CI), then pod install, then script dir or PWD.
PROJECT_ROOT=""
if [ -n "${SHERPA_ONNX_PROJECT_ROOT}" ] && [ -d "${SHERPA_ONNX_PROJECT_ROOT}" ]; then
  PROJECT_ROOT="${SHERPA_ONNX_PROJECT_ROOT}"
fi
if [ -z "$PROJECT_ROOT" ] && [ -n "${GITHUB_WORKSPACE}" ] && [ -d "${GITHUB_WORKSPACE}/ios" ]; then
  PROJECT_ROOT="${GITHUB_WORKSPACE}"
fi
if [ -z "$PROJECT_ROOT" ] && [ -n "${PODS_TARGET_SRCROOT}" ] && [ -d "${PODS_TARGET_SRCROOT}" ]; then
  PROJECT_ROOT="${PODS_TARGET_SRCROOT}"
fi
if [ -z "$PROJECT_ROOT" ]; then
  SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
  if [ -d "$SCRIPT_DIR/../ios" ]; then
    PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
  fi
fi
if [ -z "$PROJECT_ROOT" ] && [ -d "$(pwd)/ios" ]; then
  PROJECT_ROOT="$(pwd)"
fi
if [ -z "$PROJECT_ROOT" ]; then
  echo "Error: Could not resolve project root. Run from package root or run 'pod install' from example/ios." >&2
  exit 1
fi
FRAMEWORKS_DIR="$PROJECT_ROOT/ios/Frameworks"

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# Detect if running in interactive mode (terminal)
INTERACTIVE=false
[ -t 0 ] && INTERACTIVE=true

# Check for explicit flags
FORCE_DOWNLOAD=false
FORCE_FROM_CLI=false
FORCE_FROM_ENV=false
if [ "$1" = "--interactive" ]; then
  INTERACTIVE=true
  shift
fi
if [ "$1" = "--force" ]; then
  FORCE_FROM_CLI=true
  FORCE_DOWNLOAD=true
  shift
fi
if [ -n "$SHERPA_ONNX_IOS_FORCE_DOWNLOAD" ] && [ "$SHERPA_ONNX_IOS_FORCE_DOWNLOAD" != "0" ]; then
  FORCE_FROM_ENV=true
  FORCE_DOWNLOAD=true
fi

# pod install re-execs this script on every podspec load with FORCE still set.
# After a successful force in this parent process, later loads must not wipe/re-fetch.
FORCE_SESSION_FILE="${TMPDIR:-/tmp}/sherpa-onnx-ios-force-${PPID}"
if [ "$FORCE_FROM_ENV" = true ] && [ "$FORCE_FROM_CLI" != true ] && [ -f "$FORCE_SESSION_FILE" ]; then
  saved_root=$(head -1 "$FORCE_SESSION_FILE" 2>/dev/null || true)
  if [ "$saved_root" = "$PROJECT_ROOT" ]; then
    echo "[SherpaOnnx] Force download already completed in this pod install; skipping re-download." >&2
    FORCE_DOWNLOAD=false
  fi
fi

# Only print header if interactive
if [ "$INTERACTIVE" = true ]; then
  echo -e "${BLUE}iOS Framework Setup Script${NC}"
  echo "Project root: $PROJECT_ROOT"
  echo ""
fi

# Create frameworks directory if it doesn't exist
mkdir -p "$FRAMEWORKS_DIR"

# Backward compatibility: if slug-specific sherpa-onnx version file exists, remove legacy .framework-version
# so only one source of truth remains and build numbers (e.g. 1.12.28-1) are not confused with legacy (1.12.28).
if [ -f "$FRAMEWORKS_DIR/.framework-version-sherpa-onnx" ] && [ -f "$FRAMEWORKS_DIR/.framework-version" ]; then
  rm -f "$FRAMEWORKS_DIR/.framework-version"
fi

# Framework slugs to manage (order: sherpa-onnx first, then libarchive, then ffmpeg).
# sherpa-onnx is downloaded only without the marker; with it the local build is installed (install_local_sherpa_onnx).
SHERPA_PREBUILT_DIR="$PROJECT_ROOT/third_party/sherpa-onnx-prebuilt"
LOCAL_PREBUILTS_REQUIRED=false
[ -f "$SHERPA_PREBUILT_DIR/LOCAL_PREBUILTS_REQUIRED" ] && LOCAL_PREBUILTS_REQUIRED=true
FRAMEWORK_SLUGS=()
if [ "$LOCAL_PREBUILTS_REQUIRED" != true ]; then
  FRAMEWORK_SLUGS+=(sherpa-onnx)
fi

if [ "${SHERPA_ONNX_DISABLE_LIBARCHIVE:-0}" != "1" ] && [ "${SHERPA_ONNX_DISABLE_LIBARCHIVE:-false}" != "true" ]; then
  FRAMEWORK_SLUGS+=(libarchive)
else
  [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}SHERPA_ONNX_DISABLE_LIBARCHIVE is set. Skipping libarchive framework download.${NC}" >&2
fi

FRAMEWORK_SLUGS+=(libyuv)

# lexbor is opt-in (default off) — only download when explicitly enabled.
if [ "${SHERPA_ONNX_ENABLE_LEXBOR:-0}" = "1" ] || [ "${SHERPA_ONNX_ENABLE_LEXBOR:-false}" = "true" ]; then
  FRAMEWORK_SLUGS+=(lexbor)
else
  [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}SHERPA_ONNX_ENABLE_LEXBOR not set. Skipping lexbor framework download.${NC}" >&2
fi

# libwebp is opt-in (default off) — only download when explicitly enabled.
if [ "${SHERPA_ONNX_ENABLE_LIBWEBP:-0}" = "1" ] || [ "${SHERPA_ONNX_ENABLE_LIBWEBP:-false}" = "true" ]; then
  FRAMEWORK_SLUGS+=(libwebp)
else
  [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}SHERPA_ONNX_ENABLE_LIBWEBP not set. Skipping libwebp framework download.${NC}" >&2
fi

if [ "${SHERPA_ONNX_DISABLE_FFMPEG:-0}" != "1" ] && [ "${SHERPA_ONNX_DISABLE_FFMPEG:-false}" != "true" ]; then
  FRAMEWORK_SLUGS+=(ffmpeg)
else
  [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}SHERPA_ONNX_DISABLE_FFMPEG is set. Skipping FFmpeg framework download.${NC}" >&2
fi

# PDFium is opt-in (default off) — only download when explicitly enabled.
if [ "${SHERPA_ONNX_ENABLE_PDFIUM:-0}" = "1" ] || [ "${SHERPA_ONNX_ENABLE_PDFIUM:-false}" = "true" ]; then
  FRAMEWORK_SLUGS+=(pdfium)
else
  [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}SHERPA_ONNX_ENABLE_PDFIUM not set. Skipping pdfium framework download.${NC}" >&2
fi

# Set config variables for a given framework slug. Call before using TAG_* XCFRAMEWORK_* etc.
get_framework_config() {
  local slug="$1"
  case "$slug" in
    sherpa-onnx)
      TAG_FILE="$PROJECT_ROOT/third_party/sherpa-onnx-prebuilt/IOS_RELEASE_TAG"
      TAG_PREFIX="sherpa-onnx-ios-v"
      XCFRAMEWORK_NAME="sherpa_onnx.xcframework"
      ZIP_ASSET_NAME="sherpa_onnx.xcframework.zip"
      VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-sherpa-onnx"
      LIB_DEVICE="SherpaOnnxC.framework/SherpaOnnxC"
      LIB_SIMULATOR="SherpaOnnxC.framework/SherpaOnnxC"
      HEADER_CHECK="SherpaOnnxC.framework/Headers/sherpa-onnx/c-api/cxx-api.h"
      DISPLAY_NAME="SherpaOnnx"
      ;;
    ffmpeg)
      if [ "${SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS:-0}" = "1" ] || \
         [ "${SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS:-false}" = "true" ]; then
        TAG_FILE="$PROJECT_ROOT/third_party/ffmpeg_prebuilt/IOS_VSW_RELEASE_TAG"
        TAG_PREFIX="ffmpeg-vsw-ios-v"
        ZIP_ASSET_NAME="ffmpeg-vsw-ios-framework.zip"
        VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-ffmpeg-vsw"
        DISPLAY_NAME="FFmpeg (video-SW)"
      else
        TAG_FILE="$PROJECT_ROOT/third_party/ffmpeg_prebuilt/IOS_RELEASE_TAG"
        TAG_PREFIX="ffmpeg-ios-v"
        ZIP_ASSET_NAME="ffmpeg-ios-framework.zip"
        VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-ffmpeg"
        DISPLAY_NAME="FFmpeg"
      fi
      XCFRAMEWORK_NAME="FFmpeg.xcframework"
      LIB_DEVICE="libffmpeg.a"
      LIB_SIMULATOR="libffmpeg.a"
      HEADER_CHECK="Headers/libavcodec/avcodec.h"
      ;;
    libarchive)
      TAG_FILE="$PROJECT_ROOT/third_party/libarchive_prebuilt/IOS_RELEASE_TAG"
      TAG_PREFIX="libarchive-ios-v"
      XCFRAMEWORK_NAME="libarchive.xcframework"
      ZIP_ASSET_NAME="libarchive-ios.zip"
      VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-libarchive"
      LIB_DEVICE="libarchive.a"
      LIB_SIMULATOR="libarchive.a"
      HEADER_CHECK="Headers/archive.h"
      DISPLAY_NAME="libarchive"
      ;;
    lexbor)
      TAG_FILE="$PROJECT_ROOT/third_party/lexbor_prebuilt/IOS_RELEASE_TAG"
      TAG_PREFIX="lexbor-ios-v"
      XCFRAMEWORK_NAME="lexbor.xcframework"
      ZIP_ASSET_NAME="lexbor-ios.zip"
      VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-lexbor"
      LIB_DEVICE="liblexbor.a"
      LIB_SIMULATOR="liblexbor.a"
      HEADER_CHECK="Headers/lexbor/html/parser.h"
      DISPLAY_NAME="lexbor"
      ;;
    libyuv)
      TAG_FILE="$PROJECT_ROOT/third_party/libyuv_prebuilt/IOS_RELEASE_TAG"
      TAG_PREFIX="libyuv-ios-v"
      XCFRAMEWORK_NAME="libyuv.xcframework"
      ZIP_ASSET_NAME="libyuv-ios.zip"
      VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-libyuv"
      LIB_DEVICE="libyuv.a"
      LIB_SIMULATOR="libyuv.a"
      HEADER_CHECK="Headers/libyuv/convert.h"
      DISPLAY_NAME="libyuv"
      ;;
    libwebp)
      TAG_FILE="$PROJECT_ROOT/third_party/libwebp_prebuilt/IOS_RELEASE_TAG"
      TAG_PREFIX="libwebp-ios-v"
      XCFRAMEWORK_NAME="libwebp.xcframework"
      ZIP_ASSET_NAME="libwebp-ios.zip"
      VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-libwebp"
      LIB_DEVICE="libwebp.a"
      LIB_SIMULATOR="libwebp.a"
      HEADER_CHECK="Headers/webp/decode.h"
      DISPLAY_NAME="libwebp"
      ;;
    pdfium)
      TAG_FILE="$PROJECT_ROOT/third_party/pdfium_prebuilt/IOS_RELEASE_TAG"
      TAG_PREFIX="pdfium-ios-v"
      XCFRAMEWORK_NAME="pdfium.xcframework"
      ZIP_ASSET_NAME="pdfium-ios.zip"
      VERSION_FILE="$FRAMEWORKS_DIR/.framework-version-pdfium"
      LIB_DEVICE="pdfium.framework/pdfium"
      LIB_SIMULATOR="pdfium.framework/pdfium"
      HEADER_CHECK="pdfium.framework/Headers/fpdfview.h"
      DISPLAY_NAME="pdfium"
      ;;
    *)
      echo "Unknown framework: $slug" >&2
      return 1
      ;;
  esac
}

# Helper: check if a framework path is valid for building (has library + required headers)
# Usage: framework_valid <slug> <fw_root>
framework_valid() {
  local slug="$1"
  local fw_root="$2"
  get_framework_config "$slug" || return 1
  [ -f "$fw_root/ios-arm64/$LIB_DEVICE" ] || return 1
  [ -f "$fw_root/ios-arm64_x86_64-simulator/$LIB_SIMULATOR" ] || return 1
  [ -f "$fw_root/ios-arm64_x86_64-simulator/$HEADER_CHECK" ] || return 1
  return 0
}

post_process_ios_frameworks() {
  # Fix CocoaPods header flattening: delete FFmpeg's time.h so it doesn't shadow system time.h
  if [ -d "$FRAMEWORKS_DIR/FFmpeg.xcframework" ]; then
    find "$FRAMEWORKS_DIR/FFmpeg.xcframework" -name "time.h" -path "*/libavutil/time.h" -delete 2>/dev/null || true
  fi
}

# FFmpeg is one directory (FFmpeg.xcframework) for two flavors (audio-only and
# video-SW), but each flavor keeps its own version stamp. A stamp therefore
# outlives the other flavor's install and claims a version the directory no
# longer holds, so a build would keep an FFmpeg of the wrong version or flavor.
# The VERSION.txt inside the installed xcframework says what is really there.
# Usage: ffmpeg_stamp_trustworthy   (after get_framework_config ffmpeg)
# Returns 1 when VERSION.txt shows the other flavor, or another FFmpeg version
# than the stamp (compared as x.y.z, so the "-N" rebuild counter and a leading
# "v" or "n" do not matter). Returns 0 when it agrees or there is nothing to compare.
ffmpeg_stamp_trustworthy() {
  local vfile="$FRAMEWORKS_DIR/FFmpeg.xcframework/VERSION.txt"
  [ -f "$vfile" ] || return 0
  local is_vsw=0 want_vsw=0
  if grep -qiE 'vsw|VIDEO_SW_DECODERS=1' "$vfile" 2>/dev/null; then
    is_vsw=1
  fi
  if [ "${SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS:-0}" = "1" ] || \
     [ "${SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS:-false}" = "true" ]; then
    want_vsw=1
  fi
  [ "$is_vsw" = "$want_vsw" ] || return 1
  [ -f "$VERSION_FILE" ] || return 0
  local content stamp
  content=$(grep -Eo '([0-9]+\.)+[0-9]+' "$vfile" | head -n1 || true)
  stamp=$(grep -Eo '([0-9]+\.)+[0-9]+' "$VERSION_FILE" | head -n1 || true)
  if [ -n "$content" ] && [ -n "$stamp" ] && [ "$content" != "$stamp" ]; then
    return 1
  fi
  return 0
}

# Helper: get installed framework version (from version file or xcframework VERSION.txt)
# Usage: get_installed_version <slug>
# Prefer slug-specific VERSION_FILE so build numbers (e.g. 1.12.28-1) match; fall back to legacy .framework-version for sherpa-onnx.
get_installed_version() {
  local slug="$1"
  get_framework_config "$slug" || return 1
  if [ "$slug" = "ffmpeg" ] && ! ffmpeg_stamp_trustworthy; then
    echo ""
    return 0
  fi
  if [ -f "$VERSION_FILE" ]; then
    cat "$VERSION_FILE" 2>/dev/null | tr -d '\r\n'
    return 0
  fi
  # Backward compatibility only: sherpa-onnx used to use .framework-version; prefer slug-specific file above.
  if [ "$slug" = "sherpa-onnx" ] && [ -f "$FRAMEWORKS_DIR/.framework-version" ]; then
    cat "$FRAMEWORKS_DIR/.framework-version" 2>/dev/null | tr -d '\r\n'
    return 0
  fi
  if [ -f "$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME/VERSION.txt" ]; then
    grep -Eo '([0-9]+\.)+[0-9]+([-a-zA-Z0-9.]*)?' "$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME/VERSION.txt" | head -n1 | tr -d '\r\n'
    return 0
  fi
  echo ""
}

# Get desired version from a framework's IOS_RELEASE_TAG file.
# Usage: get_desired_version_from_tag <slug>
# Output: version (e.g. 1.13.8-1 or 8.0.1-2) or empty if file/tag missing.
get_desired_version_from_tag() {
  local slug="$1"
  get_framework_config "$slug" || return 1
  if [ ! -f "$TAG_FILE" ]; then
    echo ""
    return 0
  fi
  local tag
  tag=$(grep -v '^#' "$TAG_FILE" | grep -v '^[[:space:]]*$' | head -1 | tr -d '\r\n')
  if [ -z "$tag" ] || [ "${tag#$TAG_PREFIX}" = "$tag" ]; then
    echo ""
    return 0
  fi
  echo "${tag#$TAG_PREFIX}"
}

# When run as Xcode build phase: if all frameworks are present, valid, AND match their IOS_RELEASE_TAG, exit successfully.
need_download() {
  local slug="$1"
  local desired="$2"
  get_framework_config "$slug" || return 1
  local fw_path="$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME"
  if [ ! -d "$fw_path" ]; then
    return 0
  fi
  if ! framework_valid "$slug" "$fw_path"; then
    return 0
  fi
  # Backfill version file from xcframework if missing
  if [ ! -f "$VERSION_FILE" ] && [ -f "$fw_path/VERSION.txt" ]; then
    local ver
    ver=$(grep -Eo '([0-9]+\.)+[0-9]+([-a-zA-Z0-9.]*)?' "$fw_path/VERSION.txt" | head -n1 || true)
    [ -n "$ver" ] && echo "$ver" > "$VERSION_FILE" 2>/dev/null || true
  fi
  local installed
  installed=$(get_installed_version "$slug")
  if [ -n "$desired" ] && [ -n "$installed" ] && [ "$installed" = "$desired" ]; then
    return 1
  fi
  return 0
}

# Prepare GitHub auth header if GITHUB_TOKEN is provided
AUTH_ARGS=()
if [ -n "$GITHUB_TOKEN" ]; then
  AUTH_ARGS+=("-H" "Authorization: Bearer $GITHUB_TOKEN")
fi

# Explicit version on command line overrides sherpa-onnx only (backward compat)
SHERPA_DESIRED_OVERRIDE=""
if [ -n "$1" ] && [[ "$1" =~ ^[0-9]+\.([0-9]+\.)*[0-9]+(-[0-9]+)?$ ]]; then
  SHERPA_DESIRED_OVERRIDE="$1"
fi

# Return desired version for a framework slug (from TAG, env, or override). No output = use TAG/env only.
get_desired_version() {
  local slug="$1"
  if [ "$slug" = "sherpa-onnx" ] && [ -n "$SHERPA_DESIRED_OVERRIDE" ]; then
    echo "$SHERPA_DESIRED_OVERRIDE"
    return
  fi
  if [ "$slug" = "sherpa-onnx" ] && [ -n "$SHERPA_ONNX_VERSION" ]; then
    echo "$SHERPA_ONNX_VERSION"
    return
  fi
  get_desired_version_from_tag "$slug"
}

# Local sherpa-onnx (marker present): install the framework build_sherpa_onnx_ios.sh produced, after checking
# that its BUILD_INFO.txt names the sherpa-onnx commit this SDK records. No stamp file, no download.
install_local_sherpa_onnx() {
  local src="$SHERPA_PREBUILT_DIR/sherpa_onnx.xcframework"
  local dest="$FRAMEWORKS_DIR/sherpa_onnx.xcframework"
  local hint="Build it: cd third_party/sherpa-onnx-prebuilt && ./build_sherpa_onnx_ios.sh (macOS, Xcode, CMake). The SDK links only this patched build until the maintainer publishes sherpa-onnx prebuilts built from the recorded submodule commit with the patches of patches/ and deletes third_party/sherpa-onnx-prebuilt/LOCAL_PREBUILTS_REQUIRED."
  if ! framework_valid sherpa-onnx "$src" || [ ! -f "$src/BUILD_INFO.txt" ]; then
    echo -e "${RED}Error: the locally built sherpa_onnx.xcframework is missing or incomplete: $src${NC}" >&2
    echo "$hint" >&2
    exit 1
  fi
  local built recorded
  built=$(sed -n 's/^sherpa_onnx_commit=//p' "$src/BUILD_INFO.txt" | head -1 | tr -d '\r\n')
  recorded=$(git -C "$PROJECT_ROOT" rev-parse HEAD:third_party/sherpa-onnx 2>/dev/null || true)
  if [ -z "$built" ] || { [ -n "$recorded" ] && [ "$built" != "$recorded" ]; }; then
    echo -e "${RED}Error: $src was built from sherpa-onnx ${built:-<unknown>}, but this SDK records ${recorded:-<unreadable>}.${NC}" >&2
    echo "$hint" >&2
    exit 1
  fi
  # The patches (name + sha256) of the build and the throw-on-fatal define must be the current ones, not only the commit.
  local patch_dir="$SHERPA_PREBUILT_DIR/patches" want have defines
  want=$(for f in "$patch_dir"/*.patch; do [ -f "$f" ] && echo "patch=$(basename "$f") sha256=$(shasum -a 256 "$f" | cut -d' ' -f1)"; done | sort)
  have=$(grep '^patch=' "$src/BUILD_INFO.txt" | tr -d '\r' | sort)
  defines=$(sed -n 's/^defines=//p' "$src/BUILD_INFO.txt" | head -1 | tr -d '\r\n')
  if [ "$want" != "$have" ]; then
    echo -e "${RED}Error: $src was not built with the current patches of $patch_dir (BUILD_INFO.txt patch= lines differ).${NC}" >&2
    echo "  expected:" >&2; echo "$want" | sed 's/^/    /' >&2
    echo "  recorded:" >&2; echo "$have" | sed 's/^/    /' >&2
    echo "$hint" >&2
    exit 1
  fi
  case " ${defines//,/ } " in
    *" SHERPA_ONNX_THROW_ON_FATAL "*) ;;
    *) echo -e "${RED}Error: $src does not record defines=SHERPA_ONNX_THROW_ON_FATAL (a fatal model or QNN error would end the app process).${NC}" >&2
       echo "$hint" >&2
       exit 1 ;;
  esac
  rm -f "$FRAMEWORKS_DIR/.framework-version-sherpa-onnx" "$FRAMEWORKS_DIR/.framework-version"
  if [ -f "$dest/BUILD_INFO.txt" ] && cmp -s "$src/BUILD_INFO.txt" "$dest/BUILD_INFO.txt" && framework_valid sherpa-onnx "$dest" \
     && cmp -s "$src/ios-arm64/SherpaOnnxC.framework/SherpaOnnxC" "$dest/ios-arm64/SherpaOnnxC.framework/SherpaOnnxC"; then
    echo "[SherpaOnnx] Local sherpa-onnx $built + patches already installed at $dest, skipping." >&2
    return 0
  fi
  rm -rf "$dest.new.$$"
  cp -R "$src" "$dest.new.$$" || exit 1
  rm -rf "$dest"
  mv "$dest.new.$$" "$dest" || exit 1
  echo -e "${GREEN}[SherpaOnnx] Installed local sherpa-onnx $built + patches from $src${NC}" >&2
}
if [ "$LOCAL_PREBUILTS_REQUIRED" = true ]; then
  install_local_sherpa_onnx
fi

# Check early exit: all frameworks present, valid, and matching their desired version
SKIP_ALL=true
for slug in "${FRAMEWORK_SLUGS[@]}"; do
  desired=$(get_desired_version "$slug")
  if [ -z "$desired" ] && [ "$slug" = "sherpa-onnx" ]; then
    SKIP_ALL=false
    break
  fi
  if [ -n "$desired" ] && need_download "$slug" "$desired"; then
    SKIP_ALL=false
    break
  fi
done

if [ "$FORCE_DOWNLOAD" != true ] && [ "$SKIP_ALL" = true ]; then
  for slug in "${FRAMEWORK_SLUGS[@]}"; do
    get_framework_config "$slug" || exit 1
    desired=$(get_desired_version "$slug")
    if [ -n "$desired" ]; then
      installed=$(get_installed_version "$slug")
      echo "[$DISPLAY_NAME] Framework already present at $FRAMEWORKS_DIR/$XCFRAMEWORK_NAME (v$installed), skipping download." >&2
    fi
  done
  
  post_process_ios_frameworks
  exit 0
fi

if [ "$FORCE_DOWNLOAD" != true ]; then
  for slug in "${FRAMEWORK_SLUGS[@]}"; do
    get_framework_config "$slug" || exit 1
    desired=$(get_desired_version "$slug")
    if [ -n "$desired" ] && need_download "$slug" "$desired"; then
      installed=$(get_installed_version "$slug")
      [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}[$DISPLAY_NAME] Installed v${installed} does not match TAG ($desired), will re-download.${NC}" >&2
    fi
  done
fi

# Require desired version for sherpa-onnx (main dependency; with the local-prebuilts marker it is installed above)
if [ "$LOCAL_PREBUILTS_REQUIRED" != true ] && [ -z "$(get_desired_version sherpa-onnx)" ]; then
  get_framework_config "sherpa-onnx" || true
  echo -e "${RED}Error: IOS_RELEASE_TAG not found at $TAG_FILE or invalid format (expected ${TAG_PREFIX}X.Y.Z-N). Reinstall the package or run from repo.${NC}" >&2
  exit 1
fi

# Function to get local framework version (for display / compare)
get_local_framework_version() {
  local slug="$1"
  get_framework_config "$slug" || return 1
  if [ "$slug" = "ffmpeg" ] && ! ffmpeg_stamp_trustworthy; then
    echo ""
    return 0
  fi
  if [ -f "$VERSION_FILE" ]; then
    cat "$VERSION_FILE"
    return 0
  fi
  # Backward compatibility only: sherpa-onnx used to use .framework-version.
  if [ "$slug" = "sherpa-onnx" ] && [ -f "$FRAMEWORKS_DIR/.framework-version" ]; then
    cat "$FRAMEWORKS_DIR/.framework-version"
    return 0
  fi
  if [ -f "$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME/VERSION.txt" ]; then
    local ver
    ver=$(grep -Eo '([0-9]+\.)+[0-9]+([-a-zA-Z0-9.]*)?' "$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME/VERSION.txt" | head -n1 || true)
    if [ -n "$ver" ]; then
      echo "$ver" > "$VERSION_FILE" 2>/dev/null || true
      echo "$ver"
      return 0
    fi
  fi
  echo ""
}

# Function to download and extract a framework
# Usage: download_and_extract_framework <slug> <version>
download_and_extract_framework() {
  local slug="$1"
  local version="$2"
  get_framework_config "$slug" || return 1
  local tag="${TAG_PREFIX}${version}"

  echo -e "${YELLOW}[$DISPLAY_NAME] Downloading framework version $version...${NC}" >&2

  local release_json
  release_json=$(curl -s "${AUTH_ARGS[@]}" -H "Accept: application/vnd.github+json" "https://api.github.com/repos/XDcobra/react-native-sherpa-onnx/releases/tags/$tag" 2>/dev/null || echo "")

  if [ -z "$release_json" ]; then
    echo -e "${RED}Error: Could not fetch release information for tag $tag${NC}" >&2
    return 1
  fi

  if ! echo "$release_json" | grep -q '"assets"'; then
    echo -e "${RED}Error: GitHub API response for $tag did not contain assets (possible rate limit).${NC}" >&2
    echo "Response (truncated):" >&2
    echo "$release_json" | head -5 >&2
    return 1
  fi

  local download_url
  if command -v jq &> /dev/null; then
    if echo "$release_json" | jq -e . > /dev/null 2>&1; then
      download_url=$(echo "$release_json" | jq -r --arg name "$ZIP_ASSET_NAME" '.assets[] | select(.name == $name) | .browser_download_url' | head -1)
    else
      echo -e "${RED}Error: Release response is not valid JSON${NC}" >&2
      echo "$release_json" | head -5 >&2
      return 1
    fi
  else
    download_url=$(echo "$release_json" | grep -o '"browser_download_url": "[^"]*' | grep "$ZIP_ASSET_NAME" | head -1 | sed 's/.*: "//' | sed 's/"$//')
  fi

  if [ -z "$download_url" ]; then
    echo -e "${RED}Error: Could not find download URL for $DISPLAY_NAME version $version (asset: $ZIP_ASSET_NAME)${NC}" >&2
    if command -v jq &> /dev/null; then
      echo -e "${RED}Available assets:${NC}" >&2
      echo "$release_json" | jq -r '.assets[].name' | sed 's/^/  - /' >&2 || true
    fi
    return 1
  fi

  echo "Downloading from: $download_url" >&2

  local work_dir zip_path dest backup
  work_dir=$(mktemp -d "${TMPDIR:-/tmp}/sherpa-onnx-fw.XXXXXX") || return 1
  zip_path="$work_dir/$ZIP_ASSET_NAME"
  dest="$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME"

  if ! curl -L -f "${AUTH_ARGS[@]}" -o "$zip_path" "$download_url" 2>/dev/null; then
    echo -e "${RED}Error: Failed to download framework from $download_url${NC}" >&2
    rm -rf "$work_dir"
    return 1
  fi

  if ! file "$zip_path" 2>/dev/null | grep -q "Zip archive"; then
    echo -e "${RED}Error: Downloaded file is not a valid zip archive${NC}" >&2
    rm -rf "$work_dir"
    return 1
  fi

  echo -e "${YELLOW}[$DISPLAY_NAME] Extracting framework...${NC}" >&2
  unzip -q -o "$zip_path" -d "$work_dir"
  rm -f "$zip_path"

  # Normalize name: sherpa zip may contain sherpa-onnx.xcframework
  if [ "$slug" = "sherpa-onnx" ] && [ -d "$work_dir/sherpa-onnx.xcframework" ] && [ ! -d "$work_dir/sherpa_onnx.xcframework" ]; then
    mv "$work_dir/sherpa-onnx.xcframework" "$work_dir/sherpa_onnx.xcframework"
  fi

  if [ ! -d "$work_dir/$XCFRAMEWORK_NAME" ]; then
    echo -e "${RED}Error: Framework extraction failed ($XCFRAMEWORK_NAME)${NC}" >&2
    ls -la "$work_dir" 2>/dev/null | head -20 >&2 || true
    rm -rf "$work_dir"
    return 1
  fi

  if ! framework_valid "$slug" "$work_dir/$XCFRAMEWORK_NAME"; then
    echo -e "${RED}Error: Downloaded $DISPLAY_NAME framework is missing required libraries or headers.${NC}" >&2
    echo "Expected e.g. $work_dir/$XCFRAMEWORK_NAME/ios-arm64_x86_64-simulator/$HEADER_CHECK" >&2
    rm -rf "$work_dir"
    return 1
  fi

  # Swap only after the new copy is valid so a failed fetch never empties ios/Frameworks.
  backup=""
  if [ -d "$dest" ]; then
    backup="${dest}.old.$$"
    mv "$dest" "$backup"
  fi
  if ! mv "$work_dir/$XCFRAMEWORK_NAME" "$dest"; then
    echo -e "${RED}Error: Failed to install $DISPLAY_NAME into $dest${NC}" >&2
    if [ -n "$backup" ] && [ -d "$backup" ]; then
      mv "$backup" "$dest"
    fi
    rm -rf "$work_dir"
    return 1
  fi
  rm -rf "$backup" "$work_dir"
  if [ "$slug" = "ffmpeg" ]; then
    # The directory now holds this flavor only; the other flavor's stamp is stale.
    rm -f "$FRAMEWORKS_DIR/.framework-version-ffmpeg" "$FRAMEWORKS_DIR/.framework-version-ffmpeg-vsw"
  fi
  echo "$version" > "$VERSION_FILE"
  echo -e "${GREEN}[$DISPLAY_NAME] Framework v$version downloaded and extracted successfully${NC}" >&2
  return 0
}

# Main: download each framework that needs updating
for slug in "${FRAMEWORK_SLUGS[@]}"; do
  get_framework_config "$slug" || exit 1
  desired=$(get_desired_version "$slug")
  # Sherpa: always ensure desired version (from TAG or $1). FFmpeg: only if TAG is set.
  if [ -z "$desired" ]; then
    [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}[$DISPLAY_NAME] No IOS_RELEASE_TAG version, skipping.${NC}" >&2
    continue
  fi
  local_ver=$(get_local_framework_version "$slug")
  if [ "$local_ver" = "$desired" ] && [ "$FORCE_DOWNLOAD" != true ]; then
    [ "$INTERACTIVE" = true ] && echo -e "${GREEN}[$DISPLAY_NAME] Framework is already v$local_ver${NC}" >&2
    continue
  fi
  [ "$INTERACTIVE" = true ] && echo -e "${YELLOW}[$DISPLAY_NAME] Downloading v$desired...${NC}" >&2
  download_and_extract_framework "$slug" "$desired" || exit 1
done

if [ "$FORCE_FROM_ENV" = true ] && [ "$FORCE_DOWNLOAD" = true ]; then
  printf '%s\n' "$PROJECT_ROOT" > "$FORCE_SESSION_FILE"
fi

if [ "$INTERACTIVE" = true ]; then
  echo "" >&2
  echo -e "${GREEN}Framework setup complete!${NC}" >&2
  for slug in "${FRAMEWORK_SLUGS[@]}"; do
    get_framework_config "$slug" || true
    if [ -d "$FRAMEWORKS_DIR/$XCFRAMEWORK_NAME" ]; then
      echo "  $DISPLAY_NAME: $FRAMEWORKS_DIR/$XCFRAMEWORK_NAME" >&2
    fi
  done
  echo "" >&2
fi

post_process_ios_frameworks
exit 0
