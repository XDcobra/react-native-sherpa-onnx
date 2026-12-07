#!/bin/bash
# Static contract of the init attempt list for the engines that have no host test of their own
# (the OCR engine cannot be built on the host without the image subsystem). Every wrapper's
# RunProviderLadder build step must signal out of memory by THROWING (a typed std::bad_alloc or
# sherpaonnx::NativeBadAlloc), never by returning false: a `false` is a failed attempt and the
# list would go on to the next entry. Each entry names the source file and the text that does it.
# The engines with a host test (fake C API, injected OOM) assert the same at run time:
# native_run_exception_test, stt_*_host_test, tts_host_test, ctc_alignment_host_test,
# diarization_core_test.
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
# OCR: a backend Load that throws an out-of-memory exception is rethrown, not turned into false.
check ocr/OcrEngine.cpp 'if (sherpaonnx::IsOutOfMemory(e)) throw;'
check ocr/OcrEngine.cpp 'if (ladder.out_of_memory) throw sherpaonnx::NativeBadAlloc(ladder.error);'
check ocr/OcrEngine.cpp 'SHERPAONNX_INJECT_OOM("ocr", kInit);'
# The wrappers with a host test still must not regress to `return false` for OOM.
for f in stt/sherpa-onnx-stt-engine-wrapper.cpp stt/sherpa-onnx-online-stt-engine-wrapper.cpp \
  tts/sherpa-onnx-tts-engine-wrapper.cpp kws/sherpa-onnx-kws-engine-wrapper.cpp \
  vad/sherpa-onnx-vad-engine-wrapper.cpp punctuation/sherpa-onnx-punct-engine-wrapper.cpp \
  enhancement/sherpa-onnx-enhancement-wrapper.cpp separation/sherpa-onnx-separation-wrapper.cpp \
  audio_tagging/sherpa-onnx-audio-tagging-wrapper.cpp slid/sherpa-onnx-slid-wrapper.cpp \
  speaker-embedding/speaker-embedding-runner.cpp alignment/sherpa_onnx_ctc_alignment.cpp \
  diarization/pyannote-segmentation-model.cpp diarization/sortformer-streaming-model.cpp; do
  check "$f" 'SHERPAONNX_INJECT_OOM('
done
exit $fail
