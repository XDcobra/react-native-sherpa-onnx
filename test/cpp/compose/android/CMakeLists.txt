# The compositor golden tests for GLES as an Android executable, built with the
# NDK and run from adb (scripts/compose/run_gles_goldens.sh). Same suite as the
# Metal host test (compose_golden_test.cpp), plus the GLES-only cases in
# golden_gles_main.cpp.
cmake_minimum_required(VERSION 3.22)
# Weak references for APIs above the target level (ASurfaceTexture, API 28),
# guarded with __builtin_available, as in the library build.
set(ANDROID_WEAK_API_DEFS ON CACHE BOOL "NDK weak API refs")
project(compose_gles_golden CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(CPP_ROOT "${REPO_ROOT}/android/src/main/cpp")
set(VIDEO_CPP_ROOT "${CPP_ROOT}/video")
set(COMPOSE_TEST_DIR "${REPO_ROOT}/test/cpp/compose")

# googletest: a local checkout (the host build's FetchContent copy), else fetched.
set(GOOGLETEST_SOURCE_DIR "" CACHE PATH "googletest source tree")
if(GOOGLETEST_SOURCE_DIR)
  add_subdirectory("${GOOGLETEST_SOURCE_DIR}" googletest EXCLUDE_FROM_ALL)
else()
  include(FetchContent)
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0)
  FetchContent_MakeAvailable(googletest)
endif()

add_executable(compose_gles_golden_test
  "${COMPOSE_TEST_DIR}/golden/compose_golden_test.cpp"
  "${COMPOSE_TEST_DIR}/golden/golden_gles_main.cpp"
  "${COMPOSE_TEST_DIR}/reference_renderer.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/GlesGpuDevice.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/EglWindowGl.cpp"
  "${VIDEO_CPP_ROOT}/compose/ColorMath.cpp"
  "${VIDEO_CPP_ROOT}/compose/ColorStage.cpp"
  "${VIDEO_CPP_ROOT}/compose/CubeLut.cpp"
  "${VIDEO_CPP_ROOT}/compose/LutTextures.cpp"
  "${VIDEO_CPP_ROOT}/compose/Scene.cpp"
  "${VIDEO_CPP_ROOT}/compose/SceneBuilder.cpp"
  "${VIDEO_CPP_ROOT}/compose/CanvasFormat.cpp"
  "${VIDEO_CPP_ROOT}/compose/ShaderUniforms.cpp"
  "${VIDEO_CPP_ROOT}/compose/Renderer.cpp"
  "${VIDEO_CPP_ROOT}/compose/ExternalColour.cpp"
  # The scene builder lays texts out (E26): the text layout without an engine.
  "${VIDEO_CPP_ROOT}/compose/text/MiniJson.cpp"
  "${VIDEO_CPP_ROOT}/compose/text/TextSpec.cpp"
  "${VIDEO_CPP_ROOT}/compose/text/TextRuns.cpp"
  "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
  "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
)
target_include_directories(compose_gles_golden_test PRIVATE
  "${VIDEO_CPP_ROOT}" "${CPP_ROOT}" "${COMPOSE_TEST_DIR}")
