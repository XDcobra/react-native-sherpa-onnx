#!/usr/bin/env bash
# Build sherpa-onnx for Android (all ABIs). Optional QNN (Qualcomm NPU) for arm64-v8a.
#
# Usage:
#   ./build_sherpa_onnx.sh              # Build without QNN (default; no QNN SDK required)
#   ./build_sherpa_onnx.sh --qnn        # Build with QNN for arm64-v8a (QNN headers: QNN_SDK_ROOT or the QNN_HEADERS archive)
#
# Requires: ANDROID_NDK (or ANDROID_NDK_HOME / ANDROID_NDK_ROOT).
# For --qnn: QNN_SDK_ROOT may point to a QAIRT SDK (or any directory with include/QNN/QnnInterface.h); when it is
# not set, the header-only archive of QNN_HEADERS (QAIRT 2.40.0.251030, ~400 KB) is downloaded and checked.
# BUILD_INFO.txt records qairt=<version of the headers>.
# Sherpa-onnx source: third_party/sherpa-onnx (submodule, or SHERPA_ONNX_SOURCE_DIR). The build runs in a
# scratch copy of that commit with patches/*.patch applied (SHERPA_ONNX_WORK_DIR; default
# third_party/sherpa-onnx-prebuilt/build_android_work/sherpa-onnx-source); the submodule is never modified.
#
# ONNX Runtime: Resolved in order (1) SHERPA_ONNXRUNTIME_LIB_DIR + INCLUDE_DIR if set,
# (2) third_party/onnxruntime_prebuilt/android-arm64-qnn-nnapi-xnnpack/ if present (output of build_onnxruntime_android_aar.sh),
# (3) GitHub Release (ort-android-qnn-v*). Layout: <base>/<abi>/lib/libonnxruntime.so, <base>/<abi>/headers/.

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
SHERPA_SUBMODULE="${SHERPA_ONNX_SOURCE_DIR:-$REPO_ROOT/third_party/sherpa-onnx}"
SHERPA_SRC="${SHERPA_ONNX_WORK_DIR:-$SCRIPT_DIR/build_android_work/sherpa-onnx-source}"
OUTPUT_BASE="$SCRIPT_DIR/android"
# Unstripped .so (pre install/strip) for Crashlytics/Play native-debug-symbols — not shipped in runtime zip/AAR.
SYMBOLS_OUTPUT_BASE="$SCRIPT_DIR/android-native-debug-symbols"
REQUIRED_SHERPA_SO="libsherpa-onnx-jni.so libsherpa-onnx-c-api.so libsherpa-onnx-cxx-api.so"
ORT_PREBUILT_ROOT=""
ORT_PREBUILT_ANDROID_BASE=""
ORT_PREBUILT_ANDROID_HEADERS=""
ONNXRUNTIME_VERSION=""
REQUIRED_ABIS="arm64-v8a armeabi-v7a x86 x86_64"

# Default: no QNN (build works without QNN SDK). API: Kotlin (data-class API for Kotlin apps).
ENABLE_QNN=OFF
# NNAPI is expected in every build: the SDK's ONNX Runtime has it, and a sherpa-onnx without it
# runs cpu silently. --no-nnapi skips the header and binary checks (a build for another ORT).
EXPECT_NNAPI=1
BUILD_KOTLIN_API=1
BUILD_JAVA_API=0
for arg in "$@"; do
    case "$arg" in
        --qnn|--enable-qnn) ENABLE_QNN=ON ;;
        --no-nnapi) EXPECT_NNAPI=0 ;;
        --kotlin) BUILD_KOTLIN_API=1; BUILD_JAVA_API=0 ;;
        --java) BUILD_KOTLIN_API=0; BUILD_JAVA_API=1 ;;
        --both) BUILD_KOTLIN_API=1; BUILD_JAVA_API=1 ;;
        -h|--help)
            echo "Usage: $0 [--qnn] [--no-nnapi] [--kotlin|--java|--both]"
            echo "  Build sherpa-onnx Android prebuilts (all ABIs)."
            echo "  --qnn    Enable Qualcomm NPU (QNN) for arm64-v8a. Uses QNN_SDK_ROOT, or the QNN_HEADERS header archive when it is not set."
            echo "  --no-nnapi Do not require NNAPI: skip the nnapi_provider_factory.h and built-library checks."
            echo "  --kotlin Build Kotlin API (default): data classes, WaveReader.readWave(), etc. For Kotlin/RN apps."
            echo "  --java   Build Java API only: Builder pattern. Use for Java consumers or Maven classifier 'java'."
            echo "  --both   Build both; output: classes.jar (Kotlin) + classes-java.jar (Java, for Maven classifier)."
            echo "  Default: build without QNN, Kotlin API. Kotlin build requires ANDROID_HOME (or ANDROID_SDK_ROOT)."
            exit 0
            ;;
    esac
