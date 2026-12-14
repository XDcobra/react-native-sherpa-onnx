# Verifies that the libsherpa-onnx-c-api of SHERPA_VERIFY_LIBDIR is the one the sherpa-dependent host
# tests expect. Used twice by test/cpp/CMakeLists.txt: include()d at configure time (a failure stops
# the configure) and run as `cmake -P` by the ctest fixture sherpa_host_lib_verify (a failure fails the
# fixture, so no sherpa-dependent test runs), so every ctest run re-verifies, not only the configure.
#
# Inputs (-D variables or variables of the including scope):
#   SHERPA_VERIFY_REPO_ROOT   root of this SDK checkout
#   SHERPA_VERIFY_LIBDIR      directory with libsherpa-onnx-c-api, libsherpa-onnx-cxx-api, BUILD_INFO.txt
#   SHERPA_VERIFY_ORT_LIBDIR  directory with the libonnxruntime the library is run against
#   SHERPA_VERIFY_ORT_VERSION the ONNX Runtime version BUILD_INFO.txt must record; empty skips that
#                             check (an ORT override is in use)
# Checks: the patched headers exist in <libdir>/../include; the submodule checkout is at the commit this SDK commit records (the headers come from it);
# BUILD_INFO.txt records the same commit, platform=host, the sha256 of every file of
# third_party/sherpa-onnx-prebuilt/patches and the ONNX Runtime version. Sets
# SHERPA_VERIFIED_VERSION / SHERPA_VERIFIED_GIT_SHA1 / SHERPA_VERIFIED_GIT_DATE (from the submodule's
# version.cc, compared with the library by sherpa_lib_guard.cpp) and SHERPA_VERIFIED_SUMMARY.

set(_SHERPA_REBUILD_HINT
  "Rebuild it: third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh <out-dir> (then SHERPA_ONNX_HOST_LIBDIR=<out-dir>/lib).")

foreach(_v SHERPA_VERIFY_REPO_ROOT SHERPA_VERIFY_LIBDIR SHERPA_VERIFY_ORT_LIBDIR)
  if("${${_v}}" STREQUAL "")
    message(FATAL_ERROR "verify_sherpa_host_lib.cmake: ${_v} is not set.")
  endif()
endforeach()

set(_SHERPA_LIBDIR "${SHERPA_VERIFY_LIBDIR}")
foreach(_name sherpa-onnx-c-api sherpa-onnx-cxx-api)
  if(NOT EXISTS "${_SHERPA_LIBDIR}/lib${_name}.dylib" AND NOT EXISTS "${_SHERPA_LIBDIR}/lib${_name}.so")
    message(FATAL_ERROR "SHERPA_ONNX_HOST_LIBDIR=${_SHERPA_LIBDIR} has no lib${_name} (.dylib/.so). ${_SHERPA_REBUILD_HINT}")
  endif()
endforeach()
# The patched headers the tests compile against (build_sherpa_onnx_host.sh installs them next to lib/).
foreach(_h c-api.h cxx-api.h)
  if(NOT EXISTS "${_SHERPA_LIBDIR}/../include/sherpa-onnx/c-api/${_h}")
    message(FATAL_ERROR "${_SHERPA_LIBDIR}/../include/sherpa-onnx/c-api/${_h} is missing: the patched headers of the host build are needed so the tests do not compile against the submodule's unpatched structs. ${_SHERPA_REBUILD_HINT}")
  endif()
endforeach()
file(GLOB _SHERPA_ORT_LIBS "${SHERPA_VERIFY_ORT_LIBDIR}/libonnxruntime*")
if(NOT _SHERPA_ORT_LIBS)
  message(FATAL_ERROR "No libonnxruntime in ${SHERPA_VERIFY_ORT_LIBDIR} (SHERPA_ONNX_HOST_ORT_LIBDIR / host ORT of test/cpp/CMakeLists.txt).")
endif()

