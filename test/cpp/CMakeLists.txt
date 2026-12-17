# Host-side C++ tests (Linux/macOS CI): no Android NDK.
# Layout: model_detect/ — host tests; production sources under android/.../jni/model_detect/{common,stt,tts,enhancement,vad}/; audio_conversion/ — FFmpeg (same sources as Android).
cmake_minimum_required(VERSION 3.16)
project(sherpa-onnx-host-cpp-tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD 17)

set(MODEL_DETECT_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/model_detect")
set(WAV_HEADER_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/WavHeader.cpp")
set(AUDIO_CONVERSION_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/audio_conversion")

# Production sources (same logic as Android; no __ANDROID__ so LOGI/LOGE are no-ops)
set(MODEL_DETECT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect")
set(JNI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni")

set(SO_JSON_SOURCE "${JNI_DIR}/../common/SoJson.cpp")

set(PRODUCTION_SOURCES
  "${SO_JSON_SOURCE}"
  "${MODEL_DETECT_DIR}/common/sherpa-onnx-model-detect-helper.cpp"
  "${MODEL_DETECT_DIR}/common/sherpa-onnx-model-detect-unified.cpp"
  "${MODEL_DETECT_DIR}/common/sherpa-onnx-model-path-fill.cpp"
  "${MODEL_DETECT_DIR}/common/sherpa-onnx-validate-custom.cpp"
  "${MODEL_DETECT_DIR}/common/sherpa-onnx-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/common/model_language_catalog.cpp"
  "${MODEL_DETECT_DIR}/alignment/sherpa-onnx-model-detect-alignment.cpp"
  "${MODEL_DETECT_DIR}/alignment/sherpa-onnx-validate-alignment.cpp"
  "${MODEL_DETECT_DIR}/ocr/sherpa-onnx-model-detect-ocr.cpp"
  "${MODEL_DETECT_DIR}/ocr/sherpa-onnx-validate-ocr.cpp"
  "${MODEL_DETECT_DIR}/common/sherpa-onnx-ort-guard-utils.cpp"
  "${MODEL_DETECT_DIR}/common/onnx-model-metadata.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-stt-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-model-detect-stt.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-qnn-binary-info.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-qnn-pack-info.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-stt-online-guard.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-stt-online-guard-transducer.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-stt-online-guard-paraformer.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-stt-online-guard-ctc.cpp"
  "${MODEL_DETECT_DIR}/tts/sherpa-onnx-tts-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/tts/sherpa-onnx-model-detect-tts.cpp"
  "${MODEL_DETECT_DIR}/enhancement/sherpa-onnx-enhancement-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/enhancement/sherpa-onnx-enhancement-online-guard.cpp"
  "${MODEL_DETECT_DIR}/enhancement/sherpa-onnx-model-detect-enhancement.cpp"
  "${MODEL_DETECT_DIR}/punctuation/sherpa-onnx-punctuation-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/punctuation/sherpa-onnx-punctuation-online-guard.cpp"
  "${MODEL_DETECT_DIR}/punctuation/sherpa-onnx-model-detect-punctuation.cpp"
  "${MODEL_DETECT_DIR}/punctuation/sherpa-onnx-validate-punctuation.cpp"
  "${MODEL_DETECT_DIR}/vad/sherpa-onnx-vad-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/vad/sherpa-onnx-model-detect-vad.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-validate-stt.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-validate-online-stt.cpp"
  "${MODEL_DETECT_DIR}/stt/sherpa-onnx-stt-qnn.cpp"
  "${MODEL_DETECT_DIR}/tts/sherpa-onnx-validate-tts.cpp"
  "${MODEL_DETECT_DIR}/enhancement/sherpa-onnx-validate-enhancement.cpp"
  "${MODEL_DETECT_DIR}/separation/sherpa-onnx-model-detect-separation.cpp"
  "${MODEL_DETECT_DIR}/separation/sherpa-onnx-validate-separation.cpp"
  "${MODEL_DETECT_DIR}/speaker/sherpa-onnx-model-detect-speaker-embedding.cpp"
  "${MODEL_DETECT_DIR}/speaker/sherpa-onnx-validate-speaker-embedding.cpp"
  "${MODEL_DETECT_DIR}/speaker/sherpa-onnx-speaker-embedding-online-guard.cpp"
  "${MODEL_DETECT_DIR}/diarization/sherpa-onnx-model-detect-diarization.cpp"
  "${MODEL_DETECT_DIR}/diarization/sherpa-onnx-validate-diarization.cpp"
  "${MODEL_DETECT_DIR}/vad/sherpa-onnx-validate-vad.cpp"
  "${MODEL_DETECT_DIR}/slid/sherpa-onnx-model-detect-slid.cpp"
  "${MODEL_DETECT_DIR}/slid/sherpa-onnx-validate-slid.cpp"
  "${MODEL_DETECT_DIR}/kws/sherpa-onnx-model-detect-kws.cpp"
  "${MODEL_DETECT_DIR}/kws/sherpa-onnx-validate-kws.cpp"
  "${MODEL_DETECT_DIR}/audio_tagging/sherpa-onnx-audio-tagging-catalog-metadata.cpp"
  "${MODEL_DETECT_DIR}/audio_tagging/sherpa-onnx-model-detect-audio-tagging.cpp"
  "${MODEL_DETECT_DIR}/audio_tagging/sherpa-onnx-validate-audio-tagging.cpp"
)

add_executable(model_detect_test
  "${MODEL_DETECT_TEST_DIR}/model_detect_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/model_detect_test_utils.cpp"
  "${MODEL_DETECT_TEST_DIR}/detect_fs_access_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/model_language_catalog_hints_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/custom_path_requirements_catalog_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/onnx_model_metadata_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/unified_tts_stt_collision_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/detect_signal_rules_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/detect_parent_path_hints_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/model_kind_roundtrip_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/qnn_pack_info_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/model_path_map_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/tts_catalog_hints_fixture_test.cpp"
  "${MODEL_DETECT_TEST_DIR}/stt_catalog_hints_fixture_test.cpp"
  # The shared VAD init (defaults, scalar rules, detect + validate of both init modes).
  "${CMAKE_CURRENT_SOURCE_DIR}/vad/vad_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/vad/sherpa-onnx-vad-init.cpp"
  # The shared offline + streaming STT init (rows, envelope, detect / scan + validate, setConfig).
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_set_config_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_online_init_defaults_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt/sherpa-onnx-stt-init.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt/sherpa-onnx-online-stt-init.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt/sherpa-onnx-stt-model-options.cpp"
  # The shared TTS init (rows, envelope, detect + lexicon + acceptsText per model family) and the
  # per-call generation options (scalars, lang / extra, silence scale, model type policy).
  "${CMAKE_CURRENT_SOURCE_DIR}/tts/tts_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/tts/tts_generation_options_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/tts/sherpa-onnx-tts-init.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/tts/sherpa-onnx-tts-generation-options.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt/sherpa-onnx-stt-text-options.cpp"
  # The shared punctuation init (offline + streaming: rows, envelope, kind per engine, detect +
  # validate, engine config invariants).
  "${CMAKE_CURRENT_SOURCE_DIR}/punctuation/punctuation_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init.cpp"
  # The shared enhancement init (offline + streaming: rows, envelope, kind, detect + validate).
  "${CMAKE_CURRENT_SOURCE_DIR}/enhancement/enhancement_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/enhancement/sherpa-onnx-enhancement-init.cpp"
  # The shared separation init (rows, envelope, kind, detect + validate).
  "${CMAKE_CURRENT_SOURCE_DIR}/separation/separation_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/separation/sherpa-onnx-separation-init.cpp"
  # The shared speaker embedding init (extractor rows, envelope, kind, detect + validate; the manager dim).
  "${CMAKE_CURRENT_SOURCE_DIR}/speaker-embedding/speaker_embedding_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/speaker-embedding/sherpa-onnx-speaker-embedding-init.cpp"
  # The shared language identification init (rows, envelope, kind, detect + validate).
  "${CMAKE_CURRENT_SOURCE_DIR}/slid/language_id_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/slid/sherpa-onnx-language-id-init.cpp"
  # The shared audio tagging init (rows, envelope, kind, detect + validate).
  "${CMAKE_CURRENT_SOURCE_DIR}/audio_tagging/audio_tagging_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audio_tagging/sherpa-onnx-audio-tagging-init.cpp"
  # The shared OCR init (rows, envelope, kind, detect + validate; engine config invariants, run tracker).
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ocr/sherpa-onnx-ocr-init.cpp"
  # The shared alignment init (rows, envelope, kind, detect + validate; engine config invariants).
  "${CMAKE_CURRENT_SOURCE_DIR}/alignment/alignment_init_resolve_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment/sherpa-onnx-alignment-init.cpp"
)

target_sources(model_detect_test PRIVATE ${PRODUCTION_SOURCES}
  # The QNN library loader and the SoC table of the binary-info reader; the device facts.
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp")
add_library(qnn_runtime_stub SHARED "${CMAKE_CURRENT_SOURCE_DIR}/ort/qnn_runtime_stub.cpp")
add_dependencies(model_detect_test qnn_runtime_stub)
target_compile_definitions(model_detect_test PRIVATE QNN_STUB_LIB="$<TARGET_FILE:qnn_runtime_stub>")
target_compile_definitions(model_detect_test PRIVATE QNN_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../fixtures/qnn")

target_include_directories(model_detect_test PRIVATE
  "${MODEL_DETECT_DIR}/common"
  "${MODEL_DETECT_DIR}/stt"
  "${MODEL_DETECT_DIR}/tts"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/tts"
  "${MODEL_DETECT_DIR}/enhancement"
  "${MODEL_DETECT_DIR}/separation"
  "${MODEL_DETECT_DIR}/speaker"
  "${MODEL_DETECT_DIR}/diarization"
  "${MODEL_DETECT_DIR}/punctuation"
  "${MODEL_DETECT_DIR}/vad"
  "${MODEL_DETECT_DIR}/alignment"
  "${MODEL_DETECT_DIR}/ocr"
  "${MODEL_DETECT_DIR}/slid"
  "${MODEL_DETECT_DIR}/kws"
  "${MODEL_DETECT_DIR}/audio_tagging"
  "${JNI_DIR}"
  "${MODEL_DETECT_TEST_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/vad"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/punctuation"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/enhancement"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/separation"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/slid"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audio_tagging"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ocr"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/speaker-embedding"
)

find_package(GTest QUIET)
# Link only gtest_main: it already depends on gtest. Listing both puts
# libgtest.a twice on the link line (ld: ignoring duplicate libraries).
if(GTest_FOUND)
  target_link_libraries(model_detect_test PRIVATE GTest::gtest_main)
else()
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.14.0
  )
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  target_link_libraries(model_detect_test PRIVATE gtest_main)
  target_include_directories(model_detect_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()

# QNN runtime preparation and probe (ort/QnnRuntime) against a stub backend library
add_executable(qnn_runtime_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/ort/qnn_runtime_host_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp")
target_include_directories(qnn_runtime_host_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
target_compile_definitions(qnn_runtime_host_test PRIVATE SHERPAONNX_QNN_SIMULATION_HOST_TEST QNN_STUB_LIB="$<TARGET_FILE:qnn_runtime_stub>")
target_compile_options(qnn_runtime_host_test PRIVATE -UNDEBUG)
add_dependencies(qnn_runtime_host_test qnn_runtime_stub)
set(SHERPA_ONNX_HOST_QAIRT_INCLUDE "" CACHE PATH "Optional: QAIRT include/QNN dir; checks the QNN interface layout of ort/QnnRuntime.cpp against it")
if(SHERPA_ONNX_HOST_QAIRT_INCLUDE)
  foreach(_t qnn_runtime_host_test model_detect_test)
    target_include_directories(${_t} PRIVATE "${SHERPA_ONNX_HOST_QAIRT_INCLUDE}")
    target_compile_definitions(${_t} PRIVATE QNN_QAIRT_HEADERS)
  endforeach()
endif()
if(GTest_FOUND)
  target_link_libraries(qnn_runtime_host_test PRIVATE GTest::gtest_main ${CMAKE_DL_LIBS})
else()
  target_link_libraries(qnn_runtime_host_test PRIVATE gtest_main ${CMAKE_DL_LIBS})
  target_include_directories(qnn_runtime_host_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()
add_test(NAME qnn_runtime_host_test COMMAND $<TARGET_FILE:qnn_runtime_host_test>)

# Lenient UTF-8 -> UTF-16 behind sherpaonnx::NewJStringUtf8 (JNI string safety)
add_executable(utf8_lenient_test "${CMAKE_CURRENT_SOURCE_DIR}/jni_utf8/utf8_lenient_test.cpp")
target_include_directories(utf8_lenient_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
if(GTest_FOUND)
  target_link_libraries(utf8_lenient_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(utf8_lenient_test PRIVATE gtest_main)
  target_include_directories(utf8_lenient_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()
add_test(NAME utf8_lenient_test COMMAND $<TARGET_FILE:utf8_lenient_test>)

# Spectrum visualization: µs duration / frame spacing from the samples, sidecar v1 (no FFmpeg)
set(AUDIO_VIZ_JNI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/audio")
add_executable(audio_visualization_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/audio_conversion/audio_visualization_host_test.cpp"
  "${AUDIO_VIZ_JNI_DIR}/AudioVisualization.cpp"
  "${AUDIO_VIZ_JNI_DIR}/AudioVisualizationSidecar.cpp")
target_include_directories(audio_visualization_host_test PRIVATE "${AUDIO_VIZ_JNI_DIR}")
if(GTest_FOUND)
  target_link_libraries(audio_visualization_host_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(audio_visualization_host_test PRIVATE gtest_main)
  target_include_directories(audio_visualization_host_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()
add_test(NAME audio_visualization_host_test COMMAND $<TARGET_FILE:audio_visualization_host_test>)

# Punctuation output keeps the input's word breaks (header-only, no C API needed)
add_executable(punct_text_spacing_test "${CMAKE_CURRENT_SOURCE_DIR}/punctuation/punct_text_spacing_test.cpp")
target_include_directories(punct_text_spacing_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/punctuation")
if(GTest_FOUND)
  target_link_libraries(punct_text_spacing_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(punct_text_spacing_test PRIVATE gtest_main)
  target_include_directories(punct_text_spacing_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()
add_test(NAME punct_text_spacing_test COMMAND $<TARGET_FILE:punct_text_spacing_test>)

# The punctuation input mode table and defaults shared with iOS (header-only)
add_executable(punct_text_input_mode_test "${CMAKE_CURRENT_SOURCE_DIR}/punctuation/punct_text_input_mode_test.cpp")
target_include_directories(punct_text_input_mode_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/punctuation")
if(GTest_FOUND)
  target_link_libraries(punct_text_input_mode_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(punct_text_input_mode_test PRIVATE gtest_main)
  target_include_directories(punct_text_input_mode_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()
add_test(NAME punct_text_input_mode_test COMMAND $<TARGET_FILE:punct_text_input_mode_test>)

# --- Host audio tests (same android/src/.../jni/audio/*.cpp as Android; Linux + system libav) ---
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBAV IMPORTED_TARGET libavcodec libavformat libavutil libswresample)
endif()

if(TARGET PkgConfig::LIBAV)
  set(AUDIO_JNI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/audio")
  if(GTest_FOUND)
    set(AUDIO_GTEST_LIBS GTest::gtest_main)
  else()
    set(AUDIO_GTEST_LIBS gtest_main)
  endif()

  # saveAudioAsFile encoder (shared Android / iOS). Point PKG_CONFIG_PATH at a host
  # FFmpeg from scripts/build-host-ffmpeg-minimal.sh to test the prebuilt muxer list.
  add_executable(audio_encode_session_host_test
    "${AUDIO_CONVERSION_TEST_DIR}/audio_encode_session_host_test.cpp"
    "${AUDIO_JNI_DIR}/AudioEncodeSession.cpp"
    "${WAV_HEADER_SOURCE}")
  target_include_directories(audio_encode_session_host_test PRIVATE "${AUDIO_JNI_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer")
  target_compile_definitions(audio_encode_session_host_test PRIVATE HAVE_FFMPEG=1)
  target_link_libraries(audio_encode_session_host_test PRIVATE PkgConfig::LIBAV ${AUDIO_GTEST_LIBS})
  add_test(NAME audio_encode_session_host_test COMMAND $<TARGET_FILE:audio_encode_session_host_test>)
  add_executable(audio_decode_session_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/audio_decode/audio_decode_session_host_test.cpp"
    "${AUDIO_JNI_DIR}/AudioDecodeSession.cpp"
    "${WAV_HEADER_SOURCE}"
    "${AUDIO_JNI_DIR}/FfmpegFormatGuard.cpp"
    "${AUDIO_JNI_DIR}/../diagnostic/NativeDiagnostic.cpp"
  )
  target_include_directories(audio_decode_session_host_test PRIVATE "${AUDIO_JNI_DIR}" "${JNI_DIR}/..")
  target_compile_definitions(audio_decode_session_host_test PRIVATE HAVE_FFMPEG=1)
  target_link_libraries(audio_decode_session_host_test PRIVATE PkgConfig::LIBAV ${AUDIO_GTEST_LIBS})
else()
  message(STATUS "libav not found via pkg-config; skipping audio host tests (install libavcodec-dev libavformat-dev libavutil-dev libswresample-dev)")
endif()

# Run from repo root so "test/fixtures" resolves; or set env TEST_FIXTURES_DIR

include(CTest)
enable_testing()
add_test(NAME model_detect_test COMMAND $<TARGET_FILE:model_detect_test>)
set_tests_properties(model_detect_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# Parse the actual native snapshot at the JS boundary, independent of FFmpeg.
find_program(SHERPA_HOST_NODE node)
if(SHERPA_HOST_NODE)
  add_executable(native_diagnostic_test
    "${CMAKE_CURRENT_SOURCE_DIR}/diagnostic/native_diagnostic_test.cpp"
    "${JNI_DIR}/diagnostic/NativeDiagnostic.cpp")
  target_include_directories(native_diagnostic_test PRIVATE "${JNI_DIR}/diagnostic" "${JNI_DIR}/..")
  add_test(NAME native_diagnostic_test COMMAND "${SHERPA_HOST_NODE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/diagnostic/check_snapshot.mjs" $<TARGET_FILE:native_diagnostic_test>)
endif()

# --- PDFium for host tests (pdfium-binaries, same chromium/<N> pin as the app prebuilts) ---
# ON by default so the PDF text layer, rasterizer, lazy session and the reader PDF paths run
# against real PDFium. -DSHERPA_ONNX_HOST_ENABLE_PDFIUM=OFF exercises PDF_PDFIUM_DISABLED.
# SHERPA_ONNX_HOST_PDFIUM_ROOT: optional pre-extracted package (include/ + lib/).
option(SHERPA_ONNX_HOST_ENABLE_PDFIUM "Link real PDFium for PDF / reader host tests" ON)
set(SHERPA_ONNX_HOST_PDFIUM_ROOT "" CACHE PATH "Optional: pre-extracted pdfium-binaries root (include/ + lib/)")
set(SHERPA_HOST_PDFIUM_TARGET "")
set(SHERPA_HOST_PDFIUM_LIBDIR "")
if(SHERPA_ONNX_HOST_ENABLE_PDFIUM)
  set(_PDFIUM_ROOT "")
  if(SHERPA_ONNX_HOST_PDFIUM_ROOT AND EXISTS "${SHERPA_ONNX_HOST_PDFIUM_ROOT}/include/fpdfview.h")
    set(_PDFIUM_ROOT "${SHERPA_ONNX_HOST_PDFIUM_ROOT}")
  else()
    set(_PDFIUM_TAG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/pdfium_prebuilt/ANDROID_RELEASE_TAG")
    file(READ "${_PDFIUM_TAG_FILE}" _pdfium_tag)
    string(STRIP "${_pdfium_tag}" _pdfium_tag)
    # pdfium-android-v8100-1 → 8100 (trailing -N is our rebuild counter)
    if(NOT _pdfium_tag MATCHES "-v([0-9]+)")
      message(FATAL_ERROR "Cannot read the PDFium chromium version from ${_PDFIUM_TAG_FILE}")
    endif()
    set(_PDFIUM_CHROMIUM "${CMAKE_MATCH_1}")
    set(_PDFIUM_PKG "")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      set(_PDFIUM_PKG "pdfium-linux-x64")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
      if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(_PDFIUM_PKG "pdfium-mac-arm64")
      else()
        set(_PDFIUM_PKG "pdfium-mac-x64")
      endif()
    endif()
    if(_PDFIUM_PKG)
      set(_PDFIUM_ROOT "${CMAKE_BINARY_DIR}/${_PDFIUM_PKG}-${_PDFIUM_CHROMIUM}")
      if(NOT EXISTS "${_PDFIUM_ROOT}/include/fpdfview.h")
        set(_PDFIUM_TGZ "${CMAKE_BINARY_DIR}/${_PDFIUM_PKG}-${_PDFIUM_CHROMIUM}.tgz")
        set(_PDFIUM_URL "https://github.com/bblanchon/pdfium-binaries/releases/download/chromium%2F${_PDFIUM_CHROMIUM}/${_PDFIUM_PKG}.tgz")
        message(STATUS "Downloading PDFium ${_PDFIUM_PKG} (chromium/${_PDFIUM_CHROMIUM}) for host tests...")
        file(DOWNLOAD "${_PDFIUM_URL}" "${_PDFIUM_TGZ}" TLS_VERIFY ON STATUS _pdfium_dl)
        list(GET _pdfium_dl 0 _pdfium_dl_code)
        file(MAKE_DIRECTORY "${_PDFIUM_ROOT}")
        if(_pdfium_dl_code EQUAL 0)
          execute_process(
            COMMAND ${CMAKE_COMMAND} -E tar xzf "${_PDFIUM_TGZ}"
            WORKING_DIRECTORY "${_PDFIUM_ROOT}"
            RESULT_VARIABLE _pdfium_untar
          )
        endif()
        if(NOT _pdfium_dl_code EQUAL 0 OR NOT EXISTS "${_PDFIUM_ROOT}/include/fpdfview.h")
          file(REMOVE_RECURSE "${_PDFIUM_ROOT}")
          message(FATAL_ERROR "Failed to download or extract PDFium from ${_PDFIUM_URL}. "
                              "Pass -DSHERPA_ONNX_HOST_ENABLE_PDFIUM=OFF to build without it.")
        endif()
        # pdfium-binaries ships install name ./libpdfium.dylib (relative to the cwd).
        if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
          execute_process(COMMAND install_name_tool -id "@rpath/libpdfium.dylib"
                                  "${_PDFIUM_ROOT}/lib/libpdfium.dylib")
        endif()
      endif()
    endif()
  endif()
  if(_PDFIUM_ROOT)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
      set(_PDFIUM_LIB "${_PDFIUM_ROOT}/lib/libpdfium.dylib")
    else()
      set(_PDFIUM_LIB "${_PDFIUM_ROOT}/lib/libpdfium.so")
    endif()
    add_library(sherpa_host_pdfium SHARED IMPORTED GLOBAL)
    set_target_properties(sherpa_host_pdfium PROPERTIES
      IMPORTED_LOCATION "${_PDFIUM_LIB}"
      IMPORTED_SONAME "@rpath/libpdfium.dylib"
      INTERFACE_INCLUDE_DIRECTORIES "${_PDFIUM_ROOT}/include"
      INTERFACE_COMPILE_DEFINITIONS "HAVE_PDFIUM=1"
    )
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
      set_target_properties(sherpa_host_pdfium PROPERTIES IMPORTED_SONAME "libpdfium.so")
    endif()
    set(SHERPA_HOST_PDFIUM_TARGET sherpa_host_pdfium)
    set(SHERPA_HOST_PDFIUM_LIBDIR "${_PDFIUM_ROOT}/lib")
    message(STATUS "PDF host tests: PDFium from ${_PDFIUM_ROOT}")
  else()
    message(STATUS "PDF host tests: no PDFium package for ${CMAKE_SYSTEM_NAME}; disabled path only")
  endif()
endif()

# Links PDFium (when available) into a host test target.
function(sherpa_host_link_pdfium target)
  if(SHERPA_HOST_PDFIUM_TARGET)
    target_link_libraries(${target} PRIVATE ${SHERPA_HOST_PDFIUM_TARGET})
    set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${SHERPA_HOST_PDFIUM_LIBDIR}")
  endif()
endfunction()

# --- CTC alignment + ORT smoke (downloads ONNX Runtime host build for Linux/macOS) ---
# Default ORT semver: third_party/onnxruntime_prebuilt/VERSIONS (ONNXRUNTIME_VERSION) — same pin as Android QNN prebuilts.
# Official Microsoft release zips use v${VER}/onnxruntime-{platform}-${VER}.tgz; override with -DSHERPA_ONNX_HOST_ORT_VERSION= or SHERPA_ONNX_HOST_ORT_ROOT=.
set(_SHERPA_ORT_VERSIONS_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/onnxruntime_prebuilt/VERSIONS")
set(_SHERPA_ORT_VER_FROM_VERSIONS "")
if(EXISTS "${_SHERPA_ORT_VERSIONS_FILE}")
  file(STRINGS "${_SHERPA_ORT_VERSIONS_FILE}" _sherpa_ort_vlines ENCODING UTF-8)
  foreach(_sherpa_ort_ln IN LISTS _sherpa_ort_vlines)
    string(STRIP "${_sherpa_ort_ln}" _sherpa_ort_ln)
    if(_sherpa_ort_ln MATCHES "^ONNXRUNTIME_VERSION=(.+)$")
      string(STRIP "${CMAKE_MATCH_1}" _SHERPA_ORT_VER_FROM_VERSIONS)
      break()
    endif()
  endforeach()
endif()
if(_SHERPA_ORT_VER_FROM_VERSIONS STREQUAL "")
  message(FATAL_ERROR "Could not read ONNXRUNTIME_VERSION from ${_SHERPA_ORT_VERSIONS_FILE} (required for host CTC tests).")
endif()
set(SHERPA_ONNX_HOST_ORT_VERSION "${_SHERPA_ORT_VER_FROM_VERSIONS}" CACHE STRING
  "Host CTC ORT download version (default from third_party/onnxruntime_prebuilt/VERSIONS). After bumping VERSIONS, run cmake with -USHERPA_ONNX_HOST_ORT_VERSION or delete CMakeCache to pick up the new default.")
set(SHERPA_ONNX_HOST_ORT_ROOT "" CACHE PATH "Optional: pre-extracted ONNX Runtime root (include/ + lib/)")

set(_ORT_HOST_INCLUDE "")
set(_ORT_HOST_LIBDIR "")
set(_ORT_PKG "")

if(SHERPA_ONNX_HOST_ORT_ROOT AND EXISTS "${SHERPA_ONNX_HOST_ORT_ROOT}/include/onnxruntime_c_api.h")
  set(_ORT_HOST_INCLUDE "${SHERPA_ONNX_HOST_ORT_ROOT}/include")
  set(_ORT_HOST_LIBDIR "${SHERPA_ONNX_HOST_ORT_ROOT}/lib")
  message(STATUS "CTC host tests: using ORT from SHERPA_ONNX_HOST_ORT_ROOT=${SHERPA_ONNX_HOST_ORT_ROOT}")
elseif(SHERPA_ONNX_HOST_ORT_ROOT AND EXISTS "${SHERPA_ONNX_HOST_ORT_ROOT}/include/onnxruntime/core/session/onnxruntime_c_api.h")
  set(_ORT_HOST_INCLUDE "${SHERPA_ONNX_HOST_ORT_ROOT}/include")
  set(_ORT_HOST_LIBDIR "${SHERPA_ONNX_HOST_ORT_ROOT}/lib")
  message(STATUS "CTC host tests: using ORT (nested headers) from SHERPA_ONNX_HOST_ORT_ROOT=${SHERPA_ONNX_HOST_ORT_ROOT}")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_ORT_PKG "onnxruntime-linux-x64")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    set(_ORT_PKG "onnxruntime-osx-arm64")
  else()
    set(_ORT_PKG "onnxruntime-osx-x86_64")
  endif()
endif()

if(NOT _ORT_HOST_INCLUDE AND _ORT_PKG)
  set(_ORT_TGZ_NAME "${_ORT_PKG}-${SHERPA_ONNX_HOST_ORT_VERSION}.tgz")
  set(_ORT_TGZ "${CMAKE_BINARY_DIR}/${_ORT_TGZ_NAME}")
  set(_ORT_ROOT "${CMAKE_BINARY_DIR}/${_ORT_PKG}-${SHERPA_ONNX_HOST_ORT_VERSION}")
  set(_ORT_URL "https://github.com/microsoft/onnxruntime/releases/download/v${SHERPA_ONNX_HOST_ORT_VERSION}/${_ORT_TGZ_NAME}")
  if(NOT EXISTS "${_ORT_ROOT}/include/onnxruntime_c_api.h")
    message(STATUS "Downloading ONNX Runtime ${_ORT_TGZ_NAME} for CTC host tests...")
    file(DOWNLOAD "${_ORT_URL}" "${_ORT_TGZ}" TLS_VERIFY ON SHOW_PROGRESS)
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E tar xf "${_ORT_TGZ}"
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      RESULT_VARIABLE _ORT_UNTAR
    )
    if(NOT _ORT_UNTAR EQUAL 0 OR NOT EXISTS "${_ORT_ROOT}/include/onnxruntime_c_api.h")
      message(FATAL_ERROR "Failed to download or extract ONNX Runtime from ${_ORT_URL}")
    endif()
  endif()
  set(_ORT_HOST_INCLUDE "${_ORT_ROOT}/include")
  set(_ORT_HOST_LIBDIR "${_ORT_ROOT}/lib")
endif()

if(_ORT_HOST_INCLUDE AND _ORT_HOST_LIBDIR)
  set(_ORT_API_WRAPPER "${CMAKE_BINARY_DIR}/sherpa_onnx_ort_api_wrapper")
  file(MAKE_DIRECTORY "${_ORT_API_WRAPPER}/onnxruntime/core/session")
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/core/session/onnxruntime_c_api.h")
    file(WRITE "${_ORT_API_WRAPPER}/onnxruntime/core/session/onnxruntime_c_api.h"
      "#pragma once\n#include \"${_ORT_HOST_INCLUDE}/onnxruntime/core/session/onnxruntime_c_api.h\"\n")
  else()
    file(WRITE "${_ORT_API_WRAPPER}/onnxruntime/core/session/onnxruntime_c_api.h"
      "#pragma once\n#include \"${_ORT_HOST_INCLUDE}/onnxruntime_c_api.h\"\n")
  endif()
endif()

# Execution-provider sources (ApplyOrtProvider, CoreML config / probe, the init
# fallback ladder). Every engine wrapper uses them. LINK_ORT also links the
# host ONNX Runtime (targets that already link one pass NO_LINK).
set(SHERPA_ORT_PROVIDER_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
)
function(sherpa_add_ort_provider target mode)
  target_sources(${target} PRIVATE ${SHERPA_ORT_PROVIDER_SOURCES})
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  if(mode STREQUAL "LINK_ORT")
    target_link_directories(${target} PRIVATE "${_ORT_HOST_LIBDIR}")
    target_link_libraries(${target} PRIVATE onnxruntime)
    set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${_ORT_HOST_LIBDIR}")
  endif()
endfunction()

# --- Diarization core unit tests ---
set(DIARIZATION_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/diarization")
set(DIARIZATION_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/diarization")
if(GTest_FOUND)
  set(DIARIZATION_GTEST_LIBS GTest::gtest_main)
else()
  set(DIARIZATION_GTEST_LIBS gtest_main)
endif()

add_executable(diarization_core_test
  "${SO_JSON_SOURCE}"
  "${DIARIZATION_TEST_DIR}/diarization_core_test.cpp"
  "${DIARIZATION_TEST_DIR}/clean_speech_clustering_test.cpp"
  "${DIARIZATION_TEST_DIR}/sortformer_fbank_test.cpp"
  "${DIARIZATION_TEST_DIR}/sortformer_post_processing_test.cpp"
  "${DIARIZATION_TEST_DIR}/sortformer_cache_test.cpp"
  "${DIARIZATION_TEST_DIR}/sortformer_pred_upsample_test.cpp"
  "${DIARIZATION_TEST_DIR}/diarization_provider_init_test.cpp"
  # The shared diarization init (rows of the offline and the streaming engine, required paths).
  "${DIARIZATION_TEST_DIR}/diarization_init_resolve_test.cpp"
  "${DIARIZATION_CORE_DIR}/sherpa-onnx-diarization-offline-init.cpp"
  "${DIARIZATION_CORE_DIR}/sherpa-onnx-diarization-streaming-init.cpp"
  "${DIARIZATION_CORE_DIR}/pyannote-segmentation-model.cpp"
  "${DIARIZATION_CORE_DIR}/powerset.cpp"
  "${DIARIZATION_CORE_DIR}/agglomerative-clustering.cpp"
  "${DIARIZATION_CORE_DIR}/clean-speech-clustering.cpp"
  "${DIARIZATION_CORE_DIR}/speaker-timeline.cpp"
  "${DIARIZATION_CORE_DIR}/sortformer-fbank.cpp"
  "${DIARIZATION_CORE_DIR}/sortformer-post-processor.cpp"
  "${DIARIZATION_CORE_DIR}/sortformer-streaming-model.cpp"
  "${DIARIZATION_CORE_DIR}/streaming-diarizer-factory.cpp"
  "${DIARIZATION_CORE_DIR}/sherpa-onnx-streaming-diarization-wrapper.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
)
target_include_directories(diarization_core_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect/common"
  "${DIARIZATION_CORE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/speaker-embedding"
  "${_ORT_API_WRAPPER}"
  "${_ORT_HOST_INCLUDE}"
)
target_link_libraries(diarization_core_test PRIVATE ${DIARIZATION_GTEST_LIBS})
# The debug-only OOM fault injection (ort/OomInjection.h) for the out-of-memory init tests.
target_compile_definitions(diarization_core_test PRIVATE SHERPAONNX_OOM_INJECTION_HOST_TEST=1)
target_compile_options(diarization_core_test PRIVATE -UNDEBUG)
if(_ORT_HOST_LIBDIR)
  target_link_directories(diarization_core_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(diarization_core_test PRIVATE onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(diarization_core_test PRIVATE dl pthread)
  endif()
  set_target_properties(diarization_core_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
endif()
add_test(NAME diarization_core_test COMMAND $<TARGET_FILE:diarization_core_test>)
set_tests_properties(diarization_core_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# --- Separation progress throttle (header-only; no sherpa C-API) ---
add_executable(separation_progress_throttle_test
  "${CMAKE_CURRENT_SOURCE_DIR}/separation/separation_progress_throttle_test.cpp"
)
target_include_directories(separation_progress_throttle_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
)
if(GTest_FOUND)
  target_link_libraries(separation_progress_throttle_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(separation_progress_throttle_test PRIVATE gtest_main)
endif()
add_test(NAME separation_progress_throttle_test COMMAND $<TARGET_FILE:separation_progress_throttle_test>)

# --- Speaker-embedding core (registry key; no sherpa C-API) ---
# Full Acquire/Compute/Manager coverage needs a host sherpa C-API build (future);
# until then device logcat verifies sharing (docs/internal/speaker-embedding-sharing-verification.md).
set(SPEAKER_EMBEDDING_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/speaker-embedding")
set(SPEAKER_EMBEDDING_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/speaker-embedding")
if(GTest_FOUND)
  set(SPEAKER_EMBEDDING_GTEST_LIBS GTest::gtest_main)
else()
  set(SPEAKER_EMBEDDING_GTEST_LIBS gtest_main)
endif()

add_executable(speaker_embedding_core_test
  "${SPEAKER_EMBEDDING_TEST_DIR}/speaker_embedding_core_test.cpp"
)
target_include_directories(speaker_embedding_core_test PRIVATE
  "${SPEAKER_EMBEDDING_CORE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(speaker_embedding_core_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS} Threads::Threads)
add_test(NAME speaker_embedding_core_test COMMAND $<TARGET_FILE:speaker_embedding_core_test>)
set_tests_properties(speaker_embedding_core_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

add_executable(path_inside_test "${CMAKE_CURRENT_SOURCE_DIR}/common/path_inside_test.cpp")
target_include_directories(path_inside_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(path_inside_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS} Threads::Threads)
add_test(NAME path_inside_test COMMAND $<TARGET_FILE:path_inside_test>)

# The one cancel registry (common/SoCancel.h, header-only).
add_executable(so_cancel_test "${CMAKE_CURRENT_SOURCE_DIR}/common/so_cancel_test.cpp")
target_include_directories(so_cancel_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(so_cancel_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS} Threads::Threads)
add_test(NAME so_cancel_test COMMAND $<TARGET_FILE:so_cancel_test>)

# Chunked feed of the speaker-embedding extraction (header-only, no sherpa C-API).
add_executable(speaker_embedding_cancel_test
  "${SPEAKER_EMBEDDING_TEST_DIR}/speaker_embedding_cancel_test.cpp"
)
target_include_directories(speaker_embedding_cancel_test PRIVATE
  "${SPEAKER_EMBEDDING_CORE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(speaker_embedding_cancel_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS})
add_test(NAME speaker_embedding_cancel_test COMMAND $<TARGET_FILE:speaker_embedding_cancel_test>)
set_tests_properties(speaker_embedding_cancel_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

set(OCR_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ocr")
set(OCR_INSTRUCTION_SOURCES
  "${OCR_CPP_ROOT}/OcrRecognizeSpec.cpp"
  "${OCR_CPP_ROOT}/OcrCapabilities.cpp"
  "${OCR_CPP_ROOT}/OcrGeometry.cpp"
  "${OCR_CPP_ROOT}/OcrCrop.cpp"
  "${OCR_CPP_ROOT}/markup/OcrTable.cpp"
  "${OCR_CPP_ROOT}/markup/OcrMarkdownText.cpp"
  "${OCR_CPP_ROOT}/markup/OcrOtsl.cpp"
  "${OCR_CPP_ROOT}/markup/OcrElementKind.cpp"
  "${OCR_CPP_ROOT}/OcrTextUtils.cpp"
)
add_executable(ocr_instruction_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_recognize_spec_host_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_geometry_host_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_markup_shared_host_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_reading_order_host_test.cpp"
  "${OCR_CPP_ROOT}/OcrReadingOrder.cpp"
  ${OCR_INSTRUCTION_SOURCES}
)
target_include_directories(ocr_instruction_host_test PRIVATE
  "${OCR_CPP_ROOT}"
)
target_link_libraries(ocr_instruction_host_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS})
add_test(NAME ocr_instruction_host_test COMMAND $<TARGET_FILE:ocr_instruction_host_test>)
set_tests_properties(ocr_instruction_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# The JS-facing recognize result (ocr/OcrRecognizeJsValue.h, common/SoValue.h): key sets per
# family and the cost that does not grow with the spans.
add_executable(ocr_recognize_js_value_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_recognize_js_value_host_test.cpp"
  "${OCR_CPP_ROOT}/OcrRecognizeJsValue.cpp"
  "${OCR_CPP_ROOT}/markup/OcrElementKind.cpp"
)
target_include_directories(ocr_recognize_js_value_host_test PRIVATE
  "${OCR_CPP_ROOT}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect/common"
)
target_link_libraries(ocr_recognize_js_value_host_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS})
add_test(NAME ocr_recognize_js_value_host_test COMMAND $<TARGET_FILE:ocr_recognize_js_value_host_test>)

# The shared builders of the live text / segment events (common/events): the frozen JS wire of
# each event (events/live_event_payload_goldens.txt), annotation hit / miss, optional confidence.
set(EVENTS_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
set(LIVE_EVENT_BUILDER_SOURCES
  "${EVENTS_CPP_ROOT}/common/events/LiveSegmentAppendedJsValue.cpp"
  "${EVENTS_CPP_ROOT}/common/events/LiveTextEventsJsValue.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/events/seg_engine_annotation_stub.cpp")
set(LIVE_EVENT_INCLUDE_DIRS
  "${CMAKE_CURRENT_SOURCE_DIR}/events"
  "${CMAKE_CURRENT_SOURCE_DIR}/so_value"
  "${EVENTS_CPP_ROOT}"
  "${EVENTS_CPP_ROOT}/common"
  "${EVENTS_CPP_ROOT}/common/events"
  "${EVENTS_CPP_ROOT}/segmentbuffer")
set(LIVE_EVENT_GOLDEN_DEFINE
  "LIVE_EVENT_GOLDEN_FILE=\"${CMAKE_CURRENT_SOURCE_DIR}/events/live_event_payload_goldens.txt\"")
add_executable(live_event_js_value_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/events/live_event_js_value_host_test.cpp"
  ${LIVE_EVENT_BUILDER_SOURCES})
target_include_directories(live_event_js_value_host_test PRIVATE ${LIVE_EVENT_INCLUDE_DIRS})
target_compile_definitions(live_event_js_value_host_test PRIVATE ${LIVE_EVENT_GOLDEN_DEFINE})
target_link_libraries(live_event_js_value_host_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS})
add_test(NAME live_event_js_value_host_test COMMAND $<TARGET_FILE:live_event_js_value_host_test>)

# Result builders and both platform converters share the pre-migration wire fixtures.
add_library(result_fixtures INTERFACE)
target_sources(result_fixtures INTERFACE "${MODEL_DETECT_DIR}/common/sherpa-onnx-model-path-fill.cpp")
target_include_directories(result_fixtures INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx" "${MODEL_DETECT_DIR}/stt"
  "${CMAKE_CURRENT_SOURCE_DIR}/so_value" "${JNI_DIR}/.." "${JNI_DIR}/../common"
  "${MODEL_DETECT_DIR}/common" "${JNI_DIR}/../speaker-embedding" "${OCR_CPP_ROOT}"
  "${JNI_DIR}/../image" "${JNI_DIR}/../textbuffer" "${JNI_DIR}/../video"
  "${JNI_DIR}/../audiobuffer")
target_compile_definitions(result_fixtures INTERFACE
  RESULT_GOLDEN_FILE="${CMAKE_CURRENT_SOURCE_DIR}/so_value/result_goldens.txt")
add_executable(result_js_value_host_test "so_value/result_js_value_host_test.cpp")
target_link_libraries(result_js_value_host_test PRIVATE result_fixtures ${SPEAKER_EMBEDDING_GTEST_LIBS})
add_test(NAME result_js_value_host_test COMMAND result_js_value_host_test)

# so::Value -> platform converters: the Android one (jni/jni_so_value.cpp) against a fake JNIEnv
# (needs a JDK for jni.h), the iOS one (ios/common/SoValueObjC.h) on macOS. Both must give the
# structure of test/cpp/so_value/so_value_snapshot.h.
find_package(JNI QUIET)
if(JNI_FOUND)
  if(JAVA_JVM_LIBRARY)
    add_executable(bench_so_value_packed
      "so_value/bench_so_value_packed.cpp" "${JNI_DIR}/jni_so_value.cpp")
    target_include_directories(bench_so_value_packed PRIVATE
      "${JNI_DIR}/.." "${JNI_DIR}/../common" ${JNI_INCLUDE_DIRS})
    target_compile_options(bench_so_value_packed PRIVATE -O2)
    target_link_libraries(bench_so_value_packed PRIVATE result_fixtures ${SPEAKER_EMBEDDING_GTEST_LIBS} ${JAVA_JVM_LIBRARY})
    add_test(NAME bench_so_value_packed COMMAND bench_so_value_packed)
  endif()
  add_executable(jni_so_value_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/so_value/jni_so_value_host_test.cpp"
    "${JNI_DIR}/jni_so_value.cpp"
    ${LIVE_EVENT_BUILDER_SOURCES})
  target_include_directories(jni_so_value_host_test PRIVATE
    ${LIVE_EVENT_INCLUDE_DIRS}
    ${JNI_INCLUDE_DIRS})
  target_compile_definitions(jni_so_value_host_test PRIVATE ${LIVE_EVENT_GOLDEN_DEFINE})
  target_link_libraries(jni_so_value_host_test PRIVATE result_fixtures ${SPEAKER_EMBEDDING_GTEST_LIBS})
  add_test(NAME jni_so_value_host_test COMMAND $<TARGET_FILE:jni_so_value_host_test>)
else()
  message(STATUS "jni_so_value_host_test skipped: no JNI headers (set JAVA_HOME)")
endif()
if(APPLE)
  enable_language(OBJCXX)
  # Foundation-only bridge tests. The download uses a local NSURLProtocol,
  # and the ODR service (unavailable on macOS) is replaced by a request double.
  add_executable(foreground_download_test download/foreground_download_test.mm)
  target_include_directories(foreground_download_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/download/stubs" "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/download")
  target_compile_options(foreground_download_test PRIVATE -fobjc-arc)
  target_link_libraries(foreground_download_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS} "-framework Foundation")
  add_test(NAME foreground_download_test COMMAND $<TARGET_FILE:foreground_download_test>)

  add_executable(odr_delivery_test assets/odr_delivery_test.mm)
  target_include_directories(odr_delivery_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/assets/core")
  target_compile_options(odr_delivery_test PRIVATE -fobjc-arc)
  target_link_libraries(odr_delivery_test PRIVATE ${SPEAKER_EMBEDDING_GTEST_LIBS} "-framework Foundation")
  add_test(NAME odr_delivery_test COMMAND $<TARGET_FILE:odr_delivery_test>)

  add_executable(so_value_objc_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/so_value/so_value_objc_host_test.mm"
    ${LIVE_EVENT_BUILDER_SOURCES})
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/so_value/so_value_objc_host_test.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(so_value_objc_host_test PRIVATE
    ${LIVE_EVENT_INCLUDE_DIRS}
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/common")
  target_compile_definitions(so_value_objc_host_test PRIVATE ${LIVE_EVENT_GOLDEN_DEFINE})
  target_link_libraries(so_value_objc_host_test PRIVATE result_fixtures ${SPEAKER_EMBEDDING_GTEST_LIBS}
    "-framework Foundation")
  add_test(NAME so_value_objc_host_test COMMAND $<TARGET_FILE:so_value_objc_host_test>)
endif()

if(TARGET audio_decode_session_host_test)
  add_test(NAME audio_decode_session_host_test COMMAND $<TARGET_FILE:audio_decode_session_host_test>)
endif()

if(_ORT_HOST_INCLUDE AND _ORT_HOST_LIBDIR)
  # Host ORT zips ship include/onnxruntime_c_api.h; full source tree uses onnxruntime/core/session/onnxruntime_c_api.h.
  set(_ORT_API_WRAPPER "${CMAKE_BINARY_DIR}/sherpa_onnx_ort_api_wrapper")
  file(MAKE_DIRECTORY "${_ORT_API_WRAPPER}/onnxruntime/core/session")
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/core/session/onnxruntime_c_api.h")
    file(WRITE "${_ORT_API_WRAPPER}/onnxruntime/core/session/onnxruntime_c_api.h"
      "#pragma once\n#include \"${_ORT_HOST_INCLUDE}/onnxruntime/core/session/onnxruntime_c_api.h\"\n")
  else()
    file(WRITE "${_ORT_API_WRAPPER}/onnxruntime/core/session/onnxruntime_c_api.h"
      "#pragma once\n#include \"${_ORT_HOST_INCLUDE}/onnxruntime_c_api.h\"\n")
  endif()

  set(ALIGNMENT_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment/sherpa_onnx_ctc_alignment.cpp")
  add_executable(ctc_alignment_host_test
    "${SO_JSON_SOURCE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/alignment/ctc_alignment_host_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment/alignment-options.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ort/apply_ort_provider_host_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ort/provider_ladder_host_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ort/provider_probe_host_test.cpp"
    "${ALIGNMENT_CPP}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/PaResample.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/AudioRegistry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/ByteBufferPool.cpp"
    "${WAV_HEADER_SOURCE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment/sherpa_onnx_alignment_engine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment/alignment-engine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(ctc_alignment_host_test PRIVATE
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/alignment"
  )
  # The debug-only OOM fault injection (ort/OomInjection.h) for the out-of-memory init test.
  target_compile_definitions(ctc_alignment_host_test PRIVATE SHERPAONNX_OOM_INJECTION_HOST_TEST=1
    QNN_STUB_LIB="$<TARGET_FILE:qnn_runtime_stub>")
  add_dependencies(ctc_alignment_host_test qnn_runtime_stub)
  target_compile_options(ctc_alignment_host_test PRIVATE -UNDEBUG)
  target_link_directories(ctc_alignment_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(ctc_alignment_host_test PRIVATE onnxruntime)
  if(APPLE)
    target_link_libraries(ctc_alignment_host_test PRIVATE "-framework Accelerate")
  endif()
  if(TARGET PkgConfig::LIBAV)
    target_compile_definitions(ctc_alignment_host_test PRIVATE HAVE_FFMPEG=1)
    target_link_libraries(ctc_alignment_host_test PRIVATE PkgConfig::LIBAV)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(ctc_alignment_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(ctc_alignment_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(ctc_alignment_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(ctc_alignment_host_test PRIVATE gtest_main)
  endif()

  add_test(NAME ctc_alignment_host_test COMMAND $<TARGET_FILE:ctc_alignment_host_test>)
  set_tests_properties(ctc_alignment_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS "CTC alignment host test enabled (ORT lib: ${_ORT_HOST_LIBDIR})")

  # --- OCR PpocrBackend host tests (unit + real ppocrv6-tiny golden) ---
  set(OCR_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ocr")
  set(OCR_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ocr")
  set(SO_BPE_SOURCE "${OCR_CPP_ROOT}/../common/SoBpeTokenizer.cpp")
  set(OCR_CONTEXT_SOURCE "${OCR_CPP_ROOT}/OcrRecognizeContext.cpp")
  set(OCR_ORT_ENV_SOURCE "${OCR_CPP_ROOT}/OcrOrtEnv.cpp")
  set(NEMOTRON_PARSE_SOURCES
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseBackend.cpp"
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseImageOps.cpp"
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseManifest.cpp"
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseMarkup.cpp"
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseNavit.cpp"
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseNpy.cpp"
    "${OCR_CPP_ROOT}/nemotron_parse/NemotronParseTokenizer.cpp"
  )
  set(PADDLEOCR_VL_SOURCES
    "${OCR_CPP_ROOT}/OcrOrtHelpers.cpp"
    "${OCR_CPP_ROOT}/paddleocr_vl/PaddleocrVlBackend.cpp"
    "${OCR_CPP_ROOT}/paddleocr_vl/PaddleocrVlImageOps.cpp"
    "${OCR_CPP_ROOT}/paddleocr_vl/PaddleocrVlManifest.cpp"
    "${OCR_CPP_ROOT}/paddleocr_vl/PaddleocrVlMarkup.cpp"
    "${OCR_CPP_ROOT}/paddleocr_vl/PaddleocrVlRope.cpp"
    "${OCR_CPP_ROOT}/paddleocr_vl/PaddleocrVlTokenizer.cpp"
    "${OCR_CPP_ROOT}/markup/OcrOtsl.cpp"
    "${OCR_CPP_ROOT}/markup/OcrTable.cpp"
    "${OCR_CPP_ROOT}/markup/OcrMarkdownText.cpp"
    "${OCR_CPP_ROOT}/markup/OcrElementKind.cpp"
    "${OCR_CPP_ROOT}/OcrGeometry.cpp"
    "${OCR_CPP_ROOT}/OcrCrop.cpp"
  )
  add_executable(ppocr_host_test
    "${SO_JSON_SOURCE}"
    "${SO_BPE_SOURCE}"
    "${OCR_TEST_DIR}/ppocr_host_test.cpp"
    "${OCR_TEST_DIR}/ocr_pdf_pages_host_test.cpp"
    "${OCR_TEST_DIR}/ocr_reader_pages_host_test.cpp"
    "${OCR_CPP_ROOT}/OcrTextData.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/reader/ReaderRegistry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/reader/ReaderTextHash.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/reader/ReaderOcrText.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/reader/ReaderLayout.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/reader/ReaderTextSlice.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/reader/ReaderSidecar.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/crypto/sha256.cpp"
    "${OCR_CPP_ROOT}/OcrReadingOrder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/pdf/PdfDocument.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/pdf/PdfPageRasterizer.cpp"
    "${OCR_TEST_DIR}/ocr_test_image.cpp"
    "${OCR_TEST_DIR}/ocr_recognize_context_host_test.cpp"
    ${OCR_CONTEXT_SOURCE}
    ${OCR_ORT_ENV_SOURCE}
    "${OCR_CPP_ROOT}/OcrCapabilities.cpp"
    "${OCR_CPP_ROOT}/OcrFactory.cpp"
    ${PADDLEOCR_VL_SOURCES}
    "${OCR_CPP_ROOT}/ppocr/PpocrBackend.cpp"
    "${OCR_CPP_ROOT}/ppocr/PpocrCtcDecoder.cpp"
    "${OCR_CPP_ROOT}/OcrDetPostprocess.cpp"
    "${OCR_CPP_ROOT}/OcrImageOps.cpp"
    "${OCR_CPP_ROOT}/ppocr/PpocrImageOps.cpp"
    "${OCR_CPP_ROOT}/doctr/DoctrBackend.cpp"
    "${OCR_CPP_ROOT}/doctr/DoctrManifest.cpp"
    "${OCR_CPP_ROOT}/doctr/DoctrRecDecode.cpp"
    "${OCR_CPP_ROOT}/OcrTextUtils.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmBackend.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmDocTags.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmDocTagsPrefix.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmImageOps.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmManifest.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmPrompt.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmTokenizer.cpp"
    ${NEMOTRON_PARSE_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(ppocr_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${OCR_CPP_ROOT}"
    "${OCR_CPP_ROOT}/doctr"
    "${OCR_CPP_ROOT}/doc_vlm"
    "${OCR_TEST_DIR}"
    "${OCR_TEST_DIR}/vendor"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  # Homebrew ORT nests headers under include/onnxruntime/
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/onnxruntime_cxx_api.h")
    target_include_directories(ppocr_host_test PRIVATE "${_ORT_HOST_INCLUDE}/onnxruntime")
  endif()
  target_link_directories(ppocr_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(ppocr_host_test PRIVATE onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(ppocr_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(ppocr_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  target_include_directories(ppocr_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/pdf"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/image"
  )
  target_compile_definitions(ppocr_host_test PRIVATE
    SHERPA_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )

  sherpa_host_link_pdfium(ppocr_host_test)
  if(TARGET GTest::gtest)
    target_link_libraries(ppocr_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(ppocr_host_test PRIVATE gtest_main)
  endif()
  add_test(NAME ppocr_host_test COMMAND $<TARGET_FILE:ppocr_host_test>)
  set_tests_properties(ppocr_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS "OCR ppocr_host_test enabled (ORT lib: ${_ORT_HOST_LIBDIR})")

  # --- OCR init attempt list (LoadOcrBackend with a fake backend) ---
  add_executable(ocr_backend_load_host_test
    "${OCR_TEST_DIR}/ocr_backend_load_host_test.cpp"
    "${OCR_CPP_ROOT}/OcrBackendLoad.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(ocr_backend_load_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${OCR_CPP_ROOT}"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/onnxruntime_cxx_api.h")
    target_include_directories(ocr_backend_load_host_test PRIVATE "${_ORT_HOST_INCLUDE}/onnxruntime")
  endif()
  target_link_directories(ocr_backend_load_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(ocr_backend_load_host_test PRIVATE onnxruntime)
  set_target_properties(ocr_backend_load_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(ocr_backend_load_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(ocr_backend_load_host_test PRIVATE gtest_main)
  endif()
  add_test(NAME ocr_backend_load_host_test COMMAND $<TARGET_FILE:ocr_backend_load_host_test>)

  # --- OCR DoctrBackend host tests (unit + real doctr-mobile golden) ---
  add_executable(doctr_host_test
    "${SO_JSON_SOURCE}"
    "${SO_BPE_SOURCE}"
    "${OCR_TEST_DIR}/doctr_host_test.cpp"
    "${OCR_TEST_DIR}/ocr_test_image.cpp"
    ${OCR_CONTEXT_SOURCE}
    ${OCR_ORT_ENV_SOURCE}
    "${OCR_CPP_ROOT}/OcrFactory.cpp"
    ${PADDLEOCR_VL_SOURCES}
    "${OCR_CPP_ROOT}/ppocr/PpocrBackend.cpp"
    "${OCR_CPP_ROOT}/ppocr/PpocrCtcDecoder.cpp"
    "${OCR_CPP_ROOT}/OcrDetPostprocess.cpp"
    "${OCR_CPP_ROOT}/OcrImageOps.cpp"
    "${OCR_CPP_ROOT}/ppocr/PpocrImageOps.cpp"
    "${OCR_CPP_ROOT}/doctr/DoctrBackend.cpp"
    "${OCR_CPP_ROOT}/doctr/DoctrManifest.cpp"
    "${OCR_CPP_ROOT}/doctr/DoctrRecDecode.cpp"
    "${OCR_CPP_ROOT}/OcrTextUtils.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmBackend.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmDocTags.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmDocTagsPrefix.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmImageOps.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmManifest.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmPrompt.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmTokenizer.cpp"
    ${NEMOTRON_PARSE_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(doctr_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${OCR_CPP_ROOT}"
    "${OCR_CPP_ROOT}/doctr"
    "${OCR_CPP_ROOT}/doc_vlm"
    "${OCR_TEST_DIR}"
    "${OCR_TEST_DIR}/vendor"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/onnxruntime_cxx_api.h")
    target_include_directories(doctr_host_test PRIVATE "${_ORT_HOST_INCLUDE}/onnxruntime")
  endif()
  target_link_directories(doctr_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(doctr_host_test PRIVATE onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(doctr_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(doctr_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(doctr_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(doctr_host_test PRIVATE gtest_main)
  endif()
  add_test(NAME doctr_host_test COMMAND $<TARGET_FILE:doctr_host_test>)
  set_tests_properties(doctr_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS "OCR doctr_host_test enabled (ORT lib: ${_ORT_HOST_LIBDIR})")

  # --- OCR DocVlmBackend host tests (unit + granite-docling smoke) ---
  add_executable(doc_vlm_host_test
    "${SO_JSON_SOURCE}"
    "${SO_BPE_SOURCE}"
    "${OCR_TEST_DIR}/doc_vlm_host_test.cpp"
    "${OCR_TEST_DIR}/ocr_test_image.cpp"
    ${OCR_CONTEXT_SOURCE}
    ${OCR_ORT_ENV_SOURCE}
    "${OCR_CPP_ROOT}/OcrTextUtils.cpp"
    "${OCR_CPP_ROOT}/OcrOrtHelpers.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmBackend.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmDocTags.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmDocTagsPrefix.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmImageOps.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmManifest.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmPrompt.cpp"
    "${OCR_CPP_ROOT}/doc_vlm/DocVlmTokenizer.cpp"
    "${OCR_CPP_ROOT}/OcrGeometry.cpp"
    "${OCR_CPP_ROOT}/markup/OcrOtsl.cpp"
    "${OCR_CPP_ROOT}/markup/OcrTable.cpp"
    "${OCR_CPP_ROOT}/markup/OcrElementKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(doc_vlm_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${OCR_CPP_ROOT}"
    "${OCR_CPP_ROOT}/doc_vlm"
    "${OCR_TEST_DIR}"
    "${OCR_TEST_DIR}/vendor"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/onnxruntime_cxx_api.h")
    target_include_directories(doc_vlm_host_test PRIVATE "${_ORT_HOST_INCLUDE}/onnxruntime")
  endif()
  target_link_directories(doc_vlm_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(doc_vlm_host_test PRIVATE onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(doc_vlm_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(doc_vlm_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(doc_vlm_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(doc_vlm_host_test PRIVATE gtest_main)
  endif()
  add_test(NAME doc_vlm_host_test COMMAND $<TARGET_FILE:doc_vlm_host_test>)
  set_tests_properties(doc_vlm_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    TIMEOUT 300
  )
  message(STATUS "OCR doc_vlm_host_test enabled (ORT lib: ${_ORT_HOST_LIBDIR})")

  add_executable(nemotron_parse_host_test
    "${SO_JSON_SOURCE}"
    "${SO_BPE_SOURCE}"
    "${OCR_TEST_DIR}/nemotron_parse_host_test.cpp"
    "${OCR_TEST_DIR}/ocr_test_image.cpp"
    ${OCR_CONTEXT_SOURCE}
    ${OCR_ORT_ENV_SOURCE}
    "${OCR_CPP_ROOT}/OcrTextUtils.cpp"
    "${OCR_CPP_ROOT}/OcrOrtHelpers.cpp"
    ${NEMOTRON_PARSE_SOURCES}
    "${OCR_CPP_ROOT}/OcrGeometry.cpp"
    "${OCR_CPP_ROOT}/markup/OcrElementKind.cpp"
    "${OCR_CPP_ROOT}/markup/OcrMarkdownText.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(nemotron_parse_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${OCR_CPP_ROOT}"
    "${OCR_CPP_ROOT}/nemotron_parse"
    "${OCR_TEST_DIR}"
    "${OCR_TEST_DIR}/vendor"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/onnxruntime_cxx_api.h")
    target_include_directories(nemotron_parse_host_test PRIVATE "${_ORT_HOST_INCLUDE}/onnxruntime")
  endif()
  target_link_directories(nemotron_parse_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(nemotron_parse_host_test PRIVATE onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(nemotron_parse_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(nemotron_parse_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(nemotron_parse_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(nemotron_parse_host_test PRIVATE gtest_main)
  endif()
  add_test(NAME nemotron_parse_host_test COMMAND $<TARGET_FILE:nemotron_parse_host_test>)
  set_tests_properties(nemotron_parse_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    TIMEOUT 600
  )
  message(STATUS "OCR nemotron_parse_host_test enabled (ORT lib: ${_ORT_HOST_LIBDIR})")

  add_executable(paddleocr_vl_host_test
    "${SO_JSON_SOURCE}"
    "${SO_BPE_SOURCE}"
    "${OCR_TEST_DIR}/paddleocr_vl_host_test.cpp"
    "${OCR_TEST_DIR}/ocr_test_image.cpp"
    ${OCR_CONTEXT_SOURCE}
    ${OCR_ORT_ENV_SOURCE}
    "${OCR_CPP_ROOT}/OcrTextUtils.cpp"
    ${PADDLEOCR_VL_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ApplyOrtProvider.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/CoreMlConfig.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/AcceleratorProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/QnnRuntime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/ort/ProviderLadder.cpp"
  )
  target_include_directories(paddleocr_vl_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${OCR_CPP_ROOT}"
    "${OCR_CPP_ROOT}/paddleocr_vl"
    "${OCR_TEST_DIR}"
    "${OCR_TEST_DIR}/vendor"
    "${_ORT_API_WRAPPER}"
    "${_ORT_HOST_INCLUDE}"
  )
  if(EXISTS "${_ORT_HOST_INCLUDE}/onnxruntime/onnxruntime_cxx_api.h")
    target_include_directories(paddleocr_vl_host_test PRIVATE "${_ORT_HOST_INCLUDE}/onnxruntime")
  endif()
  target_link_directories(paddleocr_vl_host_test PRIVATE "${_ORT_HOST_LIBDIR}")
  target_link_libraries(paddleocr_vl_host_test PRIVATE onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(paddleocr_vl_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(paddleocr_vl_host_test PROPERTIES
    BUILD_RPATH "${_ORT_HOST_LIBDIR}"
    INSTALL_RPATH "${_ORT_HOST_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(paddleocr_vl_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(paddleocr_vl_host_test PRIVATE gtest_main)
  endif()
  add_test(NAME paddleocr_vl_host_test COMMAND $<TARGET_FILE:paddleocr_vl_host_test>)
  set_tests_properties(paddleocr_vl_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    TIMEOUT 600
  )
  message(STATUS "OCR paddleocr_vl_host_test enabled (ORT lib: ${_ORT_HOST_LIBDIR})")
else()
  message(STATUS "CTC alignment / OCR host tests skipped (set SHERPA_ONNX_HOST_ORT_ROOT or use Linux/macOS)")
endif()

# --- Offline ImageBuffer host tests (decode / registry / mmap) ---
set(IMAGE_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/image")
set(IMAGEBUFFER_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/imagebuffer")
if(GTest_FOUND)
  set(IMAGEBUFFER_GTEST_LIBS GTest::gtest_main)
else()
  set(IMAGEBUFFER_GTEST_LIBS gtest_main)
endif()

set(PDF_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/pdf")

add_executable(imagebuffer_host_test
  "${IMAGEBUFFER_TEST_DIR}/image_test_utils.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_decode_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_registry_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_mmap_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_lazy_lru_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_file_lazy_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_live_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_export_test.cpp"
  "${IMAGEBUFFER_TEST_DIR}/imagebuffer_encode_select_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/common/codec_catalog_isolation.cpp"
)
add_library(imagebuffer_host_core OBJECT
  "${IMAGE_CPP_ROOT}/ImageMmapThreshold.cpp"
  "${IMAGE_CPP_ROOT}/ImageRegistry.cpp"
  "${IMAGE_CPP_ROOT}/ImageFileLazyBackend.cpp"
  "${IMAGE_CPP_ROOT}/live/LiveImageEntry.cpp"
  "${IMAGE_CPP_ROOT}/ImageFrameEncoder.cpp"
  "${IMAGE_CPP_ROOT}/decode/ImageDecoder.cpp"
  "${IMAGE_CPP_ROOT}/decode/ImageDecodeSelect.cpp"
  "${IMAGE_CPP_ROOT}/encode/ImageEncodeSelect.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecTypes.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecCatalog.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecCaps.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecArbiter.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecPolicy.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecEvents.cpp"
  "${IMAGE_CPP_ROOT}/../codec/CodecRuntime.cpp"
  "${PDF_CPP_ROOT}/PdfDocument.cpp"
  "${PDF_CPP_ROOT}/PdfPageRasterizer.cpp"
  "${PDF_CPP_ROOT}/PdfLazySession.cpp"
)
target_include_directories(imagebuffer_host_core PUBLIC
  "${IMAGE_CPP_ROOT}"
  "${IMAGE_CPP_ROOT}/decode"
  "${IMAGE_CPP_ROOT}/.."
  "${PDF_CPP_ROOT}"
  "${IMAGEBUFFER_TEST_DIR}"
)
target_link_libraries(imagebuffer_host_test PRIVATE imagebuffer_host_core ${IMAGEBUFFER_GTEST_LIBS})
if(APPLE)
  set(IMAGEBUFFER_IOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/imagebuffer")
  # This process owns its singleton registry and once flag, independent of catalog fixtures.
  add_executable(image_registry_init_test
    "${IMAGEBUFFER_IOS_ROOT}/ImageRegistryInit.mm"
    "${IMAGEBUFFER_TEST_DIR}/image_registry_init_test.mm")
  target_include_directories(image_registry_init_test PRIVATE
    "${IMAGEBUFFER_IOS_ROOT}" "${IMAGEBUFFER_IOS_ROOT}/../common")
  target_compile_options(image_registry_init_test PRIVATE -fobjc-arc)
  target_link_libraries(image_registry_init_test PRIVATE imagebuffer_host_core ${IMAGEBUFFER_GTEST_LIBS}
    "-framework Foundation" "-framework CoreGraphics" "-framework ImageIO")
  add_test(NAME image_registry_init_test COMMAND $<TARGET_FILE:image_registry_init_test>)
endif()
# Threads for ImageRegistry neighbor prefetch (std::thread).
find_package(Threads REQUIRED)
target_link_libraries(imagebuffer_host_core PUBLIC Threads::Threads)

# Optional libwebp for WebP decode tests
find_package(PkgConfig QUIET)
set(_IMAGEBUFFER_HAS_LIBWEBP OFF)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBWEBP IMPORTED_TARGET libwebp)
  if(TARGET PkgConfig::LIBWEBP)
    target_link_libraries(imagebuffer_host_core PUBLIC PkgConfig::LIBWEBP)
    target_compile_definitions(imagebuffer_host_core PUBLIC HAVE_LIBWEBP=1)
    set(_IMAGEBUFFER_HAS_LIBWEBP ON)
  endif()
endif()
if(NOT _IMAGEBUFFER_HAS_LIBWEBP)
  # Homebrew / manual fallback
  find_path(LIBWEBP_INCLUDE_DIR webp/decode.h
    HINTS /opt/homebrew/include /usr/local/include /usr/include)
  find_library(LIBWEBP_LIBRARY webp
    HINTS /opt/homebrew/lib /usr/local/lib /usr/lib)
  if(LIBWEBP_INCLUDE_DIR AND LIBWEBP_LIBRARY)
    target_include_directories(imagebuffer_host_core PUBLIC "${LIBWEBP_INCLUDE_DIR}")
    target_link_libraries(imagebuffer_host_core PUBLIC "${LIBWEBP_LIBRARY}")
    # libwebp often needs sharpyuv on modern builds
    find_library(LIBSHARPYUV_LIBRARY sharpyuv
      HINTS /opt/homebrew/lib /usr/local/lib /usr/lib)
    if(LIBSHARPYUV_LIBRARY)
      target_link_libraries(imagebuffer_host_core PUBLIC "${LIBSHARPYUV_LIBRARY}")
    endif()
    target_compile_definitions(imagebuffer_host_core PUBLIC HAVE_LIBWEBP=1)
    set(_IMAGEBUFFER_HAS_LIBWEBP ON)
  endif()
endif()
if(_IMAGEBUFFER_HAS_LIBWEBP)
  message(STATUS "imagebuffer_host_test: libwebp enabled")
else()
  message(STATUS "imagebuffer_host_test: libwebp not found (WebP cases will GTEST_SKIP)")
endif()

add_test(NAME imagebuffer_host_test COMMAND $<TARGET_FILE:imagebuffer_host_test>)
set_tests_properties(imagebuffer_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# AudioBuffer shared registry host tests (always-on + opt-in mmap via SHERPA_HOST_AUDIO_MMAP=1)
set(AUDIOBUFFER_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer")
set(AUDIOBUFFER_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/audiobuffer")
if(TARGET gtest AND TARGET gtest_main)
  set(AUDIOBUFFER_GTEST_LIBS gtest_main)
else()
  set(AUDIOBUFFER_GTEST_LIBS GTest::gtest_main)
endif()
add_executable(audiobuffer_host_test
  "${AUDIOBUFFER_TEST_DIR}/audiobuffer_registry_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/byte_buffer_pool_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/resample_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/live_retention_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/live_move_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/live_move_concurrency_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/live_spool_failure_test.cpp"
  "${AUDIOBUFFER_TEST_DIR}/adopted_file_test.cpp"
  "${AUDIOBUFFER_CPP_ROOT}/AudioRegistry.cpp"
  "${WAV_HEADER_SOURCE}"
  "${AUDIOBUFFER_CPP_ROOT}/ByteBufferPool.cpp"
  "${AUDIOBUFFER_CPP_ROOT}/PaResample.cpp"
)
target_include_directories(audiobuffer_host_test PRIVATE
  "${AUDIOBUFFER_CPP_ROOT}"
)
find_package(Threads REQUIRED)
target_link_libraries(audiobuffer_host_test PRIVATE ${AUDIOBUFFER_GTEST_LIBS} Threads::Threads)
if(APPLE)
  target_link_libraries(audiobuffer_host_test PRIVATE "-framework Accelerate")
endif()
add_test(NAME audiobuffer_host_test COMMAND $<TARGET_FILE:audiobuffer_host_test>)
set_tests_properties(audiobuffer_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# Same resampler tests with libswresample (band-limited path, as on device).
if(TARGET PkgConfig::LIBAV)
  add_executable(audiobuffer_resample_ffmpeg_host_test
    "${AUDIOBUFFER_TEST_DIR}/resample_test.cpp"
    "${AUDIOBUFFER_CPP_ROOT}/AudioRegistry.cpp"
    "${WAV_HEADER_SOURCE}"
    "${AUDIOBUFFER_CPP_ROOT}/ByteBufferPool.cpp"
    "${AUDIOBUFFER_CPP_ROOT}/PaResample.cpp"
  )
  target_include_directories(audiobuffer_resample_ffmpeg_host_test PRIVATE "${AUDIOBUFFER_CPP_ROOT}")
  target_compile_definitions(audiobuffer_resample_ffmpeg_host_test PRIVATE HAVE_FFMPEG=1)
  target_link_libraries(audiobuffer_resample_ffmpeg_host_test PRIVATE
    PkgConfig::LIBAV ${AUDIOBUFFER_GTEST_LIBS} Threads::Threads)
  if(APPLE)
    target_link_libraries(audiobuffer_resample_ffmpeg_host_test PRIVATE "-framework Accelerate")
  endif()
  add_test(NAME audiobuffer_resample_ffmpeg_host_test
           COMMAND $<TARGET_FILE:audiobuffer_resample_ffmpeg_host_test>)
endif()

# TextBuffer shared registry host tests (always-on, including TXT2 spool)
set(TEXTBUFFER_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/textbuffer")
set(TEXTBUFFER_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/textbuffer")
if(TARGET gtest AND TARGET gtest_main)
  set(TEXTBUFFER_GTEST_LIBS gtest_main)
else()
  set(TEXTBUFFER_GTEST_LIBS GTest::gtest_main)
endif()
find_package(ZLIB REQUIRED)
set(TEXTBUFFER_IOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/textbuffer")
set(COMMON_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common")
set(TEXTBUFFER_HOST_SOURCES
  "${TEXTBUFFER_TEST_DIR}/textbuffer_registry_test.cpp"
  "${TEXTBUFFER_CPP_ROOT}/TextRegistry.cpp"
  "${COMMON_CPP_ROOT}/CodedSplit.cpp"
)
if(APPLE)
  list(APPEND TEXTBUFFER_HOST_SOURCES "${TEXTBUFFER_IOS_ROOT}/TxtJetsamCaps.mm")
endif()
add_executable(textbuffer_host_test ${TEXTBUFFER_HOST_SOURCES} "${SO_JSON_SOURCE}")
target_include_directories(textbuffer_host_test PRIVATE
  "${TEXTBUFFER_CPP_ROOT}"
)
if(APPLE)
  target_sources(textbuffer_host_test PRIVATE "${TEXTBUFFER_TEST_DIR}/text_bridge_utf8_test.mm")
  target_include_directories(textbuffer_host_test PRIVATE
    "${TEXTBUFFER_IOS_ROOT}" "${TEXTBUFFER_IOS_ROOT}/../common"
    "${TEXTBUFFER_IOS_ROOT}/../punctuation/core" "${TEXTBUFFER_CPP_ROOT}/.."
    "${TEXTBUFFER_CPP_ROOT}/../punctuation")
  target_link_libraries(textbuffer_host_test PRIVATE "-framework Foundation")
  set_source_files_properties(
    "${TEXTBUFFER_IOS_ROOT}/TxtJetsamCaps.mm" "${TEXTBUFFER_TEST_DIR}/text_bridge_utf8_test.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc"
  )
endif()
target_link_libraries(textbuffer_host_test PRIVATE ${TEXTBUFFER_GTEST_LIBS} Threads::Threads ZLIB::ZLIB)
add_test(NAME textbuffer_host_test COMMAND $<TARGET_FILE:textbuffer_host_test>)
set_tests_properties(textbuffer_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)



# Streaming STT result JSON helper (header only, no sherpa libs)
add_executable(online_stt_result_json_test
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/online_stt_result_json_test.cpp")
target_include_directories(online_stt_result_json_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt")
target_link_libraries(online_stt_result_json_test PRIVATE ${TEXTBUFFER_GTEST_LIBS})
add_test(NAME online_stt_result_json_test COMMAND $<TARGET_FILE:online_stt_result_json_test>)

# SegmentBuffer shared registry host tests (always-on, including SEG2 spool smoke)
set(SEGMENTBUFFER_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/segmentbuffer")
set(SEGMENTBUFFER_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/segmentbuffer")
if(TARGET gtest AND TARGET gtest_main)
  set(SEGMENTBUFFER_GTEST_LIBS gtest_main)
else()
  set(SEGMENTBUFFER_GTEST_LIBS GTest::gtest_main)
endif()
find_package(ZLIB REQUIRED)
add_executable(segmentbuffer_host_test
  "${SEGMENTBUFFER_TEST_DIR}/segmentbuffer_registry_test.cpp"
  "${SO_JSON_SOURCE}"
  "${SEGMENTBUFFER_CPP_ROOT}/SegJson.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegPayloadValidate.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegmentRegistry.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegmentLinkMapRegistry.cpp"
)
target_include_directories(segmentbuffer_host_test PRIVATE
  "${SEGMENTBUFFER_CPP_ROOT}"
)
target_link_libraries(segmentbuffer_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS} Threads::Threads ZLIB::ZLIB)
add_test(NAME segmentbuffer_host_test COMMAND $<TARGET_FILE:segmentbuffer_host_test>)
set_tests_properties(segmentbuffer_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# SegEngine host tests (always-on, no ORT). VAD/pyannote paths are stubbed.
set(AUDIOBUFFER_CPP_ROOT_SEG "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer")
set(TEXTBUFFER_CPP_ROOT_SEG "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/textbuffer")
add_executable(segengine_host_test
  "${SEGMENTBUFFER_TEST_DIR}/segengine_registry_test.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegEngine.cpp"
  "${SO_JSON_SOURCE}"
  "${SEGMENTBUFFER_CPP_ROOT}/SegJson.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegPayloadValidate.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegmentRegistry.cpp"
  "${AUDIOBUFFER_CPP_ROOT_SEG}/AudioRegistry.cpp"
  "${WAV_HEADER_SOURCE}"
  "${AUDIOBUFFER_CPP_ROOT_SEG}/PaResample.cpp"
  "${TEXTBUFFER_CPP_ROOT_SEG}/TextRegistry.cpp"
  "${COMMON_CPP_ROOT}/BufAccess.cpp"
  "${COMMON_CPP_ROOT}/CodedSplit.cpp"
)
target_include_directories(segengine_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect/common"
  "${SEGMENTBUFFER_CPP_ROOT}"
  "${AUDIOBUFFER_CPP_ROOT_SEG}"
  "${TEXTBUFFER_CPP_ROOT_SEG}"
)
target_compile_definitions(segengine_host_test PRIVATE SHERPA_SEG_ENGINE_STUB_INFERENCE)
target_link_libraries(segengine_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS} Threads::Threads ZLIB::ZLIB)
if(APPLE)
  # AudioRegistry uses vDSP on Apple platforms.
  target_link_libraries(segengine_host_test PRIVATE "-framework Accelerate")
endif()
add_test(NAME segengine_host_test COMMAND $<TARGET_FILE:segengine_host_test>)
set_tests_properties(segengine_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# Shared buffer access for pipeline starts (common/BufAccess.*, CodedSplit.*, LiveStartWire.*):
# per-kind checks, the atomic check + cursor, the start lease, the code tables, the packed start
# of the Android bridge; the input and the output of a running pipeline (common/LiveInputState.h,
# common/LiveOutputState.h). Links all three registries.
# -DBUFACCESS_SANITIZE=thread runs the move / release / finalize races under TSan.
# SHERPA_HOST_BUFACCESS_BENCH=1 (Release build) prints the start-time overhead.
set(BUFACCESS_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bufaccess")
add_executable(bufaccess_host_test
  "${BUFACCESS_TEST_DIR}/bufaccess_test.cpp"
  "${BUFACCESS_TEST_DIR}/bufaccess_concurrency_test.cpp"
  "${BUFACCESS_TEST_DIR}/coded_split_test.cpp"
  "${BUFACCESS_TEST_DIR}/bufaccess_bench_test.cpp"
  "${BUFACCESS_TEST_DIR}/live_start_wire_test.cpp"
  "${BUFACCESS_TEST_DIR}/live_input_state_test.cpp"
  "${BUFACCESS_TEST_DIR}/live_backpressure_test.cpp"
  "${BUFACCESS_TEST_DIR}/live_cursor_race_test.cpp"
  "${BUFACCESS_TEST_DIR}/streaming_worker_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/livePipeline/SoStreamingWorker.cpp"
  "${BUFACCESS_TEST_DIR}/live_output_state_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/common/offline_run_preflight_test.cpp"
  "${COMMON_CPP_ROOT}/BufAccess.cpp"
  "${COMMON_CPP_ROOT}/CodedSplit.cpp"
  "${COMMON_CPP_ROOT}/LiveStartWire.cpp"
  "${AUDIOBUFFER_CPP_ROOT_SEG}/AudioRegistry.cpp"
  "${WAV_HEADER_SOURCE}"
  "${AUDIOBUFFER_CPP_ROOT_SEG}/PaResample.cpp"
  "${TEXTBUFFER_CPP_ROOT_SEG}/TextRegistry.cpp"
  "${SO_JSON_SOURCE}"
  "${SEGMENTBUFFER_CPP_ROOT}/SegJson.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegPayloadValidate.cpp"
  "${SEGMENTBUFFER_CPP_ROOT}/SegmentRegistry.cpp"
)
target_include_directories(bufaccess_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${COMMON_CPP_ROOT}"
  "${SEGMENTBUFFER_CPP_ROOT}"
  "${AUDIOBUFFER_CPP_ROOT_SEG}"
  "${TEXTBUFFER_CPP_ROOT_SEG}"
)
target_link_libraries(bufaccess_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS} Threads::Threads ZLIB::ZLIB)
if(APPLE)
  target_link_libraries(bufaccess_host_test PRIVATE "-framework Accelerate")
endif()
set(BUFACCESS_SANITIZE "" CACHE STRING "address|thread for bufaccess_host_test")
if(BUFACCESS_SANITIZE STREQUAL "address")
  target_compile_options(bufaccess_host_test PRIVATE
    -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(bufaccess_host_test PRIVATE -fsanitize=address,undefined)
elseif(BUFACCESS_SANITIZE STREQUAL "thread")
  target_compile_options(bufaccess_host_test PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(bufaccess_host_test PRIVATE -fsanitize=thread)
endif()
add_test(NAME bufaccess_host_test COMMAND $<TARGET_FILE:bufaccess_host_test>)
set_tests_properties(bufaccess_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)



# PDF text-layer host test (real PDFium by default; disabled path with -DSHERPA_ONNX_HOST_ENABLE_PDFIUM=OFF)
set(PDF_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
if(TARGET gtest AND TARGET gtest_main)
  set(PDF_GTEST_LIBS gtest_main)
else()
  find_package(GTest QUIET)
  if(GTest_FOUND)
    set(PDF_GTEST_LIBS GTest::gtest_main)
  else()
    set(PDF_GTEST_LIBS gtest_main)
  endif()
endif()

add_executable(pdf_text_layer_host_test
  "${PDF_TEST_DIR}/pdf_text_layer_host_test.cpp"
  "${PDF_CPP_ROOT}/PdfDocument.cpp"
  "${PDF_CPP_ROOT}/PdfTextLayerExtractor.cpp"
  "${PDF_CPP_ROOT}/PdfPageRasterizer.cpp"
  "${PDF_CPP_ROOT}/PdfLazySession.cpp"
  "${PDF_CPP_ROOT}/PdfStructureBuilder.cpp"
)
target_include_directories(pdf_text_layer_host_test PRIVATE
  "${PDF_CPP_ROOT}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/image"
)
target_link_libraries(pdf_text_layer_host_test PRIVATE ${PDF_GTEST_LIBS})
sherpa_host_link_pdfium(pdf_text_layer_host_test)
target_compile_definitions(pdf_text_layer_host_test PRIVATE
  SHERPA_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
)
add_test(NAME pdf_text_layer_host_test COMMAND $<TARGET_FILE:pdf_text_layer_host_test>)
set_tests_properties(pdf_text_layer_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# Offline e-document extractor (EPUB/FB2/CBZ; libarchive optional; lexbor opt-in)
set(DOC_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/document")
set(DOC_IMAGE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/image")
set(DOC_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
# Host tests enable lexbor by default so EPUB/MOBI fixtures stay green.
# Pass -DSHERPA_ONNX_HOST_ENABLE_LEXBOR=OFF to exercise DOCUMENT_LEXBOR_DISABLED.
option(SHERPA_ONNX_HOST_ENABLE_LEXBOR "Link lexbor for document_host_test" ON)
set(LEXBOR_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_TESTS_CPP OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_UTILS OFF CACHE BOOL "" FORCE)
set(LEXBOR_INSTALL_HEADERS OFF CACHE BOOL "" FORCE)
if(SHERPA_ONNX_HOST_ENABLE_LEXBOR AND NOT TARGET lexbor_static)
  add_subdirectory("${DOC_REPO_ROOT}/third_party/lexbor"
                   "${CMAKE_CURRENT_BINARY_DIR}/lexbor" EXCLUDE_FROM_ALL)
endif()

add_executable(document_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/document/document_host_test.cpp"
  "${DOC_CPP_ROOT}/DocumentExtractor.cpp"
  "${DOC_CPP_ROOT}/DocArchive.cpp"
  "${DOC_CPP_ROOT}/DocSniff.cpp"
  "${DOC_CPP_ROOT}/DocHtmlText.cpp"
  "${DOC_CPP_ROOT}/DocEpub.cpp"
  "${DOC_CPP_ROOT}/DocStructureBuild.cpp"
  "${DOC_CPP_ROOT}/DocFb2.cpp"
  "${DOC_CPP_ROOT}/DocComic.cpp"
  "${DOC_CPP_ROOT}/DocArchiveSource.cpp"
  "${DOC_CPP_ROOT}/DocMobi.cpp"
  "${DOC_REPO_ROOT}/third_party/pugixml/src/pugixml.cpp"
  "${DOC_IMAGE_ROOT}/decode/ImageDecoder.cpp"
)
target_include_directories(document_host_test PRIVATE
  "${DOC_CPP_ROOT}"
  "${DOC_REPO_ROOT}/third_party/pugixml/src"
  "${DOC_IMAGE_ROOT}"
  "${DOC_IMAGE_ROOT}/decode"
)
target_link_libraries(document_host_test PRIVATE ${PDF_GTEST_LIBS})
target_compile_definitions(document_host_test PRIVATE
  SHERPA_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
)
if(SHERPA_ONNX_HOST_ENABLE_LEXBOR)
  target_include_directories(document_host_test PRIVATE
    "${DOC_REPO_ROOT}/third_party/lexbor/source")
  target_link_libraries(document_host_test PRIVATE lexbor_static)
  target_compile_definitions(document_host_test PRIVATE SHERPA_ONNX_HAS_LEXBOR=1)
  message(STATUS "document_host_test: lexbor enabled")
else()
  message(STATUS "document_host_test: lexbor disabled (DOCUMENT_LEXBOR_DISABLED stub)")
endif()
find_path(LIBARCHIVE_INCLUDE_DIR archive.h
  HINTS /opt/homebrew/opt/libarchive/include /opt/homebrew/include /usr/local/include /usr/include)
find_library(LIBARCHIVE_LIBRARY archive
  HINTS /opt/homebrew/opt/libarchive/lib /opt/homebrew/lib /usr/local/lib /usr/lib)
if(LIBARCHIVE_INCLUDE_DIR AND LIBARCHIVE_LIBRARY)
  target_include_directories(document_host_test PRIVATE "${LIBARCHIVE_INCLUDE_DIR}")
  target_link_libraries(document_host_test PRIVATE "${LIBARCHIVE_LIBRARY}")
  target_compile_definitions(document_host_test PRIVATE HAVE_LIBARCHIVE=1)
  message(STATUS "document_host_test: libarchive enabled")
else()
  message(STATUS "document_host_test: libarchive not found (disabled-stub cases only)")
endif()
add_test(NAME document_host_test COMMAND $<TARGET_FILE:document_host_test>)
set_tests_properties(document_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# No-follow recursive delete of model / download paths (no libarchive needed).
add_executable(archive_remove_tree_test
  "${CMAKE_CURRENT_SOURCE_DIR}/archive/archive_remove_tree_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/archive/sherpa-onnx-archive-remove-tree.cpp"
)
target_include_directories(archive_remove_tree_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/archive")
if(TARGET GTest::gtest_main)
  target_link_libraries(archive_remove_tree_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(archive_remove_tree_test PRIVATE gtest_main)
  target_include_directories(archive_remove_tree_test PRIVATE ${gtest_SOURCE_DIR}/include ${gtest_SOURCE_DIR})
endif()
add_test(NAME archive_remove_tree_test COMMAND $<TARGET_FILE:archive_remove_tree_test>)

# Archive extractor (the one libarchive extractor of Android and iOS): hostile archives, resume, SHA.
# Needs libarchive; skipped when the host has none (the extractor's disabled stub has nothing to test).
find_path(ARCHIVE_TEST_LIBARCHIVE_INCLUDE_DIR archive.h
  HINTS /opt/homebrew/opt/libarchive/include /opt/homebrew/include /usr/local/include /usr/include)
find_library(ARCHIVE_TEST_LIBARCHIVE_LIBRARY archive
  HINTS /opt/homebrew/opt/libarchive/lib /opt/homebrew/lib /usr/local/lib /usr/lib)
if(ARCHIVE_TEST_LIBARCHIVE_INCLUDE_DIR AND ARCHIVE_TEST_LIBARCHIVE_LIBRARY)
  set(ARCHIVE_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
  add_executable(archive_extract_security_test
    "${CMAKE_CURRENT_SOURCE_DIR}/archive/archive_extract_security_test.cpp"
    "${ARCHIVE_CPP_ROOT}/archive/sherpa-onnx-archive-extractor.cpp"
    "${ARCHIVE_CPP_ROOT}/crypto/sha256.cpp"
  )
  target_include_directories(archive_extract_security_test PRIVATE
    "${ARCHIVE_CPP_ROOT}"
    "${ARCHIVE_CPP_ROOT}/archive"
    "${ARCHIVE_CPP_ROOT}/common"
    "${ARCHIVE_TEST_LIBARCHIVE_INCLUDE_DIR}"
  )
  target_link_libraries(archive_extract_security_test PRIVATE
    ${PDF_GTEST_LIBS} "${ARCHIVE_TEST_LIBARCHIVE_LIBRARY}")
  target_compile_definitions(archive_extract_security_test PRIVATE HAVE_LIBARCHIVE=1)
  add_test(NAME archive_extract_security_test COMMAND $<TARGET_FILE:archive_extract_security_test>)
  message(STATUS "archive_extract_security_test: libarchive enabled")
else()
  message(STATUS "archive_extract_security_test: libarchive not found (skipped)")
endif()

add_executable(reader_tap_host_test reader/reader_tap_host_test.cpp)
target_include_directories(reader_tap_host_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/reader")
target_link_libraries(reader_tap_host_test PRIVATE ${PDF_GTEST_LIBS})
add_test(NAME reader_tap_host_test COMMAND $<TARGET_FILE:reader_tap_host_test>)

# Reader core (structure → ReaderDocument, textHash, tracker); reuses the
# document extractor for fixture-based tests.
set(READER_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
add_executable(reader_host_test
  "${SO_JSON_SOURCE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/reader/reader_host_test.cpp"
  "${READER_CPP_ROOT}/reader/ReaderTextHash.cpp"
  "${READER_CPP_ROOT}/reader/ReaderRegistry.cpp"
  "${READER_CPP_ROOT}/reader/ReaderTracker.cpp"
  "${READER_CPP_ROOT}/reader/ReaderHighlights.cpp"
  "${READER_CPP_ROOT}/reader/ReaderSentences.cpp"
  "${READER_CPP_ROOT}/reader/ReaderMarkers.cpp"
  "${READER_CPP_ROOT}/reader/ReaderLayout.cpp"
  "${READER_CPP_ROOT}/reader/ReaderOcrText.cpp"
  "${READER_CPP_ROOT}/reader/ReaderTextSlice.cpp"
  "${READER_CPP_ROOT}/reader/ReaderSidecar.cpp"
  "${READER_CPP_ROOT}/reader/ReaderJson.cpp"
  "${READER_CPP_ROOT}/reader/ReaderFileHash.cpp"
  "${READER_CPP_ROOT}/crypto/sha256.cpp"
  "${DOC_CPP_ROOT}/DocumentExtractor.cpp"
  "${DOC_CPP_ROOT}/DocArchive.cpp"
  "${DOC_CPP_ROOT}/DocSniff.cpp"
  "${DOC_CPP_ROOT}/DocHtmlText.cpp"
  "${DOC_CPP_ROOT}/DocEpub.cpp"
  "${DOC_CPP_ROOT}/DocStructureBuild.cpp"
  "${DOC_CPP_ROOT}/DocFb2.cpp"
  "${DOC_CPP_ROOT}/DocComic.cpp"
  "${DOC_CPP_ROOT}/DocArchiveSource.cpp"
  "${DOC_CPP_ROOT}/DocMobi.cpp"
  "${DOC_REPO_ROOT}/third_party/pugixml/src/pugixml.cpp"
  "${DOC_IMAGE_ROOT}/decode/ImageDecoder.cpp"
  "${PDF_CPP_ROOT}/PdfDocument.cpp"
  "${PDF_CPP_ROOT}/PdfTextLayerExtractor.cpp"
  "${PDF_CPP_ROOT}/PdfStructureBuilder.cpp"
)
target_include_directories(reader_host_test PRIVATE
  "${READER_CPP_ROOT}"
  "${READER_CPP_ROOT}/reader"
  "${PDF_CPP_ROOT}"
  "${DOC_CPP_ROOT}"
  "${DOC_REPO_ROOT}/third_party/pugixml/src"
  "${DOC_IMAGE_ROOT}"
  "${DOC_IMAGE_ROOT}/decode"
)
target_link_libraries(reader_host_test PRIVATE ${PDF_GTEST_LIBS})
sherpa_host_link_pdfium(reader_host_test)
target_compile_definitions(reader_host_test PRIVATE
  SHERPA_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
)
if(SHERPA_ONNX_HOST_ENABLE_LEXBOR AND LIBARCHIVE_INCLUDE_DIR AND LIBARCHIVE_LIBRARY)
  target_include_directories(reader_host_test PRIVATE
    "${DOC_REPO_ROOT}/third_party/lexbor/source" "${LIBARCHIVE_INCLUDE_DIR}")
  target_link_libraries(reader_host_test PRIVATE lexbor_static "${LIBARCHIVE_LIBRARY}")
  target_compile_definitions(reader_host_test PRIVATE
    SHERPA_ONNX_HAS_LEXBOR=1 HAVE_LIBARCHIVE=1)
  add_test(NAME reader_host_test COMMAND $<TARGET_FILE:reader_host_test>)
  set_tests_properties(reader_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
else()
  # Offset and slicing tests that construct the reader snapshot without an EPUB fixture.
  add_test(NAME reader_host_test COMMAND $<TARGET_FILE:reader_host_test>
    --gtest_filter=ReaderTextSlice.MalformedPrefixKeepsHtmlStyleAndReaderOffsetsAligned:ReaderTextHash.*)
endif()

# --- Shared codec layer (no video/image includes) ---
set(CODEC_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
set(CODEC_SOURCES
  "${CODEC_CPP_ROOT}/codec/CodecTypes.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecCatalog.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecCaps.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecArbiter.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecPolicy.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecEvents.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecRuntime.cpp"
  "${CODEC_CPP_ROOT}/codec/CodecProfiles.cpp"
)
if(GTest_FOUND)
  set(CODEC_GTEST_LIBS GTest::gtest_main)
else()
  set(CODEC_GTEST_LIBS gtest_main)
endif()
add_executable(codec_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/codec/codec_plan_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/codec/codec_caps_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/codec/codec_arbiter_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/codec/codec_selector_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/common/codec_catalog_isolation.cpp"
  ${CODEC_SOURCES}
)
target_include_directories(codec_host_test PRIVATE
  "${CODEC_CPP_ROOT}"
  "${CMAKE_CURRENT_SOURCE_DIR}/codec"
)
target_link_libraries(codec_host_test PRIVATE ${CODEC_GTEST_LIBS})
find_package(Threads REQUIRED)
target_link_libraries(codec_host_test PRIVATE Threads::Threads)
add_test(NAME codec_host_test COMMAND $<TARGET_FILE:codec_host_test>)
set_tests_properties(codec_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# --- VideoBuffer host tests (C++ SOT; FakeDecoder, no device) ---
# Compile libyuv from the submodule via third_party/libyuv_prebuilt wrapper CMake.
# Other host-test jobs that do not init this submodule skip these targets.
set(VIDEO_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/video")
set(VIDEOBUFFER_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/videobuffer")
set(LIBYUV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libyuv")
set(LIBYUV_PREBUILT "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libyuv_prebuilt")
if(EXISTS "${LIBYUV_ROOT}/include/libyuv.h")
if(GTest_FOUND)
  set(VIDEOBUFFER_GTEST_LIBS GTest::gtest_main)
else()
  set(VIDEOBUFFER_GTEST_LIBS gtest_main)
endif()

if(NOT TARGET yuv)
  add_subdirectory("${LIBYUV_PREBUILT}" "${CMAKE_CURRENT_BINARY_DIR}/libyuv")
endif()

set(VIDEOBUFFER_CORE_SOURCES
  ${CODEC_SOURCES}
  "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
  "${VIDEO_CPP_ROOT}/core/FileIo.cpp"
  "${VIDEO_CPP_ROOT}/core/ColorConvert.cpp"
  "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
  "${VIDEO_CPP_ROOT}/core/MemoryBudget.cpp"
  "${VIDEO_CPP_ROOT}/core/FrameSlab.cpp"
  "${VIDEO_CPP_ROOT}/core/DecodedFrameCache.cpp"
  "${VIDEO_CPP_ROOT}/audio/AudioTimeline.cpp"
  "${VIDEO_CPP_ROOT}/audio/AudioPacketReader.cpp"
  "${VIDEO_CPP_ROOT}/audio/FfmpegAudioDecoder.cpp"
  "${VIDEO_CPP_ROOT}/audio/VideoAudioExtractor.cpp"
  "${VIDEO_CPP_ROOT}/audio/LiveAudioTap.cpp"
  "${VIDEO_CPP_ROOT}/live/AudioPacketRing.cpp"
  "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
  "${VIDEO_CPP_ROOT}/demux/FfmpegDemuxer.cpp"
  "${VIDEO_CPP_ROOT}/demux/FfmpegProbe.cpp"
  "${VIDEO_CPP_ROOT}/decode/FakeDecoder.cpp"
  "${VIDEO_CPP_ROOT}/decode/FfmpegVideoDecoder.cpp"
  "${VIDEO_CPP_ROOT}/decode/DecoderFactory.cpp"
  "${VIDEO_CPP_ROOT}/decode/DecoderPool.cpp"
  "${VIDEO_CPP_ROOT}/decode/DecodeSession.cpp"
  "${VIDEO_CPP_ROOT}/decode/ThinningPlanner.cpp"
  "${VIDEO_CPP_ROOT}/encode/EncoderFactory.cpp"
  "${VIDEO_CPP_ROOT}/encode/FakeEncoder.cpp"
  "${VIDEO_CPP_ROOT}/encode/EncoderInputMode.cpp"
  "${VIDEO_CPP_ROOT}/encode/HdrExportSupport.cpp"
  "${VIDEO_CPP_ROOT}/encode/FfmpegVideoEncoder.cpp"
  "${VIDEO_CPP_ROOT}/encode/VideoExportSession.cpp"
  "${VIDEO_CPP_ROOT}/encode/CompositionSources.cpp"
  "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
  "${VIDEO_CPP_ROOT}/encode/ExportAudio.cpp"
  "${VIDEO_CPP_ROOT}/encode/OverlayCompositor.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixPlan.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixSource.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixRender.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixStretch.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixEngine.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixPlayer.cpp"
  "${VIDEO_CPP_ROOT}/mix/AudioMixer.cpp"
  "${VIDEO_CPP_ROOT}/mix/MixBridge.cpp"
  "${VIDEO_CPP_ROOT}/peaks/PeaksAccumulator.cpp"
  "${VIDEO_CPP_ROOT}/peaks/PeaksStore.cpp"
  "${VIDEO_CPP_ROOT}/peaks/PeaksCompute.cpp"
  "${VIDEO_CPP_ROOT}/peaks/PeaksBridge.cpp"
  "${VIDEO_CPP_ROOT}/peaks/PeaksRaster.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/PaResample.cpp"
  "${VIDEO_CPP_ROOT}/encode/ExportText.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/AudioRegistry.cpp"
  "${WAV_HEADER_SOURCE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer/ByteBufferPool.cpp"
  "${VIDEO_CPP_ROOT}/VideoEntry.cpp"
  "${VIDEO_CPP_ROOT}/OfflineVideoEntry.cpp"
  "${VIDEO_CPP_ROOT}/VideoRegistry.cpp"
  "${VIDEO_CPP_ROOT}/VideoFrameAccess.cpp"
  "${VIDEO_CPP_ROOT}/VideoPacketReader.cpp"
  "${VIDEO_CPP_ROOT}/VideoImageBridge.cpp"
  "${VIDEO_CPP_ROOT}/live/EncodedPacketRing.cpp"
  "${VIDEO_CPP_ROOT}/live/PacketSpool.cpp"
  "${VIDEO_CPP_ROOT}/live/LiveVideoEntry.cpp"
  "${VIDEO_CPP_ROOT}/live/LiveIngest.cpp"
  "${VIDEO_CPP_ROOT}/preview/PlaybackController.cpp"
  "${VIDEO_CPP_ROOT}/preview/PlaybackClock.cpp"
  "${VIDEO_CPP_ROOT}/preview/FrameScheduler.cpp"
  "${VIDEO_CPP_ROOT}/preview/PreviewPlayer.cpp"
  "${VIDEO_CPP_ROOT}/preview/PreviewDynamicRange.cpp"
  "${VIDEO_CPP_ROOT}/preview/PreviewOptions.cpp"
  "${VIDEO_CPP_ROOT}/preview/DisplayDecoderChoice.cpp"
  "${VIDEO_CPP_ROOT}/preview/SurfaceCodecRenderer.cpp"
  "${VIDEO_CPP_ROOT}/preview/CompositorRenderer.cpp"
  "${VIDEO_CPP_ROOT}/preview/LayerSources.cpp"
)

# GPU compositor core (compose/): host-only, no GPU.
set(COMPOSE_SOURCES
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
  "${VIDEO_CPP_ROOT}/compose/GpuDecodeSession.cpp"
  "${VIDEO_CPP_ROOT}/compose/FrameUpload.cpp"
  "${VIDEO_CPP_ROOT}/compose/EncodePipeline.cpp"
  "${VIDEO_CPP_ROOT}/compose/ReadbackSink.cpp"
  "${VIDEO_CPP_ROOT}/compose/StillReadback.cpp"
  "${VIDEO_CPP_ROOT}/compose/EncoderColour.cpp"
  "${VIDEO_CPP_ROOT}/compose/DecoderBudget.cpp"
  "${VIDEO_CPP_ROOT}/compose/ImageDecode.cpp"
  "${VIDEO_CPP_ROOT}/compose/CompositionSpec.cpp"
  "${SO_JSON_SOURCE}"
  "${VIDEO_CPP_ROOT}/compose/text/TextSpec.cpp"
  "${VIDEO_CPP_ROOT}/compose/text/TextRuns.cpp"
  "${VIDEO_CPP_ROOT}/compose/text/TextAtlas.cpp"
  "${VIDEO_CPP_ROOT}/compose/text/TextStage.cpp"
)

add_executable(videobuffer_core_host_test
  "${VIDEOBUFFER_TEST_DIR}/aligned_buffer_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/eos_slot_wait_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/encoder_input_slot_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/encoder_eos_drain_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/fileio_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/colorconvert_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/timeline_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/bitstream_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/stream_hdr_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/hdr_export_support_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/memory_budget_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/frame_slab_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/decoded_cache_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/decode_session_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/thinning_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/registry_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/memory_pressure_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/live_ring_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/live_spool_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/iterator_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/decoder_pool_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/encoder_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/encoder_input_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/export_session_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/export_parts_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/export_composition_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/probe_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/vt_os_gate_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/memory_pressure_map_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/audio_timeline_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_controller_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_lifecycle_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/display_layer_geometry_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_live_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_sync_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_fallback_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_surface_handover_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_reorder_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_review_fix_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_options_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/preview_live_hold_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/clock_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/frame_scheduler_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/codec_callback_queue_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/pcm_ring_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/audio_drain_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/live_audio_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/audio_mix_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/audio_mix_stretch_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/audio_mix_player_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/audio_peaks_test.cpp"
  "${VIDEOBUFFER_TEST_DIR}/live_events_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/common/codec_catalog_isolation.cpp"
  ${VIDEOBUFFER_CORE_SOURCES}
)
set(IMAGE_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/image")
set(PDF_CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/pdf")
target_sources(videobuffer_core_host_test PRIVATE
  "${IMAGE_CPP_ROOT}/ImageMmapThreshold.cpp"
  "${IMAGE_CPP_ROOT}/ImageRegistry.cpp"
  "${IMAGE_CPP_ROOT}/ImageFileLazyBackend.cpp"
  "${IMAGE_CPP_ROOT}/live/LiveImageEntry.cpp"
  "${IMAGE_CPP_ROOT}/decode/ImageDecoder.cpp"
  "${IMAGE_CPP_ROOT}/decode/ImageDecodeSelect.cpp"
  "${IMAGE_CPP_ROOT}/encode/ImageEncodeSelect.cpp"
  "${IMAGE_CPP_ROOT}/ImageFrameEncoder.cpp"
  "${PDF_CPP_ROOT}/PdfDocument.cpp"
  "${PDF_CPP_ROOT}/PdfPageRasterizer.cpp"
  "${PDF_CPP_ROOT}/PdfLazySession.cpp"
)
# G6: the preview player builds the compositor renderer (no GPU platform here).
# E5: the compositor decodes a composition through the decode-ahead.
target_sources(videobuffer_core_host_test PRIVATE
  ${COMPOSE_SOURCES}
  "${VIDEO_CPP_ROOT}/compose/GpuExportPlatform.cpp"
  "${VIDEO_CPP_ROOT}/compose/DecodeAhead.cpp"
)
target_include_directories(videobuffer_core_host_test PRIVATE
  "${VIDEO_CPP_ROOT}"
  "${VIDEOBUFFER_TEST_DIR}"
  "${LIBYUV_ROOT}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
  "${IMAGE_CPP_ROOT}"
  "${IMAGE_CPP_ROOT}/decode"
  "${PDF_CPP_ROOT}"
)
target_link_libraries(videobuffer_core_host_test PRIVATE
  ${VIDEOBUFFER_GTEST_LIBS} yuv
)
find_package(Threads REQUIRED)
target_link_libraries(videobuffer_core_host_test PRIVATE Threads::Threads)
if(APPLE)
  # AudioRegistry.cpp (export audio from an AudioBuffer) uses vDSP.
  target_link_libraries(videobuffer_core_host_test PRIVATE "-framework Accelerate")
endif()

set(VIDEOBUFFER_SANITIZE "" CACHE STRING "asan|thread for videobuffer_core_host_test")
if(VIDEOBUFFER_SANITIZE STREQUAL "address")
  target_compile_options(videobuffer_core_host_test PRIVATE
    -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(videobuffer_core_host_test PRIVATE
    -fsanitize=address,undefined)
elseif(VIDEOBUFFER_SANITIZE STREQUAL "thread")
  target_compile_options(videobuffer_core_host_test PRIVATE
    -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(videobuffer_core_host_test PRIVATE -fsanitize=thread)
endif()

add_test(NAME videobuffer_core_host_test COMMAND $<TARGET_FILE:videobuffer_core_host_test>)
set_tests_properties(videobuffer_core_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

if(TARGET PkgConfig::LIBAV)
  add_executable(videobuffer_demux_host_test
    "${VIDEOBUFFER_TEST_DIR}/demux_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/audio_demux_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/audio_decode_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/audio_extract_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/audio_priming_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_session_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_parts_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_composition_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_layers_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_colour_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_text_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_audio_offset_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/mkv_bframe_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_seek_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_audio_end_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_decoder_lost_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/probe_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/ffmpeg_video_decode_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/color_range_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/decoder_fallback_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/live_audio_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/audio_mix_ffmpeg_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/audio_peaks_ffmpeg_test.cpp"
    "${VIDEO_CPP_ROOT}/mix/MixFileDecode.cpp"
    "${VIDEO_CPP_ROOT}/peaks/PeaksFile.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/audio/AudioDecodeSession.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/common/native_diag_stub.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/compose/compose_export_parity_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/compose/compose_probe_clips_test.cpp"
    "${VIDEO_CPP_ROOT}/compose/probe/ProbeClips.cpp"
    "${VIDEO_CPP_ROOT}/compose/probe/ProbeClipData.cpp"
    "${VIDEOBUFFER_TEST_DIR}/live_audio_held_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/live_ingest_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_leftovers_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_live_sound_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_display_busy_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_decoder_unavailable_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/preview_loop_sound_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/live_bframe_order_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/common/codec_catalog_isolation.cpp"
    ${VIDEOBUFFER_CORE_SOURCES}
    ${COMPOSE_SOURCES}
    "${IMAGE_CPP_ROOT}/ImageMmapThreshold.cpp"
    "${IMAGE_CPP_ROOT}/ImageRegistry.cpp"
    "${IMAGE_CPP_ROOT}/ImageFileLazyBackend.cpp"
    "${IMAGE_CPP_ROOT}/live/LiveImageEntry.cpp"
    "${IMAGE_CPP_ROOT}/ImageFrameEncoder.cpp"
    "${IMAGE_CPP_ROOT}/decode/ImageDecoder.cpp"
    "${IMAGE_CPP_ROOT}/decode/ImageDecodeSelect.cpp"
    "${IMAGE_CPP_ROOT}/encode/ImageEncodeSelect.cpp"
    "${PDF_CPP_ROOT}/PdfDocument.cpp"
    "${PDF_CPP_ROOT}/PdfPageRasterizer.cpp"
    "${PDF_CPP_ROOT}/PdfLazySession.cpp"
  )
  target_include_directories(videobuffer_demux_host_test PRIVATE
    "${VIDEO_CPP_ROOT}"
    "${VIDEOBUFFER_TEST_DIR}"
    "${LIBYUV_ROOT}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${IMAGE_CPP_ROOT}"
    "${IMAGE_CPP_ROOT}/decode"
    "${PDF_CPP_ROOT}"
  )
  target_compile_definitions(videobuffer_demux_host_test PRIVATE HAVE_FFMPEG=1)
  target_link_libraries(videobuffer_demux_host_test PRIVATE
    PkgConfig::LIBAV ${VIDEOBUFFER_GTEST_LIBS} yuv Threads::Threads
  )
  if(APPLE)
    target_link_libraries(videobuffer_demux_host_test PRIVATE "-framework Accelerate")
  endif()
  if(VIDEOBUFFER_SANITIZE STREQUAL "address")
    target_compile_options(videobuffer_demux_host_test PRIVATE
      -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(videobuffer_demux_host_test PRIVATE
      -fsanitize=address,undefined)
  endif()
  add_test(NAME videobuffer_demux_host_test COMMAND $<TARGET_FILE:videobuffer_demux_host_test>)
  set_tests_properties(videobuffer_demux_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  # G5: the export renders on the GPU compositor (Metal on the macOS host).
  set(GPU_EXPORT_SOURCES
    "${VIDEO_CPP_ROOT}/compose/DecodeAhead.cpp"
    "${VIDEO_CPP_ROOT}/compose/GpuExportPlatform.cpp"
    "${VIDEO_CPP_ROOT}/encode/ExportMux.cpp"
    "${VIDEO_CPP_ROOT}/encode/ExportGate.cpp"
    "${VIDEO_CPP_ROOT}/encode/GpuExportVideo.cpp"
    "${VIDEOBUFFER_TEST_DIR}/gpu_export_host.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_gpu_pause_test.cpp"
    "${VIDEOBUFFER_TEST_DIR}/export_task_tracker_test.cpp"
  )
  target_sources(videobuffer_demux_host_test PRIVATE ${GPU_EXPORT_SOURCES})
  # G6: the preview on the compositor (fake GPU + FFmpeg upload; Metal parity on Apple).
  target_sources(videobuffer_demux_host_test PRIVATE
    "${VIDEOBUFFER_TEST_DIR}/preview_compositor_test.cpp"
  )
  target_include_directories(videobuffer_demux_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/compose"
  )
  if(APPLE)
    enable_language(OBJCXX)
    set(GPU_EXPORT_APPLE_SOURCES
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/AppleGpuExport.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/CoreTextRasterizer.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/ImageIOImageDecoder.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferFrames.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferSink.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/VideoToolboxDecoder.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/VideoToolboxEncoder.mm"
    )
    target_sources(videobuffer_demux_host_test PRIVATE ${GPU_EXPORT_APPLE_SOURCES})
    set_source_files_properties(
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferFrames.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferSink.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/CoreTextRasterizer.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/ImageIOImageDecoder.mm"
      PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_include_directories(videobuffer_demux_host_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer"
    )
    target_link_libraries(videobuffer_demux_host_test PRIVATE
      "-framework CoreText" "-framework CoreGraphics" "-framework ImageIO"
      "-framework Metal" "-framework CoreVideo" "-framework Foundation"
      "-framework AVFoundation" "-framework CoreMedia" "-framework VideoToolbox")

    # G5 export matrix: VideoExportSession::Run with VideoToolbox / FFmpeg /
    # libvpx on Metal over scripts/compose/export_matrix.py's cases, checked
    # by its `verify` step (ffprobe / ffmpeg).
    add_executable(export_matrix_host
      "${VIDEOBUFFER_TEST_DIR}/export_matrix_host.mm"
      "${VIDEO_CPP_ROOT}/compose/DecodeAhead.cpp"
      "${VIDEO_CPP_ROOT}/compose/GpuExportPlatform.cpp"
      "${VIDEO_CPP_ROOT}/encode/ExportMux.cpp"
      "${VIDEO_CPP_ROOT}/encode/ExportGate.cpp"
      "${VIDEO_CPP_ROOT}/encode/GpuExportVideo.cpp"
      ${GPU_EXPORT_APPLE_SOURCES}
      ${VIDEOBUFFER_CORE_SOURCES}
      ${COMPOSE_SOURCES}
      "${CMAKE_CURRENT_SOURCE_DIR}/common/codec_catalog_isolation.cpp"
      "${IMAGE_CPP_ROOT}/ImageMmapThreshold.cpp"
      "${IMAGE_CPP_ROOT}/ImageRegistry.cpp"
      "${IMAGE_CPP_ROOT}/ImageFileLazyBackend.cpp"
      "${IMAGE_CPP_ROOT}/live/LiveImageEntry.cpp"
      "${IMAGE_CPP_ROOT}/ImageFrameEncoder.cpp"
      "${IMAGE_CPP_ROOT}/decode/ImageDecoder.cpp"
      "${IMAGE_CPP_ROOT}/decode/ImageDecodeSelect.cpp"
      "${IMAGE_CPP_ROOT}/encode/ImageEncodeSelect.cpp"
      "${PDF_CPP_ROOT}/PdfDocument.cpp"
      "${PDF_CPP_ROOT}/PdfPageRasterizer.cpp"
      "${PDF_CPP_ROOT}/PdfLazySession.cpp"
    )
    set_source_files_properties("${VIDEOBUFFER_TEST_DIR}/export_matrix_host.mm"
      PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_include_directories(export_matrix_host PRIVATE
      "${VIDEO_CPP_ROOT}"
      "${VIDEOBUFFER_TEST_DIR}"
      "${LIBYUV_ROOT}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audiobuffer"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
      "${IMAGE_CPP_ROOT}"
      "${IMAGE_CPP_ROOT}/decode"
      "${PDF_CPP_ROOT}"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer"
    )
    target_compile_definitions(export_matrix_host PRIVATE HAVE_FFMPEG=1)
    target_link_libraries(export_matrix_host PRIVATE
      PkgConfig::LIBAV ${VIDEOBUFFER_GTEST_LIBS} yuv Threads::Threads "-framework Accelerate"
      "-framework CoreText" "-framework CoreGraphics" "-framework ImageIO"
      "-framework Metal" "-framework CoreVideo" "-framework Foundation"
      "-framework AVFoundation" "-framework CoreMedia" "-framework VideoToolbox")
    add_test(NAME export_matrix_host_test
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/compose/run_export_matrix_host.sh"
              $<TARGET_FILE:export_matrix_host> "${CMAKE_CURRENT_BINARY_DIR}/export-matrix")
    set_tests_properties(export_matrix_host_test PROPERTIES
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    )
    # E23: canvas, fit, crop and blur on the rotated clips; sizes against
    # getExportOutputSize, pictures against an ffmpeg rendering.
    add_test(NAME export_matrix_canvas_host_test
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/compose/run_export_matrix_host.sh"
              $<TARGET_FILE:export_matrix_host> "${CMAKE_CURRENT_BINARY_DIR}/export-matrix-canvas"
              --canvas
    )
    set_tests_properties(export_matrix_canvas_host_test PROPERTIES
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    )
    # E25: HDR -> SDR tone mapping, keep-HDR (VideoToolbox HEVC Main10, tags,
    # mdcv / clli), Log and LUTs, checked against a plain-Python reference of
    # the ITU formulas and ffmpeg's lut3d / lut1d.
    add_test(NAME export_matrix_colour_host_test
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/compose/run_export_matrix_host.sh"
              $<TARGET_FILE:export_matrix_host> "${CMAKE_CURRENT_BINARY_DIR}/export-matrix-colour"
              --colour
    )
    set_tests_properties(export_matrix_colour_host_test PROPERTIES
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    )
  endif()
  message(STATUS "videobuffer_demux_host_test enabled")
endif()

# --- GPU compositor core (compose/): scene model, SceneBuilder, colour math ---
# Host-only, no GPU: the CPU reference (test/cpp/compose) is what the backend
# golden tests compare against. libyuv only for the rotation cross-check.
set(COMPOSE_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/compose")
add_executable(compose_host_test
  "${COMPOSE_TEST_DIR}/compose_color_math_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_color_stage_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_colour_e25_test.cpp"
  "${VIDEO_CPP_ROOT}/preview/PreviewDynamicRange.cpp"
  "${COMPOSE_TEST_DIR}/compose_scene_builder_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_canvas_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_reference_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_gpu_device_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_shader_contract_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_renderer_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_external_colour_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_gpu_input_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_encode_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_text_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_layers_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_color_string_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_spec_names_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_error_codes_test.cpp"
  "${COMPOSE_TEST_DIR}/compose_decoder_budget_test.cpp"
  "${COMPOSE_TEST_DIR}/reference_renderer.cpp"
  ${COMPOSE_SOURCES}
  "${VIDEO_CPP_ROOT}/encode/FakeEncoder.cpp"
  "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
  "${VIDEO_CPP_ROOT}/core/ColorConvert.cpp"
  "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
  "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
  "${VIDEO_CPP_ROOT}/decode/FakeDecoder.cpp"
)
target_include_directories(compose_host_test PRIVATE
  "${VIDEO_CPP_ROOT}"
  "${COMPOSE_TEST_DIR}"
  "${VIDEOBUFFER_TEST_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${LIBYUV_ROOT}/include"
)
# G5: the export's decode-ahead and colour description.
target_sources(compose_host_test PRIVATE
  "${COMPOSE_TEST_DIR}/compose_gpu_export_test.cpp"
  "${VIDEO_CPP_ROOT}/compose/DecodeAhead.cpp"
  "${VIDEO_CPP_ROOT}/compose/GpuExportPlatform.cpp"
)
target_link_libraries(compose_host_test PRIVATE ${VIDEOBUFFER_GTEST_LIBS} yuv)
add_test(NAME compose_host_test COMMAND $<TARGET_FILE:compose_host_test>)
set_tests_properties(compose_host_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

if(APPLE)
  enable_language(OBJCXX)
  # The mixer's live output on the sample buffer renderer + synchronizer clock (iOS path).
  target_sources(videobuffer_core_host_test PRIVATE
    "${VIDEOBUFFER_TEST_DIR}/audio_mix_sb_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/SampleBufferAudioRenderer.mm"
  )
  target_include_directories(videobuffer_core_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview"
  )
  target_link_libraries(videobuffer_core_host_test PRIVATE
    "-framework AVFoundation" "-framework CoreMedia" "-framework Foundation"
  )
  add_executable(videobuffer_vt_host_test
    "${VIDEOBUFFER_TEST_DIR}/vt_host_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/VideoToolboxDecoder.mm"
    "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
    "${VIDEO_CPP_ROOT}/core/FileIo.cpp"
    "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
    "${VIDEO_CPP_ROOT}/decode/DecoderFactory.cpp"
    "${VIDEO_CPP_ROOT}/decode/FakeDecoder.cpp"
    ${CODEC_SOURCES}
  )
  target_include_directories(videobuffer_vt_host_test PRIVATE
    "${VIDEO_CPP_ROOT}"
    "${VIDEOBUFFER_TEST_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
    "${LIBYUV_ROOT}/include"
  )
  target_link_libraries(videobuffer_vt_host_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS}
    "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo"
    "-framework Foundation"
  )
  add_test(NAME videobuffer_vt_host_test COMMAND $<TARGET_FILE:videobuffer_vt_host_test>)
  set_tests_properties(videobuffer_vt_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )

  add_executable(videobuffer_sb_host_test
    "${VIDEOBUFFER_TEST_DIR}/sb_host_test.mm"
    "${VIDEOBUFFER_TEST_DIR}/sb_silent_clock_test.mm"
    "${VIDEOBUFFER_TEST_DIR}/sb_output_reset_test.mm"
    "${VIDEOBUFFER_TEST_DIR}/sb_layer_lifetime_test.mm"
    "${VIDEOBUFFER_TEST_DIR}/sb_session_lost_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/SampleBufferAudioRenderer.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/SampleBufferVideoRenderer.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/DecodedSampleBufferRenderer.mm"
    "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
    "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
  )
  set_source_files_properties(
    "${VIDEOBUFFER_TEST_DIR}/sb_layer_lifetime_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/SampleBufferVideoRenderer.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/DecodedSampleBufferRenderer.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc"
  )
  target_include_directories(videobuffer_sb_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview"
    "${VIDEO_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  )
  target_link_libraries(videobuffer_sb_host_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS}
    "-framework AVFoundation" "-framework CoreMedia" "-framework Foundation"
    "-framework QuartzCore" "-framework VideoToolbox" "-framework CoreVideo"
  )
  add_test(NAME videobuffer_sb_host_test COMMAND $<TARGET_FILE:videobuffer_sb_host_test>)

  # The iOS PCM player session: what a seek or a restart does to the play state after the end.
  add_executable(pcm_player_session_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/pcm/pcm_player_session_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/pcm/PcmPlayerRegistry.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/pcm/stubs/PaAudioSessionCoordinatorStub.mm"
  )
  set_source_files_properties(
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/pcm/PcmPlayerRegistry.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/pcm/pcm_player_session_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/pcm/stubs/PaAudioSessionCoordinatorStub.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc"
  )
  target_include_directories(pcm_player_session_host_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/pcm/stubs"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/pcm"
  )
  target_link_libraries(pcm_player_session_host_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS}
    "-framework AVFoundation" "-framework Foundation"
  )
  add_test(NAME pcm_player_session_host_test COMMAND $<TARGET_FILE:pcm_player_session_host_test>)

  # Generated compositor MSL compiles with the system Metal compiler.
  add_executable(compose_msl_host_test "${COMPOSE_TEST_DIR}/compose_msl_compile_test.mm")
  set_source_files_properties("${COMPOSE_TEST_DIR}/compose_msl_compile_test.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(compose_msl_host_test PRIVATE "${VIDEO_CPP_ROOT}")
  target_link_libraries(compose_msl_host_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS} "-framework Metal" "-framework Foundation")
  add_test(NAME compose_msl_host_test COMMAND $<TARGET_FILE:compose_msl_host_test>)

  # E26: the Apple text engine (CoreText + CoreGraphics) on the host.
  add_executable(compose_text_host_test
    "${COMPOSE_TEST_DIR}/compose_text_apple_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/CoreTextRasterizer.mm"
    "${SO_JSON_SOURCE}"
    "${VIDEO_CPP_ROOT}/compose/text/TextSpec.cpp"
    "${VIDEO_CPP_ROOT}/compose/text/TextRuns.cpp"
  )
  set_source_files_properties(
    "${COMPOSE_TEST_DIR}/compose_text_apple_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/CoreTextRasterizer.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(compose_text_host_test PRIVATE
    "${VIDEO_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose")
  target_link_libraries(compose_text_host_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS} "-framework CoreText" "-framework CoreGraphics"
    "-framework CoreFoundation" "-framework Foundation")
  add_test(NAME compose_text_host_test COMMAND $<TARGET_FILE:compose_text_host_test>)

  # E24: layer images through ImageIO (EXIF orientation, alpha, maxSide).
  add_executable(compose_image_host_test
    "${COMPOSE_TEST_DIR}/compose_image_apple_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/ImageIOImageDecoder.mm"
    "${VIDEO_CPP_ROOT}/compose/ImageDecode.cpp"
    "${VIDEO_CPP_ROOT}/compose/DecoderBudget.cpp"
  )
  set_source_files_properties(
    "${COMPOSE_TEST_DIR}/compose_image_apple_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/ImageIOImageDecoder.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(compose_image_host_test PRIVATE
    "${VIDEO_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose")
  target_link_libraries(compose_image_host_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS} "-framework ImageIO" "-framework CoreGraphics"
    "-framework CoreFoundation" "-framework Foundation" "-framework VideoToolbox"
    "-framework CoreMedia")
  add_test(NAME compose_image_host_test COMMAND $<TARGET_FILE:compose_image_host_test>)
  set_tests_properties(compose_image_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )

  # Compositor golden tests on the real GPU (Metal backend): scenes rendered
  # and read back, compared with the CPU reference. The same suite runs on
  # GLES through scripts/compose/run_gles_goldens.sh.
  # G3: golden_vt_metal.mm decodes the fixtures with VideoToolbox in its GPU
  # output mode and binds the pixel buffers through the texture cache.
  add_executable(compose_metal_golden_test
    "${COMPOSE_TEST_DIR}/golden/compose_golden_test.cpp"
    "${COMPOSE_TEST_DIR}/golden/golden_metal_main.mm"
    "${COMPOSE_TEST_DIR}/golden/golden_vt_metal.mm"
    "${COMPOSE_TEST_DIR}/reference_renderer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferFrames.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/VideoToolboxDecoder.mm"
    ${COMPOSE_SOURCES}
    "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
    "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
    "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
    "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
  )
  set_source_files_properties(
    "${COMPOSE_TEST_DIR}/golden/golden_metal_main.mm"
    "${COMPOSE_TEST_DIR}/golden/golden_vt_metal.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferFrames.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(compose_metal_golden_test PRIVATE
    "${VIDEO_CPP_ROOT}"
    "${COMPOSE_TEST_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  )
  target_link_libraries(compose_metal_golden_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS} "-framework Metal" "-framework CoreVideo"
    "-framework Foundation" "-framework AVFoundation" "-framework CoreMedia"
    "-framework VideoToolbox")
  add_test(NAME compose_metal_golden_test COMMAND $<TARGET_FILE:compose_metal_golden_test>)
  set_tests_properties(compose_metal_golden_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )

  # X-5: object lifetimes of the Metal device (open buffer at destruction, no
  # autorelease pool on the export / render threads).
  add_executable(compose_metal_lifetime_test
    "${COMPOSE_TEST_DIR}/golden/metal_lifetime_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
    ${COMPOSE_SOURCES}
    "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
    "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
    "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
    "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
  )
  set_source_files_properties(
    "${COMPOSE_TEST_DIR}/golden/metal_lifetime_test.mm"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(compose_metal_lifetime_test PRIVATE
    "${VIDEO_CPP_ROOT}"
    "${COMPOSE_TEST_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  )
  target_link_libraries(compose_metal_lifetime_test PRIVATE
    ${VIDEOBUFFER_GTEST_LIBS} "-framework Metal" "-framework CoreVideo"
    "-framework Foundation")
  add_test(NAME compose_metal_lifetime_test COMMAND $<TARGET_FILE:compose_metal_lifetime_test>)

  # G4: VideoToolbox decode -> renderer -> encoder input (VT pool, Metal
  # readback into VT buffers / libvpx) -> file, on the real GPU and encoder.
  # The files are checked by scripts/compose/verify_encode.py (ffprobe/ffmpeg).
  if(TARGET PkgConfig::LIBAV)
    add_executable(compose_encode_metal_test
      "${COMPOSE_TEST_DIR}/golden/encode_vt_metal_test.mm"
      "${COMPOSE_TEST_DIR}/golden/encode_mux_host.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/MetalGpuDevice.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferFrames.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferSink.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/VideoToolboxDecoder.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/VideoToolboxEncoder.mm"
      "${VIDEO_CPP_ROOT}/encode/FfmpegVideoEncoder.cpp"
      "${VIDEO_CPP_ROOT}/encode/EncoderInputMode.cpp"
      ${COMPOSE_SOURCES}
      "${VIDEO_CPP_ROOT}/core/Timeline.cpp"
      "${VIDEO_CPP_ROOT}/core/AlignedBuffer.cpp"
      "${VIDEO_CPP_ROOT}/demux/BitstreamUtil.cpp" "${VIDEO_CPP_ROOT}/demux/StreamHdr.cpp"
      "${VIDEO_CPP_ROOT}/encode/ExportPlan.cpp"
    )
    set_source_files_properties(
      "${COMPOSE_TEST_DIR}/golden/encode_vt_metal_test.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose/PixelBufferSink.mm"
      PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_include_directories(compose_encode_metal_test PRIVATE
      "${VIDEO_CPP_ROOT}"
      "${COMPOSE_TEST_DIR}"
      "${COMPOSE_TEST_DIR}/golden"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/compose"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
      "${LIBYUV_ROOT}/include"
    )
    target_compile_definitions(compose_encode_metal_test PRIVATE HAVE_FFMPEG=1
      ENCODE_OUT_DEFAULT="${CMAKE_CURRENT_BINARY_DIR}/compose-encode-out")
    target_link_libraries(compose_encode_metal_test PRIVATE
      PkgConfig::LIBAV ${VIDEOBUFFER_GTEST_LIBS} yuv "-framework Metal" "-framework CoreVideo"
      "-framework Foundation" "-framework AVFoundation" "-framework CoreMedia"
      "-framework VideoToolbox")
    add_test(NAME compose_encode_metal_test COMMAND $<TARGET_FILE:compose_encode_metal_test>)
    set_tests_properties(compose_encode_metal_test PROPERTIES
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    )
  endif()

  # The iOS preview renderers on a real B-frame clip: the demux, the timeline and the
  # FFmpeg decoder of the demux target, the display layer of the host's AVFoundation.
  if(TARGET videobuffer_demux_host_test)
    set_source_files_properties("${VIDEOBUFFER_TEST_DIR}/sb_bframe_seek_test.mm"
      PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_sources(videobuffer_demux_host_test PRIVATE
      "${VIDEOBUFFER_TEST_DIR}/sb_bframe_seek_test.mm"
      "${VIDEOBUFFER_TEST_DIR}/vt_flush_test.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/SampleBufferAudioRenderer.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/SampleBufferVideoRenderer.mm"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview/DecodedSampleBufferRenderer.mm"
    )
    target_include_directories(videobuffer_demux_host_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer/preview"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/videobuffer"
    )
    target_link_libraries(videobuffer_demux_host_test PRIVATE
      "-framework AVFoundation" "-framework CoreMedia" "-framework Foundation"
      "-framework QuartzCore" "-framework VideoToolbox" "-framework CoreVideo"
    )
  endif()
endif()

else()
  message(STATUS "videobuffer host tests skipped (git submodule update --init third_party/libyuv)")
endif()

# Compositor shaders: the checked-in GLSL ES / MSL outputs must match the
# GLSL 4.50 sources (hashes always; a full rebuild when the pinned glslang /
# SPIRV-Cross are installed). Regenerate with scripts/shaders/build.sh.
add_test(NAME compose_shaders_current
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/shaders/check.sh")
set_tests_properties(compose_shaders_current PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

# --- SLID SpokenLanguageIdWrapper host tests (shared C API) ---
# The sherpa-dependent host tests (slid, audio tagging, punctuation, vad, kws, stt, tts) link a
# libsherpa-onnx-c-api built from the submodule's commit (third_party/sherpa-onnx) with the patches of
# third_party/sherpa-onnx-prebuilt/patches; they include the headers of that same patched build
# (<out-dir>/include), so a library of another commit or patch set cannot skew header and library. There is no default: without SHERPA_ONNX_HOST_LIBDIR
# (cache variable or environment variable) these tests are not built. Build the library with
# third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh <out-dir> and pass <out-dir>/lib.
# When the variable is set, test/cpp/cmake/verify_sherpa_host_lib.cmake checks at configure time (it
# fails, never skips) and again on every ctest run (fixture sherpa_host_lib_verify, required by all
# sherpa-dependent tests): the submodule checkout is at the recorded commit, libsherpa-onnx-c-api and
# libsherpa-onnx-cxx-api and the patched headers (<out-dir>/include, first on the include path of the tests) are present, a libonnxruntime directory is known, and the BUILD_INFO.txt of the
# build script records platform=host, this commit, the sha256 of every patch file and the ORT version.
# At run time each executable additionally compares SherpaOnnxGetVersionStr / GetGitSha1 / GetGitDate
# with the strings of the submodule's version.cc (sherpa_lib_guard.cpp) and fails on a mismatch.
set(SHERPA_ONNX_HOST_LIBDIR "" CACHE PATH
  "Directory with libsherpa-onnx-c-api (dylib/so) and its BUILD_INFO.txt, from third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh, for the sherpa-dependent host tests")
set(SHERPA_ONNX_HOST_ORT_LIBDIR "" CACHE PATH
  "Directory with the libonnxruntime that libsherpa-onnx-c-api was built against (default: the host ORT of this file)")
set(_SLID_HOST_LIBDIR "${SHERPA_ONNX_HOST_LIBDIR}")
if(_SLID_HOST_LIBDIR STREQUAL "" AND DEFINED ENV{SHERPA_ONNX_HOST_LIBDIR})
  set(_SLID_HOST_LIBDIR "$ENV{SHERPA_ONNX_HOST_LIBDIR}")
endif()

set(_SLID_ORT_LIBDIR "")
if(NOT "${SHERPA_ONNX_HOST_ORT_LIBDIR}" STREQUAL "")
  set(_SLID_ORT_LIBDIR "${SHERPA_ONNX_HOST_ORT_LIBDIR}")
elseif(DEFINED _ORT_HOST_LIBDIR AND NOT "${_ORT_HOST_LIBDIR}" STREQUAL "")
  set(_SLID_ORT_LIBDIR "${_ORT_HOST_LIBDIR}")
endif()

set(_SLID_HAS_C_API FALSE)
set(_SHERPA_EXPECTED_VERSION "")
if(NOT "${_SLID_HOST_LIBDIR}" STREQUAL "")
  if("${_SLID_ORT_LIBDIR}" STREQUAL "")
    message(FATAL_ERROR "SHERPA_ONNX_HOST_LIBDIR is set but no ONNX Runtime library directory is known: set SHERPA_ONNX_HOST_ORT_LIBDIR (or SHERPA_ONNX_HOST_ORT_ROOT).")
  endif()
  set(_SHERPA_VERIFY_ARGS
    "-DSHERPA_VERIFY_REPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/../.."
    "-DSHERPA_VERIFY_LIBDIR=${_SLID_HOST_LIBDIR}"
    "-DSHERPA_VERIFY_ORT_LIBDIR=${_SLID_ORT_LIBDIR}")
  # The ORT version of BUILD_INFO.txt is only comparable with the version of VERSIONS when no ORT
  # override is in use.
  if("${SHERPA_ONNX_HOST_ORT_ROOT}" STREQUAL "" AND "${SHERPA_ONNX_HOST_ORT_LIBDIR}" STREQUAL "")
    list(APPEND _SHERPA_VERIFY_ARGS "-DSHERPA_VERIFY_ORT_VERSION=${SHERPA_ONNX_HOST_ORT_VERSION}")
  else()
    message(STATUS "sherpa host library: ONNX Runtime version check skipped (SHERPA_ONNX_HOST_ORT_ROOT / SHERPA_ONNX_HOST_ORT_LIBDIR override)")
  endif()
  set(_SHERPA_VERIFY_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/verify_sherpa_host_lib.cmake")
  foreach(_a IN LISTS _SHERPA_VERIFY_ARGS)
    if(_a MATCHES "^-D([^=]+)=(.*)$")
      set(${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
  endforeach()
  include("${_SHERPA_VERIFY_SCRIPT}")
  set(_SHERPA_EXPECTED_VERSION "${SHERPA_VERIFIED_VERSION}")
  set(_SHERPA_EXPECTED_GIT_SHA1 "${SHERPA_VERIFIED_GIT_SHA1}")
  set(_SHERPA_EXPECTED_GIT_DATE "${SHERPA_VERIFIED_GIT_DATE}")
  # Everything the verification reads: a change re-runs the configure (and so the check).
  file(GLOB _SHERPA_PATCH_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx-prebuilt/patches/*.patch")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${_SHERPA_PATCH_DEPENDS}
    "${_SHERPA_VERIFY_SCRIPT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx/sherpa-onnx/csrc/version.cc"
    "${_SLID_HOST_LIBDIR}/BUILD_INFO.txt"
    "${_SLID_HOST_LIBDIR}/../include/sherpa-onnx/c-api/c-api.h")
  # The headers of the patched build (build_sherpa_onnx_host.sh installs them next to lib/): every
  # target puts this directory before the submodule, whose headers lack the patched config structs.
  set(_SHERPA_HOST_INCLUDE "${_SLID_HOST_LIBDIR}/../include")
  get_filename_component(_SHERPA_HOST_INCLUDE "${_SHERPA_HOST_INCLUDE}" ABSOLUTE)
  set(_SLID_HAS_C_API TRUE)

  # The same verification on every ctest run.
  add_test(NAME sherpa_host_lib_verify
    COMMAND ${CMAKE_COMMAND} ${_SHERPA_VERIFY_ARGS} -P "${_SHERPA_VERIFY_SCRIPT}")
  set_tests_properties(sherpa_host_lib_verify PROPERTIES FIXTURES_SETUP sherpa_host_lib)
endif()

# Adds the shared runtime guard (sherpa_lib_guard.cpp): the executable fails (not skips) when the
# linked libsherpa-onnx-c-api reports another version, git sha1 or git date than the version.cc of
# third_party/sherpa-onnx.
function(sherpa_host_add_lib_guard target)
  target_sources(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/common/sherpa_lib_guard.cpp")
  target_compile_definitions(${target} PRIVATE
    SHERPA_ONNX_EXPECTED_VERSION="${_SHERPA_EXPECTED_VERSION}"
    SHERPA_ONNX_EXPECTED_GIT_SHA1="${_SHERPA_EXPECTED_GIT_SHA1}"
    SHERPA_ONNX_EXPECTED_GIT_DATE="${_SHERPA_EXPECTED_GIT_DATE}")
endfunction()

if(_SLID_HAS_C_API)
  set(SLID_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/slid")
  set(SHERPA_ONNX_SRC_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(slid_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/slid/slid_host_test.cpp"
    "${SLID_CPP_ROOT}/sherpa-onnx-slid-wrapper.cpp"
  )
  target_include_directories(slid_host_test PRIVATE
    "${SLID_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect/common"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT}"
  )
  target_link_directories(slid_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(slid_host_test PRIVATE sherpa-onnx-c-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(slid_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(slid_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(slid_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(slid_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(slid_host_test NO_LINK)
  sherpa_host_add_lib_guard(slid_host_test)
  add_test(NAME slid_host_test COMMAND $<TARGET_FILE:slid_host_test>)
  set_tests_properties(slid_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS "slid_host_test enabled (sherpa C-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "sherpa-dependent host tests not built (slid, audio_tagging, punctuation, vad, kws, stt_offline, stt_online, tts): SHERPA_ONNX_HOST_LIBDIR is not set; pass -DSHERPA_ONNX_HOST_LIBDIR=<out-dir>/lib of third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh (or the env var)")
endif()

# --- AudioTaggingWrapper host tests (shared C API) ---
# Reuses SHERPA_ONNX_HOST_LIBDIR / ORT discovery from slid_host_test above.
if(_SLID_HAS_C_API)
  set(AUDIO_TAGGING_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/audio_tagging")
  set(SHERPA_ONNX_SRC_ROOT_AT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(audio_tagging_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/audio_tagging/audio_tagging_host_test.cpp"
    "${AUDIO_TAGGING_CPP_ROOT}/sherpa-onnx-audio-tagging-wrapper.cpp"
  )
  target_include_directories(audio_tagging_host_test PRIVATE
    "${AUDIO_TAGGING_CPP_ROOT}"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_AT}"
  )
  target_link_directories(audio_tagging_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(audio_tagging_host_test PRIVATE sherpa-onnx-c-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(audio_tagging_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(audio_tagging_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(audio_tagging_host_test PRIVATE
      GTest::gtest_main)
  else()
    target_link_libraries(audio_tagging_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(audio_tagging_host_test NO_LINK)
  sherpa_host_add_lib_guard(audio_tagging_host_test)
  add_test(NAME audio_tagging_host_test
    COMMAND $<TARGET_FILE:audio_tagging_host_test>)
  set_tests_properties(audio_tagging_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "audio_tagging_host_test enabled (sherpa C-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "audio_tagging_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# --- Punctuation Offline+Online wrappers host tests (shared C API) ---
if(_SLID_HAS_C_API)
  set(PUNCTUATION_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/punctuation")
  set(SHERPA_ONNX_SRC_ROOT_PUNCT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(punctuation_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/punctuation/punctuation_host_test.cpp"
    "${PUNCTUATION_CPP_ROOT}/sherpa-onnx-punct-engine-wrapper.cpp"
  )
  target_include_directories(punctuation_host_test PRIVATE
    "${PUNCTUATION_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect/common"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_PUNCT}"
  )
  target_link_directories(punctuation_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(punctuation_host_test PRIVATE sherpa-onnx-c-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(punctuation_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(punctuation_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(punctuation_host_test PRIVATE
      GTest::gtest_main)
  else()
    target_link_libraries(punctuation_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(punctuation_host_test NO_LINK)
  sherpa_host_add_lib_guard(punctuation_host_test)
  add_test(NAME punctuation_host_test
    COMMAND $<TARGET_FILE:punctuation_host_test>)
  set_tests_properties(punctuation_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "punctuation_host_test enabled (sherpa C-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "punctuation_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# --- VadEngineWrapper host tests (shared C API) ---
if(_SLID_HAS_C_API)
  set(VAD_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/vad")
  set(SHERPA_ONNX_SRC_ROOT_VAD
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(vad_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/vad/vad_host_test.cpp"
    "${VAD_CPP_ROOT}/sherpa-onnx-vad-engine-wrapper.cpp"
  )
  target_include_directories(vad_host_test PRIVATE
    "${VAD_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_VAD}"
  )
  target_link_directories(vad_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(vad_host_test PRIVATE sherpa-onnx-c-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(vad_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(vad_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(vad_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(vad_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(vad_host_test NO_LINK)
  sherpa_host_add_lib_guard(vad_host_test)
  add_test(NAME vad_host_test COMMAND $<TARGET_FILE:vad_host_test>)
  set_tests_properties(vad_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "vad_host_test enabled (sherpa C-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "vad_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# --- KwsEngineWrapper host tests (shared C API) ---
if(_SLID_HAS_C_API)
  set(KWS_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/kws")
  set(SHERPA_ONNX_SRC_ROOT_KWS
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(kws_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/kws/kws_host_test.cpp"
    "${KWS_CPP_ROOT}/sherpa-onnx-kws-engine-wrapper.cpp"
    "${KWS_CPP_ROOT}/sherpa-onnx-kws-init.cpp"
  )
  target_include_directories(kws_host_test PRIVATE
    "${KWS_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_KWS}"
  )
  target_link_directories(kws_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(kws_host_test PRIVATE sherpa-onnx-c-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(kws_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(kws_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(kws_host_test PRIVATE GTest::gtest_main)
  else()
    target_link_libraries(kws_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(kws_host_test NO_LINK)
  sherpa_host_add_lib_guard(kws_host_test)
  add_test(NAME kws_host_test COMMAND $<TARGET_FILE:kws_host_test>)
  set_tests_properties(kws_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "kws_host_test enabled (sherpa C-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "kws_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# --- Offline SttWrapper host tests (shared CXX API) ---
if(_SLID_HAS_C_API)
  set(STT_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt")
  set(STT_DETECT_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect")
  set(SHERPA_ONNX_SRC_ROOT_STT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(stt_offline_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_offline_host_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_offline_host_detect_stubs.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_offline_config_capture_test.cpp"
    "${STT_CPP_ROOT}/sherpa-onnx-stt-engine-wrapper.cpp"
    "${STT_CPP_ROOT}/sherpa-onnx-stt-model-options.cpp"
    "${STT_CPP_ROOT}/sherpa-onnx-stt-offline-config.cpp"
    "${STT_CPP_ROOT}/sherpa-onnx-stt-text-options.cpp"
    "${STT_CPP_ROOT}/sherpa-onnx-stt-qnn-config.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_qnn_engine_host_test.cpp"
    "${STT_DETECT_ROOT}/stt/sherpa-onnx-validate-stt.cpp"
    "${STT_DETECT_ROOT}/stt/sherpa-onnx-stt-qnn.cpp"
    "${STT_DETECT_ROOT}/stt/sherpa-onnx-qnn-binary-info.cpp"
    "${STT_DETECT_ROOT}/stt/sherpa-onnx-qnn-pack-info.cpp"
    "${STT_DETECT_ROOT}/stt/sherpa-onnx-stt-online-guard-transducer.cpp"
    "${STT_DETECT_ROOT}/common/sherpa-onnx-model-detect-helper.cpp"
    "${STT_DETECT_ROOT}/common/sherpa-onnx-ort-guard-utils.cpp"
  )
  target_include_directories(stt_offline_host_test PRIVATE
    "${STT_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${STT_DETECT_ROOT}/common"
    "${STT_DETECT_ROOT}/stt"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_STT}"
    "${_ORT_HOST_INCLUDE}"
  )
  target_link_directories(stt_offline_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(stt_offline_host_test PRIVATE
    sherpa-onnx-c-api sherpa-onnx-cxx-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(stt_offline_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(stt_offline_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(stt_offline_host_test PRIVATE
      GTest::gtest_main)
  else()
    target_link_libraries(stt_offline_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(stt_offline_host_test NO_LINK)
  sherpa_host_add_lib_guard(stt_offline_host_test)
  # The debug-only OOM fault injection (ort/OomInjection.h) for the out-of-memory init tests.
  target_compile_definitions(stt_offline_host_test PRIVATE SHERPAONNX_OOM_INJECTION_HOST_TEST=1)
  # The config each attempt hands to OfflineRecognizer::Create (stt/sherpa-onnx-stt-offline-config.h).
  target_compile_definitions(stt_offline_host_test PRIVATE SHERPAONNX_STT_CONFIG_CAPTURE_HOST_TEST=1
    STT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../fixtures/stt"
    QNN_STUB_LIB="$<TARGET_FILE:qnn_runtime_stub>")
  add_dependencies(stt_offline_host_test qnn_runtime_stub)
  target_compile_options(stt_offline_host_test PRIVATE -UNDEBUG)
  add_test(NAME stt_offline_host_test
    COMMAND $<TARGET_FILE:stt_offline_host_test>)
  set_tests_properties(stt_offline_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "stt_offline_host_test enabled (sherpa C/CXX-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "stt_offline_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# --- Online OnlineSttWrapper host tests (shared CXX API) ---
if(_SLID_HAS_C_API)
  set(STT_ONLINE_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt")
  set(STT_ONLINE_DETECT_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect")
  set(SHERPA_ONNX_SRC_ROOT_STT_ONLINE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(stt_online_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_online_host_test.cpp"
    "${STT_ONLINE_CPP_ROOT}/sherpa-onnx-online-stt-engine-wrapper.cpp"
    "${STT_ONLINE_CPP_ROOT}/sherpa-onnx-online-stt-init.cpp"
    "${STT_ONLINE_DETECT_ROOT}/common/sherpa-onnx-model-path-fill.cpp"
    "${STT_ONLINE_DETECT_ROOT}/stt/sherpa-onnx-validate-online-stt.cpp"
    "${STT_ONLINE_DETECT_ROOT}/stt/sherpa-onnx-stt-qnn.cpp"
    "${STT_ONLINE_CPP_ROOT}/sherpa-onnx-stt-qnn-config.cpp"
    "${STT_ONLINE_DETECT_ROOT}/stt/sherpa-onnx-qnn-pack-info.cpp"
    "${STT_ONLINE_DETECT_ROOT}/stt/sherpa-onnx-qnn-binary-info.cpp"
    "${STT_ONLINE_DETECT_ROOT}/stt/sherpa-onnx-stt-online-guard-transducer.cpp"
    "${STT_ONLINE_DETECT_ROOT}/common/sherpa-onnx-model-detect-helper.cpp"
    "${STT_ONLINE_DETECT_ROOT}/common/sherpa-onnx-ort-guard-utils.cpp"
    "${STT_ONLINE_DETECT_ROOT}/common/onnx-model-metadata.cpp"
  )
  target_include_directories(stt_online_host_test PRIVATE
    "${STT_ONLINE_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${STT_ONLINE_DETECT_ROOT}/common"
    "${STT_ONLINE_DETECT_ROOT}/stt"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_STT_ONLINE}"
    "${_ORT_HOST_INCLUDE}"
  )
  target_link_directories(stt_online_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(stt_online_host_test PRIVATE
    sherpa-onnx-c-api sherpa-onnx-cxx-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(stt_online_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(stt_online_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(stt_online_host_test PRIVATE
      GTest::gtest_main)
  else()
    target_link_libraries(stt_online_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(stt_online_host_test NO_LINK)
  sherpa_host_add_lib_guard(stt_online_host_test)
  # The debug-only OOM fault injection (ort/OomInjection.h) for the out-of-memory init tests.
  target_compile_definitions(stt_online_host_test PRIVATE SHERPAONNX_OOM_INJECTION_HOST_TEST=1
    SHERPAONNX_STT_CONFIG_CAPTURE_HOST_TEST=1 QNN_STUB_LIB="$<TARGET_FILE:qnn_runtime_stub>")
  add_dependencies(stt_online_host_test qnn_runtime_stub)
  target_compile_options(stt_online_host_test PRIVATE -UNDEBUG)
  add_test(NAME stt_online_host_test
    COMMAND $<TARGET_FILE:stt_online_host_test>)
  set_tests_properties(stt_online_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "stt_online_host_test enabled (sherpa C/CXX-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "stt_online_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# --- TTS TtsWrapper host tests (shared CXX API) ---
if(_SLID_HAS_C_API)
  set(TTS_CPP_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/tts")
  set(TTS_DETECT_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect")
  set(SHERPA_ONNX_SRC_ROOT_TTS
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx")
  add_executable(tts_host_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tts/tts_host_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/tts/tts_host_detect_stubs.cpp"
    "${TTS_CPP_ROOT}/sherpa-onnx-tts-engine-wrapper.cpp"
    "${TTS_DETECT_ROOT}/tts/sherpa-onnx-validate-tts.cpp"
    "${TTS_DETECT_ROOT}/common/sherpa-onnx-model-detect-helper.cpp"
    "${TTS_DETECT_ROOT}/common/onnx-model-metadata.cpp"
  )
  target_include_directories(tts_host_test PRIVATE
    "${TTS_CPP_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
    "${TTS_DETECT_ROOT}/common"
    "${TTS_DETECT_ROOT}/tts"
    "${TTS_DETECT_ROOT}/stt"
    "${_SHERPA_HOST_INCLUDE}"
    "${SHERPA_ONNX_SRC_ROOT_TTS}"
  )
  target_link_directories(tts_host_test PRIVATE
    "${_SLID_HOST_LIBDIR}"
    "${_SLID_ORT_LIBDIR}"
  )
  target_link_libraries(tts_host_test PRIVATE
    sherpa-onnx-c-api sherpa-onnx-cxx-api onnxruntime)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(tts_host_test PRIVATE dl pthread)
  endif()
  set_target_properties(tts_host_test PROPERTIES
    BUILD_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
    INSTALL_RPATH "${_SLID_HOST_LIBDIR};${_SLID_ORT_LIBDIR}"
  )
  if(TARGET GTest::gtest)
    target_link_libraries(tts_host_test PRIVATE
      GTest::gtest_main)
  else()
    target_link_libraries(tts_host_test PRIVATE gtest_main)
  endif()
  sherpa_add_ort_provider(tts_host_test NO_LINK)
  sherpa_host_add_lib_guard(tts_host_test)
  # The debug-only OOM fault injection (ort/OomInjection.h) for the out-of-memory init tests.
  target_compile_definitions(tts_host_test PRIVATE SHERPAONNX_OOM_INJECTION_HOST_TEST=1)
  target_compile_options(tts_host_test PRIVATE -UNDEBUG)
  add_test(NAME tts_host_test COMMAND $<TARGET_FILE:tts_host_test>)
  set_tests_properties(tts_host_test PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  )
  message(STATUS
    "tts_host_test enabled (sherpa C/CXX-API: ${_SLID_HOST_LIBDIR})")
else()
  message(STATUS
    "tts_host_test not built (SHERPA_ONNX_HOST_LIBDIR is not set)")
endif()

# Every sherpa-dependent test needs the library verification of this ctest run.
if(_SLID_HAS_C_API)
  foreach(_t slid_host_test audio_tagging_host_test punctuation_host_test vad_host_test kws_host_test
      stt_offline_host_test stt_online_host_test tts_host_test)
    set_tests_properties(${_t} PROPERTIES FIXTURES_REQUIRED sherpa_host_lib)
  endforeach()
endif()


# Hotwords modeling unit chosen from the model (header-only helper).
add_executable(stt_modeling_unit_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_modeling_unit_test.cpp"
)
target_include_directories(stt_modeling_unit_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt"
)
target_link_libraries(stt_modeling_unit_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS})
add_test(NAME stt_modeling_unit_host_test COMMAND $<TARGET_FILE:stt_modeling_unit_host_test>)

# Tail padding of a streaming STT session (header-only helper).
add_executable(stt_online_tail_padding_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_online_tail_padding_test.cpp"
)
target_include_directories(stt_online_tail_padding_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt"
)
target_link_libraries(stt_online_tail_padding_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS})
add_test(NAME stt_online_tail_padding_host_test COMMAND $<TARGET_FILE:stt_online_tail_padding_host_test>)

# The shared parse of the STT model option blocks (typed values; links no sherpa library).
add_executable(stt_model_options_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/stt/stt_model_options_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt/sherpa-onnx-stt-model-options.cpp"
)
target_include_directories(stt_model_options_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/stt"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(stt_model_options_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS})
add_test(NAME stt_model_options_host_test COMMAND $<TARGET_FILE:stt_model_options_host_test>)

# The shared init core: scalar rules, envelope, option table, required-paths message, re-init
# registry (header-only).
add_executable(init_core_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/init/init_core_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/init/start_reservations_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/init/instance_pipelines_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/init/run_tracker_test.cpp"
)
target_include_directories(init_core_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/livePipeline"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(init_core_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS})
add_test(NAME init_core_host_test COMMAND $<TARGET_FILE:init_core_host_test>)

# Keyword-spotting init: defaults, option rows, required paths, config invariants, code row and the chunk size rule.
add_executable(kws_init_defaults_host_test
  "${CMAKE_CURRENT_SOURCE_DIR}/kws/kws_init_defaults_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/kws/sherpa-onnx-kws-init.cpp"
)
target_include_directories(kws_init_defaults_host_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/kws"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/common"
)
target_link_libraries(kws_init_defaults_host_test PRIVATE ${SEGMENTBUFFER_GTEST_LIBS})
add_test(NAME kws_init_defaults_host_test COMMAND $<TARGET_FILE:kws_init_defaults_host_test>)

# Which FFmpeg build is linked: a local prebuilt only when its version matches
# the branch's (Android CMake), and an installed iOS framework only when its
# stamp agrees with its content (setup-ios-framework.sh).
add_test(NAME ffmpeg_prebuilt_version_cmake
  COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/../cmake/ffmpeg_prebuilt_version_test.cmake")
add_test(NAME ffmpeg_ios_framework_stamp
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/ffmpeg_ios_framework_stamp_test.sh")

# --- A C++ exception from the engine must never leave a wrapper ---
# The sherpa-onnx C API is replaced by run_exceptions/fake_engine.cpp, which
# throws from Create / Run / Compute / AddPunct on demand, so the test needs no
# model and no prebuilt libsherpa-onnx-c-api. RUN_EXC_WRAPPER_ROOT points at
# another copy of android/src/main/cpp (used to show the test red on the code
# before the fix).
set(RUN_EXC_REAL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp")
if(NOT RUN_EXC_WRAPPER_ROOT)
  set(RUN_EXC_WRAPPER_ROOT "${RUN_EXC_REAL_ROOT}")
endif()
set(RUN_EXC_DETECT_DIR "${RUN_EXC_REAL_ROOT}/jni/model_detect")
add_executable(native_run_exception_test
  "${CMAKE_CURRENT_SOURCE_DIR}/run_exceptions/native_run_exception_test.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/run_exceptions/fake_engine.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/run_exceptions/diarization_cancel_test.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/diarization/sherpa-onnx-diarization-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/diarization/agglomerative-clustering.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/punctuation/sherpa-onnx-punct-engine-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/enhancement/sherpa-onnx-enhancement-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/audio_tagging/sherpa-onnx-audio-tagging-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/slid/sherpa-onnx-slid-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/kws/sherpa-onnx-kws-engine-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/kws/sherpa-onnx-kws-init.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/vad/sherpa-onnx-vad-engine-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/separation/sherpa-onnx-separation-wrapper.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/speaker-embedding/speaker-embedding-runner.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/speaker-embedding/speaker-embedding-manager.cpp"
  "${RUN_EXC_WRAPPER_ROOT}/speaker-embedding/sherpa-onnx-speaker-embedding-wrapper.cpp"
)
# Model detection / validation (enhancement init needs it); no engine calls.
target_sources(native_run_exception_test PRIVATE ${PRODUCTION_SOURCES})
target_include_directories(native_run_exception_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/run_exceptions"
  "${RUN_EXC_REAL_ROOT}"
  "${RUN_EXC_REAL_ROOT}/common"
  "${RUN_EXC_WRAPPER_ROOT}/punctuation"
  "${RUN_EXC_WRAPPER_ROOT}/enhancement"
  "${RUN_EXC_WRAPPER_ROOT}/audio_tagging"
  "${RUN_EXC_WRAPPER_ROOT}/slid"
  "${RUN_EXC_WRAPPER_ROOT}/kws"
  "${RUN_EXC_WRAPPER_ROOT}/vad"
  "${RUN_EXC_WRAPPER_ROOT}/separation"
  "${RUN_EXC_WRAPPER_ROOT}/speaker-embedding"
  "${RUN_EXC_WRAPPER_ROOT}/diarization"
  "${RUN_EXC_DETECT_DIR}/common"
  "${RUN_EXC_DETECT_DIR}/enhancement"
  "${RUN_EXC_DETECT_DIR}/stt"
  "${RUN_EXC_DETECT_DIR}/tts"
  "${RUN_EXC_DETECT_DIR}/separation"
  "${RUN_EXC_DETECT_DIR}/speaker"
  "${RUN_EXC_DETECT_DIR}/diarization"
  "${RUN_EXC_DETECT_DIR}/punctuation"
  "${RUN_EXC_DETECT_DIR}/vad"
  "${RUN_EXC_DETECT_DIR}/alignment"
  "${RUN_EXC_DETECT_DIR}/ocr"
  "${RUN_EXC_DETECT_DIR}/slid"
  "${RUN_EXC_DETECT_DIR}/kws"
  "${RUN_EXC_DETECT_DIR}/audio_tagging"
  "${RUN_EXC_REAL_ROOT}/jni"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../ios/pipeline/core"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/sherpa-onnx"
)
if(TARGET GTest::gtest)
  target_link_libraries(native_run_exception_test PRIVATE GTest::gtest_main)
else()
  target_link_libraries(native_run_exception_test PRIVATE gtest_main)
endif()
sherpa_add_ort_provider(native_run_exception_test LINK_ORT)
# The debug-only OOM fault injection (ort/OomInjection.h) is compiled in on the host
# for this test; -UNDEBUG keeps it on in a Release host build.
target_compile_definitions(native_run_exception_test PRIVATE SHERPAONNX_OOM_INJECTION_HOST_TEST=1
  SHERPAONNX_EMBEDDING_WAIT_HOST_TEST=1)
target_compile_options(native_run_exception_test PRIVATE -UNDEBUG)
add_test(NAME native_run_exception_test COMMAND $<TARGET_FILE:native_run_exception_test>)

# OcrTypes.h (OcrLoadOptions.paths) names the OcrModelPaths of sherpa-onnx-model-detect.h, the one
# type of the OCR detect result and custom init; every OCR host test sees its folder. The VAD and
# audio tagging engine wrappers parse their model type with the same kind tables.
foreach(_ocr_target ocr_instruction_host_test ppocr_host_test ocr_backend_load_host_test
                    doctr_host_test doc_vlm_host_test nemotron_parse_host_test paddleocr_vl_host_test
                    audio_tagging_host_test vad_host_test native_run_exception_test)
  if(TARGET ${_ocr_target})
    target_include_directories(${_ocr_target} PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../../android/src/main/cpp/jni/model_detect/common")
  endif()
endforeach()