done

if [ ! -d "$SHERPA_SUBMODULE" ] || [ ! -f "$SHERPA_SUBMODULE/build-android-arm64-v8a.sh" ]; then
    echo "Error: sherpa-onnx source not found at: $SHERPA_SUBMODULE"
    echo "Run: git submodule update --init third_party/sherpa-onnx"
    exit 1
fi
# The patches of patches/ go onto a scratch copy of the submodule commit; fail loudly if one does not apply.
source "$SCRIPT_DIR/prepare_sherpa_source.sh"
prepare_sherpa_source "$SHERPA_SUBMODULE" "$SHERPA_SRC" || exit 1
# A failed build must not leave the record of an earlier one next to its outputs.
rm -f "$OUTPUT_BASE/BUILD_INFO.txt"

# NDK: sherpa-onnx scripts use ANDROID_NDK; accept ANDROID_NDK_HOME/ANDROID_NDK_ROOT too
if [ -n "$ANDROID_NDK" ]; then
    export ANDROID_NDK
elif [ -n "$ANDROID_NDK_HOME" ]; then
    export ANDROID_NDK="$ANDROID_NDK_HOME"
elif [ -n "$ANDROID_NDK_ROOT" ]; then
    export ANDROID_NDK="$ANDROID_NDK_ROOT"
else
    echo "Error: Set ANDROID_NDK (or ANDROID_NDK_HOME / ANDROID_NDK_ROOT) to your Android NDK path."
    exit 1
fi

# With --qnn the QNN headers come from QNN_SDK_ROOT (a QAIRT SDK or any directory with
# include/QNN/QnnInterface.h) or, when it is not set, from the header archive named in QNN_HEADERS
# (QAIRT 2.40, the version upstream builds with; about 400 KB, checked against its sha256).
QNN_HEADERS_FILE="$SCRIPT_DIR/QNN_HEADERS"
QNN_HEADERS_VERSION_USED=""
if [ "$ENABLE_QNN" = ON ]; then
    [ -f "$QNN_HEADERS_FILE" ] || { echo "Error: --qnn needs $QNN_HEADERS_FILE (the version the QNN support is built against)."; exit 1; }
    # shellcheck disable=SC1090
    . "$QNN_HEADERS_FILE"
    if [ -z "${QNN_SDK_ROOT}" ]; then
        QNN_CACHE_DIR="${SHERPA_QNN_HEADERS_CACHE:-$SCRIPT_DIR/build_android_work/qnn-headers}"
        QNN_ARCHIVE="$QNN_CACHE_DIR/$QNN_HEADERS_ASSET"
        mkdir -p "$QNN_CACHE_DIR"
        if [ ! -f "$QNN_ARCHIVE" ] || [ "$(shasum -a 256 "$QNN_ARCHIVE" | cut -d' ' -f1)" != "$QNN_HEADERS_SHA256" ]; then
            echo "Downloading QNN headers $QNN_HEADERS_VERSION ($QNN_HEADERS_ASSET)"
            curl -sSfL -o "$QNN_ARCHIVE" "https://github.com/$QNN_HEADERS_REPO/releases/download/$QNN_HEADERS_TAG/$QNN_HEADERS_ASSET" \
                || { rm -f "$QNN_ARCHIVE"; echo "Error: cannot download the QNN headers. Set QNN_SDK_ROOT to a directory with include/QNN/QnnInterface.h."; exit 1; }
        fi
        if [ "$(shasum -a 256 "$QNN_ARCHIVE" | cut -d' ' -f1)" != "$QNN_HEADERS_SHA256" ]; then
            rm -f "$QNN_ARCHIVE"
            echo "Error: $QNN_HEADERS_ASSET does not match QNN_HEADERS_SHA256."
            exit 1
        fi
        rm -rf "$QNN_CACHE_DIR/extracted"
        mkdir -p "$QNN_CACHE_DIR/extracted"
        tar -xjf "$QNN_ARCHIVE" -C "$QNN_CACHE_DIR/extracted"
        QNN_INTERFACE_H="$(find "$QNN_CACHE_DIR/extracted" -path '*/include/QNN/QnnInterface.h' -type f | head -1)"
        if [ -z "$QNN_INTERFACE_H" ]; then
            rm -f "$QNN_ARCHIVE"
            echo "Error: $QNN_HEADERS_ASSET has no include/QNN/QnnInterface.h (unexpected archive layout; removed, run again to download it again)."
            exit 1
        fi
        QNN_SDK_ROOT="$(dirname "$(dirname "$(dirname "$QNN_INTERFACE_H")")")"
        QNN_HEADERS_VERSION_USED="$QNN_HEADERS_VERSION"
    else
        # An own header set: the QNN support is then not built against the version this SDK pins and tests.
        QNN_ROOT_VERSION="$(sed -n 's/^version: *//p' "$QNN_SDK_ROOT/sdk.yaml" 2>/dev/null | head -1)"
        if [ "${QNN_ROOT_VERSION:-unknown}" != "$QNN_HEADERS_VERSION" ]; then
            echo "WARNING: QNN_SDK_ROOT=$QNN_SDK_ROOT has QAIRT version '${QNN_ROOT_VERSION:-unknown (no sdk.yaml)}', not the $QNN_HEADERS_VERSION this SDK pins (QNN_HEADERS)." >&2
            echo "WARNING: the QNN support is compiled against those headers (struct layouts differ between QAIRT versions) and BUILD_INFO.txt records qairt=${QNN_ROOT_VERSION:-unknown}." >&2
            echo "WARNING: unset QNN_SDK_ROOT to build against the pinned QNN_HEADERS archive." >&2
        fi
    fi
    if [ ! -d "${QNN_SDK_ROOT}" ] || [ ! -f "${QNN_SDK_ROOT}/include/QNN/QnnInterface.h" ]; then
        echo "Error: --qnn needs QNN_SDK_ROOT to contain include/QNN/QnnInterface.h (or leave it unset to use the QNN_HEADERS archive)."
        echo "See: https://k2-fsa.github.io/sherpa/onnx/qnn/build.html"
        exit 1
    fi
    export QNN_SDK_ROOT
