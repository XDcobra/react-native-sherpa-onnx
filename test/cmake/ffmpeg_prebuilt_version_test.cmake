# A local FFmpeg build (third_party/ffmpeg_prebuilt/android) is linked only when
# its version is the one the build expects. Run with:
#   cmake -P test/cmake/ffmpeg_prebuilt_version_test.cmake
cmake_minimum_required(VERSION 3.22)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${REPO_ROOT}/android/src/main/cpp/cmake/FfmpegPrebuiltVersion.cmake")

if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(WORK "$ENV{TMPDIR}/ffmpeg-prebuilt-version-test")
else()
    set(WORK "/tmp/ffmpeg-prebuilt-version-test")
endif()
file(REMOVE_RECURSE "${WORK}")

set(FAILED 0)
function(expect_equal what actual expected)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(SEND_ERROR "FAIL ${what}: got '${actual}', expected '${expected}'")
    else()
        message(STATUS "ok   ${what}")
    endif()
endfunction()

# A fake prebuilt: only the headers the check reads.
function(make_prebuilt dir version_define)
    file(MAKE_DIRECTORY "${dir}/include/libavcodec" "${dir}/include/libavutil")
    file(WRITE "${dir}/include/libavcodec/avcodec.h" "/* stub */\n")
    if(NOT "${version_define}" STREQUAL "")
        file(WRITE "${dir}/include/libavutil/ffversion.h"
             "#ifndef AVUTIL_FFVERSION_H\n#define AVUTIL_FFVERSION_H\n#define FFMPEG_VERSION \"${version_define}\"\n#endif\n")
    endif()
endfunction()

# --- version parsing -------------------------------------------------------
sherpa_ffmpeg_version_core("n8.1.3" v)
expect_equal("n8.1.3" "${v}" "8.1.3")
sherpa_ffmpeg_version_core("9.1-2" v)
expect_equal("9.1-2" "${v}" "9.1")
sherpa_ffmpeg_version_core("ffmpeg-android-v8.1.3-2" v)
expect_equal("tag" "${v}" "8.1.3")
sherpa_ffmpeg_version_core("ffmpeg-vsw-android-v9.1-2" v)
expect_equal("vsw tag" "${v}" "9.1")

# --- expected version: the Gradle value, else the tag file ----------------
set(ROOT "${WORK}/root")
file(MAKE_DIRECTORY "${ROOT}/third_party/ffmpeg_prebuilt")
file(WRITE "${ROOT}/third_party/ffmpeg_prebuilt/ANDROID_RELEASE_TAG" "# comment\nffmpeg-android-v9.1-2\n")
file(WRITE "${ROOT}/third_party/ffmpeg_prebuilt/ANDROID_VSW_RELEASE_TAG" "ffmpeg-vsw-android-v8.1.3-2\n")
unset(SHERPA_ONNX_FFMPEG_VERSION)
sherpa_ffmpeg_expected_version("${ROOT}" "" v)
expect_equal("expected from the tag file" "${v}" "9.1")
sherpa_ffmpeg_expected_version("${ROOT}" ON v)
expect_equal("expected from the vsw tag file" "${v}" "8.1.3")
set(SHERPA_ONNX_FFMPEG_VERSION "8.1.3-2")
sherpa_ffmpeg_expected_version("${ROOT}" "" v)
expect_equal("expected from the Gradle value" "${v}" "8.1.3")
unset(SHERPA_ONNX_FFMPEG_VERSION)

# --- a matching prebuilt is used ------------------------------------------
make_prebuilt("${WORK}/match" "n9.1")
sherpa_ffmpeg_prebuilt_usable("${WORK}/match" "9.1" "" use msg)
expect_equal("matching prebuilt is used" "${use}" "TRUE")
expect_equal("matching prebuilt has no message" "${msg}" "")

make_prebuilt("${WORK}/match_patch" "8.1.3")
sherpa_ffmpeg_prebuilt_usable("${WORK}/match_patch" "8.1.3" "" use msg)
expect_equal("matching x.y.z prebuilt is used" "${use}" "TRUE")

# --- a mismatching prebuilt is ignored, and the message names both --------
make_prebuilt("${WORK}/old" "n8.1.3")
sherpa_ffmpeg_prebuilt_usable("${WORK}/old" "9.1" "" use msg)
expect_equal("8.1.3 prebuilt on a 9.1 branch is ignored" "${use}" "FALSE")
if(NOT msg MATCHES "FFmpeg 8\\.1\\.3" OR NOT msg MATCHES "FFmpeg 9\\.1")
    message(SEND_ERROR "FAIL message must name both versions: '${msg}'")
else()
    message(STATUS "ok   message names both versions: ${msg}")
endif()

make_prebuilt("${WORK}/newer" "n9.1")
sherpa_ffmpeg_prebuilt_usable("${WORK}/newer" "8.1.3" "" use msg)
expect_equal("9.1 prebuilt on an 8.1.3 branch is ignored" "${use}" "FALSE")
sherpa_ffmpeg_prebuilt_usable("${WORK}/match_patch" "8.1" "" use msg)
expect_equal("8.1.3 prebuilt for an 8.1 build is ignored" "${use}" "FALSE")

# --- other cases -----------------------------------------------------------
make_prebuilt("${WORK}/unreadable" "")
sherpa_ffmpeg_prebuilt_usable("${WORK}/unreadable" "9.1" "" use msg)
expect_equal("prebuilt of unknown version is ignored" "${use}" "FALSE")

# The case that broke an app: a video-SW build (Gradle takes FFmpeg from the
# release) while an older local audio-only build sat in third_party.
sherpa_ffmpeg_prebuilt_usable("${WORK}/old" "9.1" ON use msg)
expect_equal("audio-only prebuilt is ignored for the vsw build" "${use}" "FALSE")
if(NOT msg MATCHES "FFmpeg 8\\.1\\.3" OR NOT msg MATCHES "FFmpeg 9\\.1")
    message(SEND_ERROR "FAIL vsw message must name both versions: '${msg}'")
else()
    message(STATUS "ok   vsw message names both versions: ${msg}")
endif()

sherpa_ffmpeg_prebuilt_usable("${WORK}/absent" "9.1" "" use msg)
expect_equal("no local prebuilt" "${use}" "FALSE")
expect_equal("no local prebuilt has no message" "${msg}" "")

sherpa_ffmpeg_prebuilt_usable("${WORK}/old" "" "" use msg)
expect_equal("nothing to compare against keeps the local prebuilt" "${use}" "TRUE")

file(REMOVE_RECURSE "${WORK}")
