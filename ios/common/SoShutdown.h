#pragma once

#import <Foundation/Foundation.h>

#include "init/SoGuardedReinit.h"

// There is no promise during invalidate. Keep the remaining cleanup steps independent.
template <class Cleanup>
void SoInvalidateStep(const char *operation, Cleanup cleanup) noexcept {
  sherpaonnx::NativeRunFailure failure;
  if (!sherpaonnx::GuardNativeRunReport(operation, &failure, cleanup)) {
    NSLog(@"[SherpaOnnx] invalidate: %s", failure.message.c_str());
  }
}

template <class Engine>
void SoShutdownEngines(const char *name, sherpaonnx::SoEngineRegistry<Engine> &registry) noexcept {
  sherpaonnx::SoRemoveAllGuarded(name, registry);
}

// Registries private to their bridge translation units.
extern "C" void sherpaonnx_stt_invalidate_all(void);
extern "C" void sherpaonnx_online_stt_invalidate_all(void);
extern "C" void sherpaonnx_vad_invalidate_all(void);
extern "C" void sherpaonnx_separation_invalidate_all(void);
extern "C" void sherpaonnx_punct_offline_invalidate_all(void);
extern "C" void sherpaonnx_punct_online_invalidate_all(void);
extern "C" void sherpaonnx_alignment_invalidate(void);