fi

echo "ANDROID_NDK: $ANDROID_NDK"
echo "sherpa-onnx source: $SHERPA_SRC"
echo "Output base: $OUTPUT_BASE"
echo "Native debug symbols output: $SYMBOLS_OUTPUT_BASE"
echo "QNN: $ENABLE_QNN"
if [ "$ENABLE_QNN" = ON ]; then
    echo "QNN_SDK_ROOT: $QNN_SDK_ROOT"
fi
echo ""

# Load VERSIONS for ONNXRUNTIME_VERSION (needed for staging paths and release tag).
VERSIONS_FILE="$REPO_ROOT/third_party/onnxruntime_prebuilt/VERSIONS"
TAG_FILE="$REPO_ROOT/third_party/onnxruntime_prebuilt/ANDROID_RELEASE_TAG"
if [ -f "$VERSIONS_FILE" ]; then
    set -a
    source "$VERSIONS_FILE"
    set +a
fi

# Helper: check if "android" layout is complete (per-abi lib + headers). Sets ORT_PREBUILT_ANDROID_BASE and ORT_PREBUILT_ANDROID_HEADERS if valid.
check_android_layout() {
    local base="$1"
    local headers_dir="$2"
    if [ -z "$base" ] || [ ! -d "$base" ]; then return 1; fi
    if [ -z "$headers_dir" ] || [ ! -d "$headers_dir" ]; then return 1; fi
    for abi in $REQUIRED_ABIS; do
        if [ ! -f "$base/$abi/lib/libonnxruntime.so" ]; then return 1; fi
    done
    ORT_PREBUILT_ANDROID_BASE="$base"
    ORT_PREBUILT_ANDROID_HEADERS="$headers_dir"
    return 0
}