# The identity of the library: submodule commit + patches, as in the BUILD_INFO.txt of the prebuilts.
set(_SHERPA_SUBMODULE "${SHERPA_VERIFY_REPO_ROOT}/third_party/sherpa-onnx")
execute_process(
  COMMAND git rev-parse HEAD:third_party/sherpa-onnx
  WORKING_DIRECTORY "${SHERPA_VERIFY_REPO_ROOT}"
  OUTPUT_VARIABLE _SHERPA_RECORDED_SHA
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
if(_SHERPA_RECORDED_SHA STREQUAL "")
  message(FATAL_ERROR "Cannot read the third_party/sherpa-onnx commit (git rev-parse HEAD:third_party/sherpa-onnx), so the host library cannot be verified.")
endif()
# The tests include the headers of the checkout: it must be the recorded commit, not only the library.
execute_process(
  COMMAND git -C "${_SHERPA_SUBMODULE}" rev-parse HEAD
  OUTPUT_VARIABLE _SHERPA_CHECKOUT_SHA
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
if(NOT _SHERPA_CHECKOUT_SHA STREQUAL _SHERPA_RECORDED_SHA)
  message(FATAL_ERROR "third_party/sherpa-onnx is checked out at '${_SHERPA_CHECKOUT_SHA}' but this SDK commit records ${_SHERPA_RECORDED_SHA}: the tests would use the headers of another commit. Run: git submodule update --init third_party/sherpa-onnx")
endif()

set(_SHERPA_BUILD_INFO "${_SHERPA_LIBDIR}/BUILD_INFO.txt")
if(NOT EXISTS "${_SHERPA_BUILD_INFO}")
  message(FATAL_ERROR "${_SHERPA_BUILD_INFO} is missing: the library was not built by build_sherpa_onnx_host.sh, so its commit and patches are unknown. ${_SHERPA_REBUILD_HINT}")
endif()
file(STRINGS "${_SHERPA_BUILD_INFO}" _SHERPA_INFO_LINES)
set(_SHERPA_INFO_COMMIT "")
set(_SHERPA_INFO_ORT "")
set(_SHERPA_INFO_PLATFORM "")
set(_SHERPA_INFO_PATCHES "")
foreach(_ln IN LISTS _SHERPA_INFO_LINES)
  if(_ln MATCHES "^sherpa_onnx_commit=(.*)$")
    set(_SHERPA_INFO_COMMIT "${CMAKE_MATCH_1}")
  elseif(_ln MATCHES "^onnxruntime=(.*)$")
    set(_SHERPA_INFO_ORT "${CMAKE_MATCH_1}")
  elseif(_ln MATCHES "^platform=(.*)$")
    set(_SHERPA_INFO_PLATFORM "${CMAKE_MATCH_1}")
  elseif(_ln MATCHES "^patch=([^ ]+) sha256=([0-9a-f]+)$")
    list(APPEND _SHERPA_INFO_PATCHES "${CMAKE_MATCH_1}=${CMAKE_MATCH_2}")
  endif()
endforeach()
if(NOT _SHERPA_INFO_PLATFORM STREQUAL "host")
  message(FATAL_ERROR "${_SHERPA_BUILD_INFO}: platform is '${_SHERPA_INFO_PLATFORM}', not 'host': this is not a library of build_sherpa_onnx_host.sh. ${_SHERPA_REBUILD_HINT}")
endif()
if(NOT _SHERPA_INFO_COMMIT STREQUAL _SHERPA_RECORDED_SHA)
  message(FATAL_ERROR "${_SHERPA_BUILD_INFO}: libsherpa-onnx-c-api was built from commit '${_SHERPA_INFO_COMMIT}' but third_party/sherpa-onnx is at ${_SHERPA_RECORDED_SHA}. ${_SHERPA_REBUILD_HINT}")
endif()
file(GLOB _SHERPA_PATCH_FILES "${SHERPA_VERIFY_REPO_ROOT}/third_party/sherpa-onnx-prebuilt/patches/*.patch")
list(SORT _SHERPA_PATCH_FILES)
set(_SHERPA_WANT_PATCHES "")
foreach(_pf IN LISTS _SHERPA_PATCH_FILES)
  file(SHA256 "${_pf}" _pf_sha)
  get_filename_component(_pf_name "${_pf}" NAME)
  list(APPEND _SHERPA_WANT_PATCHES "${_pf_name}=${_pf_sha}")
endforeach()
list(SORT _SHERPA_INFO_PATCHES)
list(SORT _SHERPA_WANT_PATCHES)
if(NOT _SHERPA_INFO_PATCHES STREQUAL _SHERPA_WANT_PATCHES)
  message(FATAL_ERROR "${_SHERPA_BUILD_INFO}: the library was built with patches [${_SHERPA_INFO_PATCHES}] but third_party/sherpa-onnx-prebuilt/patches has [${_SHERPA_WANT_PATCHES}] (name=sha256). ${_SHERPA_REBUILD_HINT}")
endif()
if(NOT "${SHERPA_VERIFY_ORT_VERSION}" STREQUAL "")
  if(NOT _SHERPA_INFO_ORT STREQUAL SHERPA_VERIFY_ORT_VERSION)
    message(FATAL_ERROR "${_SHERPA_BUILD_INFO}: the library was built against ONNX Runtime '${_SHERPA_INFO_ORT}' but the host tests use ${SHERPA_VERIFY_ORT_VERSION} (third_party/onnxruntime_prebuilt/VERSIONS). ${_SHERPA_REBUILD_HINT}")
  endif()
  set(_SHERPA_ORT_NOTE "ONNX Runtime ${_SHERPA_INFO_ORT}")
else()
  set(_SHERPA_ORT_NOTE "ONNX Runtime version check skipped (SHERPA_ONNX_HOST_ORT_ROOT / SHERPA_ONNX_HOST_ORT_LIBDIR override; BUILD_INFO says '${_SHERPA_INFO_ORT}')")
endif()

# What the library must report at run time (sherpa_lib_guard.cpp): the strings of the submodule's
# version.cc, matched by their declaration so that a comment or another string cannot satisfy them.
file(READ "${_SHERPA_SUBMODULE}/sherpa-onnx/csrc/version.cc" _SHERPA_VERSION_CC)
set(SHERPA_VERIFIED_VERSION "")
set(SHERPA_VERIFIED_GIT_SHA1 "")
set(SHERPA_VERIFIED_GIT_DATE "")
if(_SHERPA_VERSION_CC MATCHES "static const char \\*version = \"([^\"]+)\";")
  set(SHERPA_VERIFIED_VERSION "${CMAKE_MATCH_1}")
endif()
if(_SHERPA_VERSION_CC MATCHES "static const char \\*sha1 = \"([^\"]+)\";")
  set(SHERPA_VERIFIED_GIT_SHA1 "${CMAKE_MATCH_1}")
endif()
if(_SHERPA_VERSION_CC MATCHES "static const char \\*date = \"([^\"]+)\";")
  set(SHERPA_VERIFIED_GIT_DATE "${CMAKE_MATCH_1}")
endif()
if(SHERPA_VERIFIED_VERSION STREQUAL "" OR SHERPA_VERIFIED_GIT_SHA1 STREQUAL "" OR SHERPA_VERIFIED_GIT_DATE STREQUAL "")
  message(FATAL_ERROR "Cannot read version / sha1 / date from third_party/sherpa-onnx/sherpa-onnx/csrc/version.cc.")
endif()

set(SHERPA_VERIFIED_SUMMARY
  "commit ${_SHERPA_RECORDED_SHA}, patches [${_SHERPA_INFO_PATCHES}], version ${SHERPA_VERIFIED_VERSION}, ${_SHERPA_ORT_NOTE}")
message(STATUS "sherpa host library verified: ${SHERPA_VERIFIED_SUMMARY}")
