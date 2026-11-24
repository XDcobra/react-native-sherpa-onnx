# The compositor golden tests for GLES as an Android executable, built with the
# NDK and run from adb (scripts/compose/run_gles_goldens.sh). Same suite as the
# Metal host test (compose_golden_test.cpp), plus the GLES-only cases in
# golden_gles_main.cpp.
cmake_minimum_required(VERSION 3.22)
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
  "${VIDEO_CPP_ROOT}/compose/Scene.cpp"
  "${VIDEO_CPP_ROOT}/compose/SceneBuilder.cpp"
  "${VIDEO_CPP_ROOT}/compose/CanvasFormat.cpp"
  "${VIDEO_CPP_ROOT}/compose/ShaderUniforms.cpp"
  "${VIDEO_CPP_ROOT}/compose/Renderer.cpp"
  "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
  "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
)
target_include_directories(compose_gles_golden_test PRIVATE
  "${VIDEO_CPP_ROOT}" "${CPP_ROOT}" "${COMPOSE_TEST_DIR}")
target_compile_options(compose_gles_golden_test PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(compose_gles_golden_test PRIVATE
  gtest_main EGL GLESv3 android mediandk nativewindow log)