# Tier 1: Use SHERPA_ONNXRUNTIME_LIB_DIR / SHERPA_ONNXRUNTIME_INCLUDE_DIR if both are set (layout: <LIB_DIR>/<abi>/lib, <INCLUDE_DIR> = headers).
if [ -n "$SHERPA_ONNXRUNTIME_LIB_DIR" ] || [ -n "$SHERPA_ONNXRUNTIME_INCLUDE_DIR" ]; then
    if [ -z "$SHERPA_ONNXRUNTIME_LIB_DIR" ] || [ -z "$SHERPA_ONNXRUNTIME_INCLUDE_DIR" ]; then
        echo "Error: Set both SHERPA_ONNXRUNTIME_LIB_DIR and SHERPA_ONNXRUNTIME_INCLUDE_DIR (see third_party/onnxruntime_prebuilt/build_onnxruntime_android_aar.sh)."
        exit 1
    fi
    if [ -z "$ONNXRUNTIME_VERSION" ]; then
        echo "Error: VERSIONS file (ONNXRUNTIME_VERSION) required when using SHERPA_ONNXRUNTIME_LIB_DIR / SHERPA_ONNXRUNTIME_INCLUDE_DIR."
        exit 1
    fi
    if check_android_layout "$SHERPA_ONNXRUNTIME_LIB_DIR" "$SHERPA_ONNXRUNTIME_INCLUDE_DIR"; then
        echo "Using ONNX Runtime from SHERPA_ONNXRUNTIME_LIB_DIR / SHERPA_ONNXRUNTIME_INCLUDE_DIR"
        # The values now live in ORT_PREBUILT_ANDROID_BASE / ORT_PREBUILT_ANDROID_HEADERS.
        # Upstream build-android-*.sh reads the same variable names, but as the lib dir of
        # one ABI; left exported, they point cmake at the wrong directory.
        unset SHERPA_ONNXRUNTIME_LIB_DIR SHERPA_ONNXRUNTIME_INCLUDE_DIR
    else
        echo "Error: SHERPA_ONNXRUNTIME_LIB_DIR must contain <abi>/lib/libonnxruntime.so for each ABI ($REQUIRED_ABIS); SHERPA_ONNXRUNTIME_INCLUDE_DIR must be the headers directory."
        exit 1
    fi
fi

# Tier 2: If no env layout, use build output of build_onnxruntime_android_aar.sh if present.
if [ -z "$ORT_PREBUILT_ANDROID_BASE" ]; then
    ORT_ANDROID_LOCAL="$REPO_ROOT/third_party/onnxruntime_prebuilt/android-arm64-qnn-nnapi-xnnpack"
    if [ -d "$ORT_ANDROID_LOCAL" ]; then
        HEADERS_CANDIDATE="$ORT_ANDROID_LOCAL/arm64-v8a/headers"
        if [ ! -d "$HEADERS_CANDIDATE" ]; then
            HEADERS_CANDIDATE="$ORT_ANDROID_LOCAL/armeabi-v7a/headers"
        fi
        if check_android_layout "$ORT_ANDROID_LOCAL" "$HEADERS_CANDIDATE"; then
            if [ -z "$ONNXRUNTIME_VERSION" ]; then
                echo "Error: VERSIONS file (ONNXRUNTIME_VERSION) required when using third_party/onnxruntime_prebuilt/android-arm64-qnn-nnapi-xnnpack/."
                exit 1
            fi
            echo "Using ONNX Runtime from third_party/onnxruntime_prebuilt/android-arm64-qnn-nnapi-xnnpack/"
        fi
    fi
fi

# Tier 3: Fallback to this repo's GitHub Release (ort-android-qnn-v*).
if [ -z "$ORT_PREBUILT_ANDROID_BASE" ] && [ -z "$ORT_PREBUILT_ROOT" ]; then
    RELEASE_TAG=""
    if [ -f "$TAG_FILE" ]; then
        RELEASE_TAG=$(grep -v '^#' "$TAG_FILE" | grep -v '^[[:space:]]*$' | head -1 | tr -d '\r\n')
    fi
    if [ -z "$RELEASE_TAG" ] && [ -f "$VERSIONS_FILE" ]; then
        ORT_BN="${ORT_BUILD_NUMBER:-1}"
        RELEASE_TAG="ort-android-qnn-v${ONNXRUNTIME_VERSION}-qnn${QNN_SDK_VERSION}-${ORT_BN}"
    fi
    if [ -n "$RELEASE_TAG" ]; then
        REPO_SLUG="${GITHUB_REPOSITORY:-}"
        if [ -z "$REPO_SLUG" ]; then
            REPO_SLUG=$(git -C "$REPO_ROOT" remote get-url origin 2>/dev/null | sed -E 's|.*github\.com[:/]([^/]+/[^/]+)(\.git)?$|\1|' || true)
        fi
        if [ -z "$REPO_SLUG" ]; then
            echo "Error: Cannot determine GitHub repo (set GITHUB_REPOSITORY or run from a git clone with remote origin). Required to download ONNX Runtime release $RELEASE_TAG."
            exit 1
        fi
        ORT_URL="https://github.com/${REPO_SLUG}/releases/download/${RELEASE_TAG}/onnxruntime-android-qnn.zip"
        ORT_EXTRACT="$SHERPA_SRC/ort-prebuilt-qnn-$$"
        if ! curl -sSfL -o "$SHERPA_SRC/ort-prebuilt-qnn.zip" "$ORT_URL"; then
            rm -f "$SHERPA_SRC/ort-prebuilt-qnn.zip"
            echo "Error: Failed to download ONNX Runtime Android+QNN release from GitHub."
            echo "  Tag: $RELEASE_TAG"
            echo "  URL: $ORT_URL"
            echo "  Build and publish the release (e.g. run the Build ONNX Runtime (Android + QNN) workflow) or use local prebuilts: set SHERPA_ONNXRUNTIME_LIB_DIR/INCLUDE_DIR or run third_party/onnxruntime_prebuilt/build_onnxruntime_android_aar.sh."
            exit 1
        fi
        mkdir -p "$ORT_EXTRACT"
        if ! unzip -o -q "$SHERPA_SRC/ort-prebuilt-qnn.zip" -d "$ORT_EXTRACT"; then
            rm -f "$SHERPA_SRC/ort-prebuilt-qnn.zip"
            rm -rf "$ORT_EXTRACT"
            echo "Error: Failed to extract onnxruntime-android-qnn.zip (corrupt or unexpected layout)."
            exit 1
        fi
        rm -f "$SHERPA_SRC/ort-prebuilt-qnn.zip"
        ORT_PREBUILT_ROOT="$ORT_EXTRACT"
        echo "Using ONNX Runtime from release $RELEASE_TAG"
    fi
