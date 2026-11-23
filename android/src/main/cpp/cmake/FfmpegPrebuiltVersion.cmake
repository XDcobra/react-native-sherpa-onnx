# Which FFmpeg build the native library links against.
#
# third_party/ffmpeg_prebuilt/android is a developer's own build output and is
# git-ignored, so it survives a branch switch. The FFmpeg the branch expects is
# named by third_party/ffmpeg_prebuilt/ANDROID_RELEASE_TAG (or, resolved by
# Gradle, the FFMPEG_VERSION environment variable or the ffmpegVersion
# property). Linking a local build of another version produces a library that
# fails at load time (e.g. an undefined swr_free for another LIBSWRESAMPLE_N).
# A local build is therefore used only when its version matches.

# "n8.1.3", "8.1.3-2", "ffmpeg-android-v9.1-2" -> "8.1.3", "8.1.3", "9.1".
# The trailing "-N" is the rebuild counter of a release, not a version.
function(sherpa_ffmpeg_version_core input out)
    string(REGEX MATCH "[0-9]+(\\.[0-9]+)*" core "${input}")
    set(${out} "${core}" PARENT_SCOPE)
endfunction()

# FFmpeg version of a prebuilt tree, read from its headers. Empty when unknown.
function(sherpa_ffmpeg_prebuilt_version base out)
    set(header "${base}/include/libavutil/ffversion.h")
    set(version "")
    if(EXISTS "${header}")
        file(STRINGS "${header}" line REGEX "^#define FFMPEG_VERSION ")
        if(line MATCHES "\"([^\"]*)\"")
            sherpa_ffmpeg_version_core("${CMAKE_MATCH_1}" version)
        endif()
    endif()
    set(${out} "${version}" PARENT_SCOPE)
endfunction()

# The FFmpeg version the build expects: the version Gradle resolved
# (SHERPA_ONNX_FFMPEG_VERSION), else the release tag file. Empty when neither
# is available.
function(sherpa_ffmpeg_expected_version repo_root video_sw out)
    set(expected "")
    if(SHERPA_ONNX_FFMPEG_VERSION)
        sherpa_ffmpeg_version_core("${SHERPA_ONNX_FFMPEG_VERSION}" expected)
    else()
        set(tag_file "${repo_root}/third_party/ffmpeg_prebuilt/ANDROID_RELEASE_TAG")
        if(video_sw)
            set(tag_file "${repo_root}/third_party/ffmpeg_prebuilt/ANDROID_VSW_RELEASE_TAG")
        endif()
        if(EXISTS "${tag_file}")
            file(STRINGS "${tag_file}" tag_lines)
            foreach(tag_line IN LISTS tag_lines)
                string(REGEX REPLACE "#.*$" "" tag_line "${tag_line}")
                string(STRIP "${tag_line}" tag_line)
                if(tag_line)
                    sherpa_ffmpeg_version_core("${tag_line}" expected)
                    break()
                endif()
            endforeach()
        endif()
    endif()
    set(${out} "${expected}" PARENT_SCOPE)
endfunction()

# Decide whether the local prebuilt at <base> may be linked.
#   out_use     TRUE or FALSE
#   out_message why not (empty when it is used)
function(sherpa_ffmpeg_prebuilt_usable base expected video_sw out_use out_message)
    set(use TRUE)
    set(reason "")
    if(NOT EXISTS "${base}/include/libavcodec/avcodec.h")
        # Nothing local to use or to reject.
        set(use FALSE)
    elseif(video_sw)
        sherpa_ffmpeg_prebuilt_version("${base}" local)
        if(NOT local)
            set(local "of unknown version")
        endif()
        set(use FALSE)
        set(reason "the local prebuilt in ${base} is the audio-only FFmpeg ${local}, "
                   "but sherpaOnnxEnableVideoSwDecoders=true needs the video-SW build of FFmpeg ${expected}")
    elseif(expected)
        sherpa_ffmpeg_prebuilt_version("${base}" local)
        if(NOT local)
            set(use FALSE)
            set(reason "cannot read the FFmpeg version of the local prebuilt in ${base} "
                        "(no include/libavutil/ffversion.h); this build expects FFmpeg ${expected}")
        elseif(NOT local STREQUAL expected)
            set(use FALSE)
            set(reason "the local prebuilt in ${base} is FFmpeg ${local}, "
                        "but this build expects FFmpeg ${expected}")
        endif()
    endif()
    string(REPLACE ";" "" reason "${reason}")
    set(${out_use} ${use} PARENT_SCOPE)
    set(${out_message} "${reason}" PARENT_SCOPE)
endfunction()
