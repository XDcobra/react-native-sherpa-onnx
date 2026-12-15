#include "TtsEngineStore.h"
#include "SoReject.h"


sherpaonnx::SoEngineRegistry<sherpaonnx::TtsWrapper> g_tts_engines;

SoInstancePipelines &TtsLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

TtsLease AcquireTtsOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  TtsLease lease = g_tts_engines.acquire(iid, &status);
  if (!lease) SoRejectInitError(reject, sherpaonnx::kTtsCodes, sherpaonnx::SoRegistryError(status, "TTS", iid));
  return lease;
}