fi

# With --qnn we must have ORT prebuilts (from env, local android/, or GitHub).
if [ "$ENABLE_QNN" = ON ] && [ -z "$ORT_PREBUILT_ROOT" ] && [ -z "$ORT_PREBUILT_ANDROID_BASE" ]; then
    echo "Error: QNN build requires ONNX Runtime Android+QNN. Set SHERPA_ONNXRUNTIME_LIB_DIR and SHERPA_ONNXRUNTIME_INCLUDE_DIR, or run third_party/onnxruntime_prebuilt/build_onnxruntime_android_aar.sh, or publish the GitHub Release (ANDROID_RELEASE_TAG / VERSIONS) and retry."
    exit 1
fi

# SHERPA_ONNX_ONNXRUNTIME_VERSION is the ORT pin passed to upstream
# build-android-*.sh (directory under the ABI build dir, linker input, ELF
# VERS_* recorded in libsherpa-onnx-*.so). Must match the runtime AAR
# (third_party/onnxruntime_prebuilt/VERSIONS). Unset, upstream uses its
# own default and may wget a different ORT.
if [ -z "$ONNXRUNTIME_VERSION" ]; then
    echo "Error: ONNXRUNTIME_VERSION unset. Pin it in third_party/onnxruntime_prebuilt/VERSIONS."
    exit 1
fi
export SHERPA_ONNX_ONNXRUNTIME_VERSION="$ONNXRUNTIME_VERSION"
# The upstream build-android-*.sh also honour SHERPA_ONNX_ONNXRUNTIME_ROOT and then bypass the
# ORT staged below (and the header staging for NNAPI): never inherit it from the environment.
unset SHERPA_ONNX_ONNXRUNTIME_ROOT
echo "Linking sherpa-onnx against ONNX Runtime $ONNXRUNTIME_VERSION (SHERPA_ONNX_ONNXRUNTIME_VERSION)"
echo ""

