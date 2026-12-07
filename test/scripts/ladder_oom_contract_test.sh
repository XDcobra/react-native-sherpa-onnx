#!/bin/bash
# Static contract of the init attempt list. Every wrapper's
# RunProviderLadder build step must signal out of memory by THROWING (a typed std::bad_alloc or
# sherpaonnx::NativeBadAlloc), never by returning false: a `false` is a failed attempt and the
# list would go on to the next entry. Each entry names the source file and the text that does it.
# The engines with a host test (fake C API, injected OOM) assert the same at run time:
# native_run_exception_test, stt_*_host_test, tts_host_test, ctc_alignment_host_test,
# diarization_core_test, ocr_backend_load_host_test.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CPP="$ROOT/android/src/main/cpp"
fail=0
check() {
  local file="$1" needle="$2"
  if ! grep -qF -- "$needle" "$CPP/$file"; then
    echo "FAIL: $file: expected '$needle' in the RunProviderLadder build step"
    fail=1
  fi
  if ! grep -qF -- "RunProviderLadder(" "$CPP/$file"; then
    echo "FAIL: $file does not use RunProviderLadder"
    fail=1
  fi
}
# The wrappers with a host test still must not regress to `return false` for OOM.
for f in ocr/OcrBackendLoad.cpp stt/sherpa-onnx-stt-engine-wrapper.cpp stt/sherpa-onnx-online-stt-engine-wrapper.cpp \
  tts/sherpa-onnx-tts-engine-wrapper.cpp kws/sherpa-onnx-kws-engine-wrapper.cpp \
  vad/sherpa-onnx-vad-engine-wrapper.cpp punctuation/sherpa-onnx-punct-engine-wrapper.cpp \
  enhancement/sherpa-onnx-enhancement-wrapper.cpp separation/sherpa-onnx-separation-wrapper.cpp \
  audio_tagging/sherpa-onnx-audio-tagging-wrapper.cpp slid/sherpa-onnx-slid-wrapper.cpp \
  speaker-embedding/speaker-embedding-runner.cpp alignment/sherpa_onnx_ctc_alignment.cpp \
  diarization/pyannote-segmentation-model.cpp diarization/sortformer-streaming-model.cpp; do
  check "$f" 'SHERPAONNX_INJECT_OOM('
done
exit $fail
