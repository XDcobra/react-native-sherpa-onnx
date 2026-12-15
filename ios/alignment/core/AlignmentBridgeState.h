#pragma once

#ifdef __cplusplus

#import <Foundation/Foundation.h>

#include "alignment-engine.h"
#include "init/SoEngineRegistry.h"

#include <string>

/**
 * The alignment engines of the bridge: instance id -> engine, with leases
 * (common/init/SoEngineRegistry.h). An engine without a model is registered with a null session
 * (proportional, estimated and vad need none; accurate answers ALIGNMENT_MODEL_MISSING). Every run
 * holds a lease for its whole length; the engine owns its session (freed with the engine, no
 * process-wide session cache).
 */
inline sherpaonnx::SoEngineRegistry<sherpaonnx::AlignmentEngine> &AlignmentEngines() {
  static sherpaonnx::SoEngineRegistry<sherpaonnx::AlignmentEngine> engines;
  return engines;
}

inline std::string AlignmentInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

#endif