# ABI -> build script name -> build dir (relative to sherpa-onnx)
# build script is run from SHERPA_SRC; install dir is SHERPA_SRC/<build_dir>/install/lib
build_abi() {
    local ABI=$1
    local SCRIPT=$2
    local BUILD_DIR=$3

    echo "===== Building sherpa-onnx for $ABI ====="

    # Lay out ONNX Runtime so sherpa-onnx finds it (no onnxruntime-libs download).
    if [ -n "$ONNXRUNTIME_VERSION" ]; then
        mkdir -p "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/jni/$ABI"
        mkdir -p "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers"
        if [ -n "$ORT_PREBUILT_ANDROID_BASE" ]; then
            cp "$ORT_PREBUILT_ANDROID_BASE/$ABI/lib/libonnxruntime.so" "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/jni/$ABI/"
            cp -R "$ORT_PREBUILT_ANDROID_HEADERS/"* "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/"
            # Sherpa uses #include "onnxruntime_cxx_api.h" and SHERPA_ONNXRUNTIME_INCLUDE_DIR=.../headers/
            # ORT layout is headers/onnxruntime/core/session/onnxruntime_cxx_api.h --> copy session/*.h into headers/ so the include resolves
            if [ -d "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/onnxruntime/core/session" ]; then
                cp -n "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/onnxruntime/core/session/"*.h "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/" 2>/dev/null || true
            fi
        elif [ -n "$ORT_PREBUILT_ROOT" ]; then
            cp "$ORT_PREBUILT_ROOT/$ONNXRUNTIME_VERSION/jni/$ABI/libonnxruntime.so" "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/jni/$ABI/"
            cp -R "$ORT_PREBUILT_ROOT/$ONNXRUNTIME_VERSION/headers/"* "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/"
            if [ -d "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/onnxruntime/core/session" ]; then
                cp -n "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/onnxruntime/core/session/"*.h "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers/" 2>/dev/null || true
            fi
        fi
        # sherpa-onnx compiles its NNAPI path only when "nnapi_provider_factory.h" is at the top of the header
        # directory (session.cc: __has_include); the ONNX Runtime layout keeps it in onnxruntime/core/providers/nnapi/.
        # Without this copy the build silently leaves NNAPI out ("This onnxruntime has no NNAPI support").
        ORT_STAGED_HEADERS="$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/headers"
        if [ -f "$ORT_STAGED_HEADERS/onnxruntime/core/providers/nnapi/nnapi_provider_factory.h" ]; then
            cp -n "$ORT_STAGED_HEADERS/onnxruntime/core/providers/nnapi/nnapi_provider_factory.h" "$ORT_STAGED_HEADERS/"
        fi
        if [ "$EXPECT_NNAPI" = 1 ] && [ ! -f "$ORT_STAGED_HEADERS/nnapi_provider_factory.h" ]; then
            echo "Error: nnapi_provider_factory.h is neither at the top of $ORT_STAGED_HEADERS nor in onnxruntime/core/providers/nnapi/."
            echo "  sherpa-onnx would build without its NNAPI path and run cpu silently. Use an ONNX Runtime build with NNAPI headers, or pass --no-nnapi."
            exit 1
        fi
        if [ ! -f "$SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/jni/$ABI/libonnxruntime.so" ]; then
            echo "Error: staged libonnxruntime.so missing at $SHERPA_SRC/$BUILD_DIR/$ONNXRUNTIME_VERSION/jni/$ABI/"
            echo "Upstream would wget csukuangfj $ONNXRUNTIME_VERSION; refuse to link a mismatched ORT."
            exit 1
        fi
    fi

    export BUILD_SHARED_LIBS=ON
    export SHERPA_ONNX_ENABLE_JNI=ON
    export SHERPA_ONNX_ENABLE_C_API=ON
    export SHERPA_ONNX_ENABLE_TTS=ON
    # OFF: we only need shared libs for the RN SDK; ON would build CLI executables (sherpa-onnx-offline etc.) which we do not use. See https://k2-fsa.github.io/sherpa/onnx/qnn/build.html
    export SHERPA_ONNX_ENABLE_BINARY=OFF
    export SHERPA_ONNX_ENABLE_RKNN=OFF
    if [ "$ABI" = "arm64-v8a" ]; then
        export SHERPA_ONNX_ENABLE_QNN="$ENABLE_QNN"
    else
        export SHERPA_ONNX_ENABLE_QNN=OFF
    fi

    # The upstream wrapper can exit 0 after a failed cmake step; stale libraries from an earlier
    # run must not be copied as new.
    rm -rf "$SHERPA_SRC/$BUILD_DIR/install"
    for so in $REQUIRED_SHERPA_SO; do rm -f "$SHERPA_SRC/$BUILD_DIR/lib/$so"; done

    (cd "$SHERPA_SRC" && ./"$SCRIPT") || { echo "Build failed for $ABI"; return 1; }

    local INSTALL_LIB="$SHERPA_SRC/$BUILD_DIR/install/lib"
    local BUILD_LIB="$SHERPA_SRC/$BUILD_DIR/lib"
    local DST_LIB="$OUTPUT_BASE/$ABI/lib"
    local DST_SYMBOLS="$SYMBOLS_OUTPUT_BASE/$ABI"
    mkdir -p "$DST_LIB" "$DST_SYMBOLS"
    for so in $REQUIRED_SHERPA_SO; do
        if [ -f "$INSTALL_LIB/$so" ]; then
            cp -v "$INSTALL_LIB/$so" "$DST_LIB/"
        else
            echo "Error: stripped $so missing at $INSTALL_LIB/$so"
            exit 1
        fi
        # Unstripped (before make install/strip) — same BuildID as stripped runtime .so.
        if [ -f "$BUILD_LIB/$so" ]; then
            cp -v "$BUILD_LIB/$so" "$DST_SYMBOLS/"
        else
            echo "Error: unstripped $so missing at $BUILD_LIB/$so"
            exit 1
        fi
    done
    # Without the shared libc++ (the cmake shim of .github/scripts/android-cmake-shared-stl.sh on PATH)
    # each library has its own std::type_info and the SDK cannot catch engine exceptions.
    "$REPO_ROOT/.github/scripts/verify-android-cxx-shared.sh" "$DST_LIB/libsherpa-onnx-jni.so" "$DST_LIB/libsherpa-onnx-c-api.so" "$DST_LIB/libsherpa-onnx-cxx-api.so" \
        || { echo "Error: $ABI sherpa-onnx libraries do not use the shared libc++."; echo "  Put the shim first on PATH: export PATH=\"\$(.github/scripts/android-cmake-shared-stl.sh /tmp/cmake-shared-stl):\$PATH\""; exit 1; }
    if [ "$EXPECT_NNAPI" = 1 ]; then
        # The strings prove the NNAPI path is in the binary (see the script for what it looks for).
        "$REPO_ROOT/.github/scripts/verify-android-nnapi.sh" "$DST_LIB/libsherpa-onnx-jni.so" "$DST_LIB/libsherpa-onnx-c-api.so" \
            || { echo "Error: $ABI sherpa-onnx libraries were built without NNAPI."; exit 1; }
    fi
    # SHERPA_ONNX_THROW_ON_FATAL (patch 0003): its error text must be in the engine libraries.
    "$REPO_ROOT/.github/scripts/verify-sherpa-throw-on-fatal.sh" "$DST_LIB/libsherpa-onnx-jni.so" "$DST_LIB/libsherpa-onnx-c-api.so" \
        || { echo "Error: $ABI sherpa-onnx libraries were built without SHERPA_ONNX_THROW_ON_FATAL."; exit 1; }
    echo "Copied stripped .so files to $DST_LIB"
    echo "Copied unstripped .so files to $DST_SYMBOLS"

    # The SDK's JNI must compile against the C headers of the same sherpa-onnx source as these
    # libraries: a different config struct layout gives a null recognizer or memory corruption.
    local DST_INCLUDE="$OUTPUT_BASE/include/sherpa-onnx/c-api"
    mkdir -p "$DST_INCLUDE"
    cp -v "$SHERPA_SRC/sherpa-onnx/c-api/c-api.h" "$SHERPA_SRC/sherpa-onnx/c-api/cxx-api.h" "$DST_INCLUDE/"

    # Fail the build if sherpa was still linked against a different ORT symbol version.
    local _jni="$DST_LIB/libsherpa-onnx-jni.so"
    if [ -f "$_jni" ]; then
        local _nm=""
        _nm="$(find "$ANDROID_NDK/toolchains/llvm/prebuilt" -path '*/bin/llvm-nm' 2>/dev/null | head -1)"
        if [ -z "$_nm" ] && command -v llvm-nm >/dev/null 2>&1; then
            _nm="$(command -v llvm-nm)"
        fi
        if [ -n "$_nm" ]; then
            local _sym
            _sym="$("$_nm" -D "$_jni" | grep ' OrtGetApiBase' || true)"
            echo "  OrtGetApiBase in libsherpa-onnx-jni.so: ${_sym:-<missing>}"
            if ! echo "$_sym" | grep -q "VERS_${ONNXRUNTIME_VERSION}"; then
                echo "Error: libsherpa-onnx-jni.so was not linked against ORT $ONNXRUNTIME_VERSION."
                echo "  expected: U OrtGetApiBase@VERS_${ONNXRUNTIME_VERSION}"
                echo "  got:      ${_sym:-<none>}"
                echo "  Check SHERPA_ONNX_ONNXRUNTIME_VERSION and that $BUILD_DIR/$ONNXRUNTIME_VERSION/jni/$ABI/libonnxruntime.so is our AAR, not csukuangfj."
                exit 1
            fi
        else
            echo "Warning: llvm-nm not found; skip OrtGetApiBase version check for $ABI"
        fi
    fi
    echo ""
}

