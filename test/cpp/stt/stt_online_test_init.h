// Test helpers of the streaming STT wrapper tests: the options the tests set, resolved through
// the shared ResolveOnlineSttInit (tested in stt_online_init_defaults_test.cpp) and loaded by the
// wrapper. A resolve failure comes back as a failed result whose errorCode is the STT code row of
// its kind, so a test can assert what a caller sees.
#pragma once

#include "OptionMap.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-online-stt-init.h"

#include <string>

namespace online_test {

using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;

/** The path map of a custom init (a blank path is dropped by the envelope). */
inline OptionMap PathMap(const sherpaonnx::OnlineSttModelPaths& p) {
  OptionMap m;
  const auto put = [&m](const char* key, const std::string& v) { m[key] = OptionValue::String(v); };
  put("encoder", p.encoder);
  put("decoder", p.decoder);
  put("joiner", p.joiner);
  put("tokens", p.tokens);
  put("model", p.model);
  put("bpeVocab", p.bpeVocab);
  put("qnnEncoder", p.qnn.encoder);
  put("qnnDecoder", p.qnn.decoder);
  put("qnnJoiner", p.qnn.joiner);
  return m;
}

inline sherpaonnx::OnlineSttInitResult Load(sherpaonnx::OnlineSttWrapper& stt, const OptionMap& options,
                                            const OptionMap& paths) {
  sherpaonnx::OnlineSttEngineConfig config;
  const sherpaonnx::SoInitError error = sherpaonnx::ResolveOnlineSttInit(options, paths, &config);
  if (error.failed()) {
    sherpaonnx::OnlineSttInitResult failed;
    failed.error = error.message;
    failed.errorCode = sherpaonnx::kSttCodes.codeFor(error.kind);
    return failed;
  }
  return stt.initialize(config);
}

inline sherpaonnx::OnlineSttInitResult InitCustom(sherpaonnx::OnlineSttWrapper& stt,
                                                  const sherpaonnx::OnlineSttModelPaths& paths, OptionMap options) {
  options["initMode"] = OptionValue::String("custom");
  return Load(stt, options, PathMap(paths));
}

inline sherpaonnx::OnlineSttInitResult InitAuto(sherpaonnx::OnlineSttWrapper& stt, const std::string& modelDir,
                                                OptionMap options) {
  options["modelDir"] = OptionValue::String(modelDir);
  return Load(stt, options, {});
}

}  // namespace online_test
