#ifndef SHERPA_ONNX_SO_MODEL_DIRECTION_MISMATCH_H
#define SHERPA_ONNX_SO_MODEL_DIRECTION_MISMATCH_H

#include <string>

namespace sherpaonnx {

// Keep the detail in sync with src/detect/modelDirectionMismatch.ts.
inline std::string SoModelDirectionMismatchMessage(const char* factory, bool expectsStreaming) {
  const char* detected = expectsStreaming ? "incompatible with streaming" : "streaming-only";
  const char* expected = expectsStreaming ? "a streaming" : "an offline";
  return std::string("model is ") + detected + "; " + factory + " needs " + expected + " model";
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_MODEL_DIRECTION_MISMATCH_H