cd "$SHERPA_SRC"

build_abi "arm64-v8a"   "build-android-arm64-v8a.sh"   "build-android-arm64-v8a"
build_abi "armeabi-v7a" "build-android-armv7-eabi.sh"  "build-android-armv7-eabi"
build_abi "x86"         "build-android-x86.sh"        "build-android-x86"
build_abi "x86_64"      "build-android-x86-64.sh"      "build-android-x86-64"

# Build sherpa-onnx API (classes.jar). Default: Kotlin API (data-class style for Kotlin/RN apps).
# Optional: --java (Java Builder API only) or --both (Kotlin --> classes.jar, Java --> classes-java.jar for Maven classifier).
# Maven (from 2.0.1-2): default = native-only; classifier "kotlin" / "java" for fat API AARs.
JAVA_API_DIR="$SHERPA_SRC/sherpa-onnx/java-api"
KOTLIN_API_BUILD_DIR="$SCRIPT_DIR/kotlin-api-build"
OUT_JAVA_DIR="$OUTPUT_BASE/java"
mkdir -p "$OUT_JAVA_DIR"

if [ "$BUILD_KOTLIN_API" = 1 ]; then
  echo "===== Building sherpa-onnx Kotlin API (classes.jar) ====="
  if [ -z "${ANDROID_HOME}" ] && [ -z "${ANDROID_SDK_ROOT}" ]; then
    echo "Warning: ANDROID_HOME (or ANDROID_SDK_ROOT) not set; Kotlin API needs android.jar. Skipping Kotlin API."
  elif [ -d "$KOTLIN_API_BUILD_DIR" ] && [ -f "$KOTLIN_API_BUILD_DIR/build.gradle" ]; then
    (cd "$REPO_ROOT" && ./gradlew -p third_party/sherpa-onnx-prebuilt/kotlin-api-build jar --no-daemon -q) || { echo "Warning: Kotlin API Gradle build failed."; }
    if [ -f "$KOTLIN_API_BUILD_DIR/build/libs/classes.jar" ]; then
      cp -v "$KOTLIN_API_BUILD_DIR/build/libs/classes.jar" "$OUT_JAVA_DIR/classes.jar"
      echo "Copied Kotlin API to $OUT_JAVA_DIR/classes.jar"
    fi
  else
    echo "Warning: $KOTLIN_API_BUILD_DIR not found; skipping Kotlin API."
  fi
