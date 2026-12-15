#include "alignment-engine.h"

#include "common/SoError.h"
#include "ort/NativeRunGuard.h"
#include "sherpa_onnx_alignment_engine.hpp"

#include <exception>
#include <string>
#include <utility>

namespace sherpaonnx {

namespace {

// The message of a provider failure text `<MODULE>_PROVIDER_FAILED: <message>` without its code
// (the code travels as the kind).
std::string WithoutCode(const std::string& raw) {
  const size_t colon = raw.find(": ");
  return colon == std::string::npos ? raw : raw.substr(colon + 2);
}

}  // namespace

AlignmentInitializeResult AlignmentEngine::Initialize(const AlignmentEngineConfig& config) {
  AlignmentInitializeResult out;
  release();
  std::string invalid;
  if (!AlignmentEngineConfigInvariants(config, &invalid)) {
    out.error = invalid;
    return out;
  }
  if (!config.hasModel) {
    out.success = true;
    return out;
  }
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    session = sherpa_onnx::alignment::CreateAlignmentSession(config.modelPath, config.vocabPath, config.provider,
                                                             config.numThreads, &info);
  } catch (const std::exception& e) {
    session.reset();
    const std::string what = e.what() != nullptr ? e.what() : "";
    out.outOfMemory = IsOutOfMemory(e);
    if (out.outOfMemory) {
      out.error = what.empty() ? "alignment model out of memory" : what;
    } else if (IsProviderFailureMessage(what)) {
      out.providerFailed = true;
      out.error = WithoutCode(what);
    } else {
      out.error = what.empty() ? "alignment model creation failed" : what;
    }
  } catch (...) {
    session.reset();
    out.error = "alignment model creation failed";
  }
  // The attempt report is filled on success and on failure (also by a creation that threw).
  out.providerReport = info.report;
  out.providerAttempts = std::move(info.attempts);
  provider_report = info.report;
  if (session == nullptr) return out;
  execution_provider = info.execution_provider;
  out.executionProvider = execution_provider;
  out.success = true;
  return out;
}

sherpa_onnx::ctc_alignment::CtcAlignmentSession& AlignmentEngine::RequireSession() const {
  if (session == nullptr) {
    throw SoCodedError("ALIGNMENT_MODEL_MISSING", "this alignment engine was created without a model.");
  }
  return *session;
}

void AlignmentEngine::release() {
  session.reset();
  execution_provider.clear();
  provider_report.clear();
}

}  // namespace sherpaonnx
