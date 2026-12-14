#include "TtsEngineStore.h"


sherpaonnx::SoEngineRegistry<sherpaonnx::TtsWrapper> g_tts_engines;

SoInstancePipelines &TtsLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

std::string TtsInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

void RejectTtsError(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kTtsCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

TtsLease AcquireTtsOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  TtsLease lease = g_tts_engines.acquire(iid, &status);
  if (!lease) RejectTtsError(reject, sherpaonnx::SoRegistryError(status, "TTS", iid));
  return lease;
}