fi

if [ "$BUILD_JAVA_API" = 1 ]; then
  echo "===== Building sherpa-onnx Java API (Builder style) ====="
  if [ -f "$JAVA_API_DIR/Makefile" ]; then
    (cd "$JAVA_API_DIR" && make clean 2>/dev/null; make -j1) || { echo "Warning: Java API build failed (need javac)."; }
    if [ -f "$JAVA_API_DIR/build/sherpa-onnx.jar" ]; then
      if [ "$BUILD_KOTLIN_API" = 1 ]; then
        cp -v "$JAVA_API_DIR/build/sherpa-onnx.jar" "$OUT_JAVA_DIR/classes-java.jar"
        echo "Copied Java API to $OUT_JAVA_DIR/classes-java.jar (use Maven classifier 'java')"
      else
        cp -v "$JAVA_API_DIR/build/sherpa-onnx.jar" "$OUT_JAVA_DIR/classes.jar"
        echo "Copied Java API to $OUT_JAVA_DIR/classes.jar"
      fi
    fi
  else
    echo "Warning: $JAVA_API_DIR/Makefile not found; skipping Java API."
  fi
fi

[ -n "$ORT_PREBUILT_ROOT" ] && [ -d "$ORT_PREBUILT_ROOT" ] && rm -rf "$ORT_PREBUILT_ROOT"

# The Gradle build verifies this record (commit = the one the SDK records) before it uses the outputs.
# With QNN, the QAIRT version the QNN support is compiled against (its sdk.yaml): the runtime
# libraries the app ships must be this version or newer (and match the context binaries).
QAIRT_INFO=()
if [ "$ENABLE_QNN" = ON ]; then
    QAIRT_VERSION="$(sed -n 's/^version: *//p' "$QNN_SDK_ROOT/sdk.yaml" 2>/dev/null | head -1)"
    [ -n "$QAIRT_VERSION" ] || QAIRT_VERSION="$QNN_HEADERS_VERSION_USED"
    QAIRT_BUILD_ID="$(sed -n 's/^build_id: *//p' "$QNN_SDK_ROOT/sdk.yaml" 2>/dev/null | head -1)"
    QAIRT_INFO=("qairt=${QAIRT_VERSION:-unknown}")
    [ -n "$QAIRT_BUILD_ID" ] && QAIRT_INFO+=("qairt_build_id=$QAIRT_BUILD_ID")
fi
write_sherpa_build_info "$OUTPUT_BASE/BUILD_INFO.txt" "platform=android" "onnxruntime=$ONNXRUNTIME_VERSION" "qnn=$ENABLE_QNN" "${QAIRT_INFO[@]}"
echo "Build record: $OUTPUT_BASE/BUILD_INFO.txt"

echo "Done. Prebuilts are in $OUTPUT_BASE/<abi>/lib/ and $OUTPUT_BASE/java/ (classes.jar [Kotlin] and/or classes-java.jar [Java])"
echo "For the RN SDK: nothing to copy. The Gradle build reads $OUTPUT_BASE (android/<abi>/lib, android/include, BUILD_INFO.txt) itself."
