#!/usr/bin/env bash
# Fail unless the given Android shared libraries use the shared libc++.
#
# Usage: verify-android-cxx-shared.sh <lib.so>...        (needs ANDROID_NDK)
#
# Each library must list libc++_shared.so in NEEDED and must not define any
# libc++ or C++ ABI symbol of its own (that would be a statically linked libc++
# with its own std::type_info, so exceptions would not match across libraries).
set -euo pipefail

ndk="${ANDROID_NDK:-${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}}"
readelf="$(find "$ndk/toolchains/llvm/prebuilt" -path '*/bin/llvm-readelf' 2>/dev/null | head -1)"
nm="$(find "$ndk/toolchains/llvm/prebuilt" -path '*/bin/llvm-nm' 2>/dev/null | head -1)"
if [ -z "$readelf" ] || [ -z "$nm" ]; then
  echo "::error::llvm-readelf/llvm-nm not found under ANDROID_NDK ($ndk)"
  exit 1
fi

status=0
for lib in "$@"; do
  if [ ! -f "$lib" ]; then echo "::error::missing library: $lib"; status=1; continue; fi
  lib_status=0
  needed="$("$readelf" -d "$lib" | grep NEEDED || true)"
  if ! grep -q 'libc++_shared\.so' <<< "$needed"; then
    echo "::error::$lib does not list libc++_shared.so in NEEDED (static libc++?)"
    status=1; lib_status=1
  fi
  # Defined (not undefined) dynamic symbols that belong to libc++ / the C++ ABI.
  own="$("$nm" -D --defined-only "$lib" | grep -E ' (_ZNSt[0-9]|_ZTISt|_ZTSSt|__cxa_|__gxx_personality|_ZTVN10__cxxabiv)' | head -5 || true)"
  if [ -n "$own" ]; then
    echo "::error::$lib defines libc++/C++ ABI symbols itself:"
    echo "$own"
    status=1; lib_status=1
  fi
  if [ "$lib_status" = 0 ]; then echo "ok: $lib: libc++_shared.so NEEDED, no libc++ symbols of its own"; fi
done
exit "$status"
