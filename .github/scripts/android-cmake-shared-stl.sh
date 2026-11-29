#!/usr/bin/env bash
# Make every CMake configure in the current job use ANDROID_STL=c++_shared.
#
# Usage: android-cmake-shared-stl.sh <shim-dir>
#
# The upstream sherpa-onnx Android scripts default to c++_static and offer no
# hook to change it. ONNX Runtime's build script takes no STL option either.
# This writes a small `cmake` wrapper into <shim-dir>; put <shim-dir> first on
# PATH and every `cmake` configure run adds -DANDROID_STL=c++_shared. Build,
# install, -E and -P invocations pass through unchanged. If a run already sets
# ANDROID_STL itself, the wrapper adds nothing.
set -euo pipefail

shim_dir="${1:?usage: $0 <shim-dir>}"
mkdir -p "$shim_dir"
shim_dir="$(cd "$shim_dir" && pwd)"

cat > "$shim_dir/cmake" <<'SHIM'
#!/usr/bin/env bash
set -euo pipefail
self_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
real=""
IFS=: read -ra path_entries <<< "$PATH"
for entry in "${path_entries[@]}"; do
  [ "$entry" = "$self_dir" ] && continue
  if [ -x "$entry/cmake" ]; then real="$entry/cmake"; break; fi
done
if [ -z "$real" ]; then echo "cmake shim: real cmake not found on PATH" >&2; exit 127; fi

extra=()
configure=1
has_stl=0
for arg in "$@"; do
  case "$arg" in
    --build|--install|--open|--version|--help*|-E|-P|--preset|--workflow) configure=0 ;;
    -DANDROID_STL=*) has_stl=1 ;;
  esac
done
if [ "$configure" = 1 ] && [ "$has_stl" = 0 ]; then
  extra=(-DANDROID_STL=c++_shared)
fi
exec "$real" "${extra[@]}" "$@"
SHIM
chmod +x "$shim_dir/cmake"
echo "$shim_dir"