target_compile_options(compose_gles_golden_test PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(compose_gles_golden_test PRIVATE
  gtest_main EGL GLESv3 android mediandk nativewindow log)

# G3: the SurfaceTexture goldens, a shared library that StGoldenMain loads into
# app_process (SurfaceTexture needs a JVM), scripts/compose/run_st_goldens.sh.
set(LIBYUV_SO "${REPO_ROOT}/android/build/prebuilt-downloads/libyuv-aar-extract/jni/${ANDROID_ABI}/libyuv.so"
    CACHE FILEPATH "prebuilt libyuv.so for the device ABI")
add_library(yuv_prebuilt SHARED IMPORTED)
set_target_properties(yuv_prebuilt PROPERTIES IMPORTED_LOCATION "${LIBYUV_SO}")
add_library(compose_st_golden SHARED
  "${COMPOSE_TEST_DIR}/golden/st_golden_android.cpp"
  "${COMPOSE_TEST_DIR}/reference_renderer.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/GlesGpuDevice.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceTextureBridge.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceTextureDecoder.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceTextureInput.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/AMediaCodecDecoder.cpp"
  "${VIDEO_CPP_ROOT}/compose/ColorMath.cpp"
  "${VIDEO_CPP_ROOT}/compose/ColorStage.cpp"
  "${VIDEO_CPP_ROOT}/compose/CubeLut.cpp"
  "${VIDEO_CPP_ROOT}/compose/LutTextures.cpp"
  "${VIDEO_CPP_ROOT}/compose/Scene.cpp"
  "${VIDEO_CPP_ROOT}/compose/CanvasFormat.cpp"
  "${VIDEO_CPP_ROOT}/compose/ShaderUniforms.cpp"
  "${VIDEO_CPP_ROOT}/compose/Renderer.cpp"
  "${VIDEO_CPP_ROOT}/compose/ExternalColour.cpp"
  "${VIDEO_CPP_ROOT}/compose/GpuDecodeSession.cpp"
  "${VIDEO_CPP_ROOT}/compose/FrameUpload.cpp"
  "${VIDEO_CPP_ROOT}/compose/probe/ProbeClips.cpp"
  "${VIDEO_CPP_ROOT}/compose/probe/ProbeClipData.cpp"
  "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
  "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
  "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
  "${CPP_ROOT}/codec/CodecProfiles.cpp"
)
target_include_directories(compose_st_golden PRIVATE
  "${VIDEO_CPP_ROOT}" "${CPP_ROOT}" "${COMPOSE_TEST_DIR}" "${COMPOSE_TEST_DIR}/golden"
  "${CPP_ROOT}/include")
target_compile_options(compose_st_golden PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(compose_st_golden PRIVATE
  gtest EGL GLESv3 android mediandk log yuv_prebuilt)


# G4: the encoder-output harness (decoder -> SurfaceTexture -> compositor ->
# encoder Surface or readback -> file), loaded by EncGoldenMain into
# app_process, scripts/compose/run_encode_goldens.sh.
add_library(compose_enc_golden SHARED
  "${COMPOSE_TEST_DIR}/golden/enc_golden_android.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/GlesGpuDevice.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceTextureBridge.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceTextureDecoder.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceTextureInput.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/AMediaCodecDecoder.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/AMediaCodecEncoder.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/SurfaceEncodeSink.cpp"
  "${VIDEO_CPP_ROOT}/platform/android/EncoderColourProbe.cpp"
  "${VIDEO_CPP_ROOT}/compose/ColorMath.cpp"
  "${VIDEO_CPP_ROOT}/compose/ColorStage.cpp"
  "${VIDEO_CPP_ROOT}/compose/CubeLut.cpp"
  "${VIDEO_CPP_ROOT}/compose/LutTextures.cpp"
  "${VIDEO_CPP_ROOT}/compose/Scene.cpp"
  "${VIDEO_CPP_ROOT}/compose/CanvasFormat.cpp"
  "${VIDEO_CPP_ROOT}/compose/ShaderUniforms.cpp"
  "${VIDEO_CPP_ROOT}/compose/Renderer.cpp"
  "${VIDEO_CPP_ROOT}/compose/ExternalColour.cpp"
  "${VIDEO_CPP_ROOT}/compose/GpuDecodeSession.cpp"
  "${VIDEO_CPP_ROOT}/compose/FrameUpload.cpp"
  "${VIDEO_CPP_ROOT}/compose/EncodePipeline.cpp"
  "${VIDEO_CPP_ROOT}/compose/ReadbackSink.cpp"
  "${VIDEO_CPP_ROOT}/compose/EncoderColour.cpp"
  "${VIDEO_CPP_ROOT}/compose/probe/ProbeClips.cpp"
  "${VIDEO_CPP_ROOT}/compose/probe/ProbeClipData.cpp"
  "${VIDEO_CPP_ROOT}/encode/EncoderInputMode.cpp"
  "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
  "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
  "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
  "${CPP_ROOT}/codec/CodecProfiles.cpp"
)
target_include_directories(compose_enc_golden PRIVATE
  "${VIDEO_CPP_ROOT}" "${CPP_ROOT}" "${COMPOSE_TEST_DIR}" "${COMPOSE_TEST_DIR}/golden"
  "${CPP_ROOT}/include")
target_compile_options(compose_enc_golden PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(compose_enc_golden PRIVATE
  gtest EGL GLESv3 android mediandk log yuv_prebuilt)
