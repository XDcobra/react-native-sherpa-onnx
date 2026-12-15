#pragma once

#ifdef __cplusplus

#import <Foundation/Foundation.h>

#include "OcrEngine.h"
#include "OcrRunTracker.h"
#include "init/SoEngineRegistry.h"

#include <string>

/**
 * The OCR engines of the bridge: instance id -> engine, with leases (common/init/SoEngineRegistry.h).
 * Every recognize holds a lease for its whole run; a destroy or re-init stops the runs of the
 * instance first (sherpa_onnx::ocr::OcrRuns()).
 */
inline sherpaonnx::SoEngineRegistry<sherpa_onnx::ocr::OcrEngine> &OcrEngines() {
  static sherpaonnx::SoEngineRegistry<sherpa_onnx::ocr::OcrEngine> engines;
  return engines;
}

/** The run registration of one recognize; it ends with the run (the block owns a shared_ptr of it). */
struct OcrRunScope {
  OcrRunScope(std::string id, sherpa_onnx::ocr::OcrRunPtr r) : instanceId(std::move(id)), run(std::move(r)) {}
  OcrRunScope(const OcrRunScope &) = delete;
  OcrRunScope &operator=(const OcrRunScope &) = delete;
  ~OcrRunScope() { sherpa_onnx::ocr::OcrRuns().End(instanceId, run); }
  std::string instanceId;
  sherpa_onnx::ocr::OcrRunPtr run;
};

inline std::string OcrInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

#endif
