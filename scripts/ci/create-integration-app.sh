#!/usr/bin/env bash
# Creates a fresh React Native app with the New Architecture enabled and installs the SDK into it.
# Used by .github/workflows/test-sdk-integration.yml and locally.
#
# Usage: scripts/ci/create-integration-app.sh <rn-version> <android|ios> <outdir>
#   <rn-version>  exact React Native version (e.g. 0.81.6)
#   <outdir>      the app is created at <outdir> (must not exist or be empty)
#
# SDK source (pick one):
#   SDK_PATH=/abs/path/to/sdk  install the SDK from a local checkout (npm symlinks it; run
#                              `yarn prepare` there first so lib/ exists)
#   (default)                  install `react-native-sherpa-onnx` from the currently configured
#                              npm/yarn registry (CI: the local Verdaccio)
# Other env: RN_CLI_VERSION overrides the CLI picked per RN version below.
#
# Pods are not installed here (needs bundler / the native build lock). For iOS run afterwards:
#   (cd <outdir>/ios && RCT_NEW_ARCH_ENABLED=1 pod install)
set -euo pipefail

RN_VERSION="${1:?usage: $0 <rn-version> <android|ios> <outdir>}"
PLATFORM="${2:?usage: $0 <rn-version> <android|ios> <outdir>}"
OUTDIR="${3:?usage: $0 <rn-version> <android|ios> <outdir>}"

case "$PLATFORM" in android | ios) ;; *) echo "platform must be android or ios" >&2; exit 2 ;; esac

# @react-native-community/cli version matching the RN line (the one RN itself depends on).
case "$RN_VERSION" in
  0.8[1-3].*) CLI_DEFAULT='20.0.0' ;;
  *) echo "untested React Native version: $RN_VERSION (tested: 0.81-0.83; set RN_CLI_VERSION and extend the case to try another)" >&2; exit 2 ;;
esac
CLI_VERSION="${RN_CLI_VERSION:-$CLI_DEFAULT}"

if [ -e "$OUTDIR" ] && [ -n "$(ls -A "$OUTDIR" 2>/dev/null)" ]; then
  echo "outdir $OUTDIR is not empty" >&2
  exit 2
fi
mkdir -p "$OUTDIR"
OUTDIR="$(cd "$OUTDIR" && pwd)"
APP_NAME="TestProject"
INIT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/rn-init.XXXXXX")"
trap 'rm -rf "$INIT_DIR"' EXIT

echo "==> RN ${RN_VERSION}, CLI ${CLI_VERSION}, platform ${PLATFORM}, out ${OUTDIR}"
(cd "$INIT_DIR" && echo "y" | npx --yes "@react-native-community/cli@${CLI_VERSION}" init "$APP_NAME" \
  --version "$RN_VERSION" --skip-install --skip-git-init)
rmdir "$OUTDIR"
mv "$INIT_DIR/$APP_NAME" "$OUTDIR"

cd "$OUTDIR"

# New Architecture on (the default from 0.76; set explicitly anyway).
if [ "$PLATFORM" = android ]; then
  if grep -q '^newArchEnabled=' android/gradle.properties; then
    sed -i.bak 's/^newArchEnabled=.*/newArchEnabled=true/' android/gradle.properties && rm -f android/gradle.properties.bak
  else
    printf '\nnewArchEnabled=true\n' >> android/gradle.properties
  fi
  grep '^newArchEnabled=' android/gradle.properties
fi

if [ -n "${SDK_PATH:-}" ]; then
  npm install --no-audit --no-fund
  npm install --no-audit --no-fund --legacy-peer-deps "file:${SDK_PATH}"
  echo "==> SDK installed from: $(readlink node_modules/react-native-sherpa-onnx || echo 'copy, not a symlink')"
else
  yarn install
  yarn add react-native-sherpa-onnx
fi
echo "==> Integration app ready at ${OUTDIR}"
