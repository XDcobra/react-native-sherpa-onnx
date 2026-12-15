// Host tests of the shared diarization init (one Resolve per engine, both platforms): the offline
// engine (segmentation + embedding model, clustering) and the streaming engine (sortformer,
// hysteresis). The defaults, the option rows (medianWindow, the millisecond / microsecond units, the
// ranges), the required model paths (a missing one is an invalid option), the engine config
// invariants and the error kinds (-> the diarization code row). No model is loaded.
//
// Quantization: neither init detects a model natively. The TS layer resolves a model source to its
// file (detectDiarizationModel / detectSpeakerEmbeddingModel with the quantization of the source)
// before the init, so the quantization is applied there and there is no native Detect call to pass
// it to (the detect-with-quantization host tests live in model_detect_test).
#include "OptionMap.h"
#include "sherpa-onnx-diarization-init-defaults.h"
#include "sherpa-onnx-diarization-offline-init.h"
#include "sherpa-onnx-diarization-streaming-init.h"

#include <gtest/gtest.h>

#include <limits>
#include <string>
#include <vector>

using sherpaonnx::DiarizationEngineConfig;
using sherpaonnx::kDiarizationCodes;
using sherpaonnx::kDiarizationInitRows;
using sherpaonnx::kStreamingDiarizationInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveDiarizationInit;
using sherpaonnx::ResolveStreamingDiarizationInit;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
using sherpaonnx::StreamingDiarizationEngineConfig;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

OptionMap Opts(std::initializer_list<std::pair<const char*, OptionValue>> items) {
  OptionMap m;
  for (const auto& kv : items) m[kv.first] = kv.second;
  return m;
}
OptionValue S(const char* v) { return OptionValue::String(v); }
OptionValue N(double v) { return OptionValue::Number(v); }
OptionValue B(bool v) { return OptionValue::Bool(v); }

OptionMap Off(std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["segmentationModel"] = S("/m/seg.onnx");
  m["embeddingModel"] = S("/m/emb.onnx");
  return m;
}
OptionMap Str(std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["model"] = S("/m/sortformer.onnx");
  return m;
}

}  // namespace

// ---- offline ----

TEST(DiarizationOfflineInitResolve, Defaults) {
  DiarizationEngineConfig c;
  SoInitError e = ResolveDiarizationInit(Off(), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.segmentationModel, "/m/seg.onnx");
  EXPECT_EQ(c.embeddingModel, "/m/emb.onnx");
  EXPECT_FLOAT_EQ(c.windowShiftRatio, 0.1f);
  EXPECT_EQ(c.numClusters, -1);
  EXPECT_FLOAT_EQ(c.threshold, 0.5f);
  EXPECT_FALSE(c.computeConfidence);
  EXPECT_FLOAT_EQ(c.minDurationOn, 0.3f);
  EXPECT_FLOAT_EQ(c.minDurationOff, 0.5f);
  EXPECT_FLOAT_EQ(c.minActiveRatio, 0.2f);
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
}

TEST(DiarizationOfflineInitResolve, DefaultsComeFromTheSingleSource) {
  using D = sherpaonnx::DiarizationInitDefaults;
  EXPECT_FLOAT_EQ(D::kWindowShiftRatio, 0.1f);
  EXPECT_EQ(D::kNumClusters, -1);
  EXPECT_FLOAT_EQ(D::kThreshold, 0.5f);
  EXPECT_EQ(D::kMinDurationOnMs, 300);
  EXPECT_EQ(D::kMinDurationOffMs, 500);
  EXPECT_FLOAT_EQ(D::kMinActiveRatio, 0.2f);
  EXPECT_EQ(D::kNumThreads, 1);
  EXPECT_STREQ(D::kProvider, "cpu");
  EXPECT_FALSE(D::kComputeConfidence);
  EXPECT_FALSE(D::kDebug);
  // The engine config default-constructs to the same values (a caller that builds it itself).
  DiarizationEngineConfig c;
  EXPECT_FLOAT_EQ(c.minDurationOn, 0.3f);
  EXPECT_FLOAT_EQ(c.minDurationOff, 0.5f);
}

TEST(DiarizationOfflineInitResolve, OptionRows) {
  DiarizationEngineConfig c;
  SoInitError e = ResolveDiarizationInit(
      Off({{"windowShiftRatio", N(0.25)},
           {"numClusters", N(3)},
           {"threshold", N(0.7)},
           {"computeConfidence", B(true)},
           {"minDurationOnMs", N(120)},
           {"minDurationOffMs", N(800)},
           {"minActiveRatio", N(0)},
           {"numThreads", N(4)},
           {"provider", S(" xnnpack ")},
           {"debug", B(true)}}),
      &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FLOAT_EQ(c.windowShiftRatio, 0.25f);
  EXPECT_EQ(c.numClusters, 3);
  EXPECT_FLOAT_EQ(c.threshold, 0.7f);
  EXPECT_TRUE(c.computeConfidence);
  // The durations cross in ms and are stored in seconds, converted once.
  EXPECT_FLOAT_EQ(c.minDurationOn, 0.12f);
  EXPECT_FLOAT_EQ(c.minDurationOff, 0.8f);
  EXPECT_FLOAT_EQ(c.minActiveRatio, 0.0f);
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "xnnpack");
  EXPECT_TRUE(c.debug);
  // 0 ms is a real value for the durations (no "off" sentinel).
  ASSERT_FALSE(ResolveDiarizationInit(Off({{"minDurationOnMs", N(0)}}), &c).failed());
  EXPECT_FLOAT_EQ(c.minDurationOn, 0.0f);
  // Counts below their minimum take the default (numClusters <= 0 clusters by threshold).
  for (double below : {0.0, -3.0}) {
    ASSERT_FALSE(ResolveDiarizationInit(Off({{"numClusters", N(below)}}), &c).failed());
    EXPECT_EQ(c.numClusters, -1);
    ASSERT_FALSE(ResolveDiarizationInit(Off({{"numThreads", N(below)}}), &c).failed());
    EXPECT_EQ(c.numThreads, 1);
  }
  ASSERT_FALSE(ResolveDiarizationInit(Off({{"provider", S("   ")}}), &c).failed());
  EXPECT_EQ(c.provider, "cpu");
  // A hop of 0 (the documented "omitted") takes the default; 1 is the largest hop.
  ASSERT_FALSE(ResolveDiarizationInit(Off({{"windowShiftRatio", N(0)}}), &c).failed());
  EXPECT_FLOAT_EQ(c.windowShiftRatio, 0.1f);
  ASSERT_FALSE(ResolveDiarizationInit(Off({{"windowShiftRatio", N(1)}}), &c).failed());
  EXPECT_FLOAT_EQ(c.windowShiftRatio, 1.0f);
  // 0 is a real threshold; negative ones are invalid (see InvalidOptionsNameTheKey).
  ASSERT_FALSE(ResolveDiarizationInit(Off({{"threshold", N(0)}}), &c).failed());
  EXPECT_FLOAT_EQ(c.threshold, 0.0f);
}

TEST(DiarizationOfflineInitResolve, InvalidOptionsNameTheKey) {
  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"numThreads not whole", Off({{"numThreads", N(1.5)}}), "numThreads"},
      {"numClusters not whole", Off({{"numClusters", N(2.5)}}), "numClusters"},
      {"NaN", Off({{"threshold", N(kNaN)}}), "threshold"},
      {"threshold negative", Off({{"threshold", N(-0.1)}}), "threshold"},
      {"min duration on negative", Off({{"minDurationOnMs", N(-5)}}), "minDurationOnMs"},
      {"min duration off negative", Off({{"minDurationOffMs", N(-5)}}), "minDurationOffMs"},
      {"infinity", Off({{"minDurationOnMs", N(kInf)}}), "minDurationOnMs"},
      {"wrong type", Off({{"debug", S("yes")}}), "debug"},
      {"provider type", Off({{"provider", N(1)}}), "provider"},
      {"unsupported", Off({{"provider", OptionValue::Unsupported()}}), "provider"},
      {"window shift negative", Off({{"windowShiftRatio", N(-0.2)}}), "windowShiftRatio"},
      {"window shift above 1", Off({{"windowShiftRatio", N(1.5)}}), "windowShiftRatio"},
      {"min active ratio above 1", Off({{"minActiveRatio", N(1.2)}}), "minActiveRatio"},
      {"min active ratio negative", Off({{"minActiveRatio", N(-0.1)}}), "minActiveRatio"},
  };
  DiarizationEngineConfig c;
  for (const Bad& b : bad) {
    const SoInitError e = ResolveDiarizationInit(b.options, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kDiarizationCodes.codeFor(e.kind), "DIARIZATION_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
  EXPECT_EQ(ResolveDiarizationInit(Off({{"numThreads", N(1.5)}}), &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
}

TEST(DiarizationOfflineInitResolve, MissingModelPathsAreInvalidOptions) {
  DiarizationEngineConfig c;
  SoInitError e = ResolveDiarizationInit({}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "segmentationModel");
  EXPECT_STREQ(kDiarizationCodes.codeFor(e.kind), "DIARIZATION_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "diarization: missing required paths in options: segmentationModel, embeddingModel");
  e = ResolveDiarizationInit(Opts({{"segmentationModel", S("/m/seg.onnx")}, {"embeddingModel", S("   ")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "embeddingModel");
  EXPECT_EQ(e.message, "diarization: missing required paths in options: embeddingModel");
  // The paths are trimmed.
  e = ResolveDiarizationInit(Opts({{"segmentationModel", S(" /m/seg.onnx ")}, {"embeddingModel", S("/m/emb.onnx")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.segmentationModel, "/m/seg.onnx");
  // The rows run first: an invalid option wins over a missing path.
  e = ResolveDiarizationInit(Opts({{"numThreads", N(1.5)}}), &c);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(DiarizationOfflineInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kDiarizationInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"segmentationModel", "embeddingModel", "windowShiftRatio", "numClusters",
                                            "threshold", "computeConfidence", "minDurationOnMs", "minDurationOffMs",
                                            "minActiveRatio", "numThreads", "provider", "debug"}));
}

TEST(DiarizationOfflineInitResolve, EngineConfigInvariants) {
  std::string error;
  DiarizationEngineConfig c;
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("segmentationModel"), std::string::npos) << error;
  c.segmentationModel = "/m/seg.onnx";
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("embeddingModel"), std::string::npos) << error;
  c.embeddingModel = "/m/emb.onnx";
  EXPECT_TRUE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  c.windowShiftRatio = 0.f;
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("windowShiftRatio"), std::string::npos) << error;
  c.windowShiftRatio = 0.1f;
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  c.numThreads = 1;
  c.minActiveRatio = 2.f;
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  c.minActiveRatio = 0.2f;
  c.minDurationOff = -1.f;
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
  c.minDurationOff = 0.5f;
  c.provider.clear();
  EXPECT_FALSE(sherpaonnx::DiarizationEngineConfigInvariants(c, &error));
}

TEST(DiarizationOfflineInitResolve, LoadErrorKinds) {
  sherpaonnx::DiarizationInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::DiarizationLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::DiarizationLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::DiarizationLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.invalidArgument = true;
  EXPECT_EQ(sherpaonnx::DiarizationLoadError(r).kind, SoInitErrorKind::kInvalidOption);
  r.invalidArgument = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::DiarizationLoadError(r).message, "Diarization engine load failed");
}

TEST(DiarizationInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kInvalidOption), "DIARIZATION_INVALID_ARGUMENT");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kModel), "DIARIZATION_INIT_FAILED");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kDetect), "DIARIZATION_INIT_FAILED");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kLoad), "DIARIZATION_INIT_FAILED");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kOutOfMemory), "DIARIZATION_OUT_OF_MEMORY");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kProvider), "DIARIZATION_PROVIDER_FAILED");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kBusy), "DIARIZATION_INSTANCE_BUSY");
  EXPECT_STREQ(kDiarizationCodes.codeFor(SoInitErrorKind::kInstance), "DIARIZATION_INSTANCE_NOT_FOUND");
}

// ---- streaming ----

TEST(DiarizationStreamingInitResolve, Defaults) {
  StreamingDiarizationEngineConfig c;
  SoInitError e = ResolveStreamingDiarizationInit(Str(), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelPath, "/m/sortformer.onnx");
  EXPECT_EQ(c.metadataPath, "");
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  EXPECT_FLOAT_EQ(c.onset, 0.5f);
  EXPECT_FLOAT_EQ(c.offset, 0.5f);
  EXPECT_EQ(c.padOnsetUs, 0);
  EXPECT_EQ(c.padOffsetUs, 0);
  EXPECT_FLOAT_EQ(c.minDurationOn, 0.0f);
  EXPECT_FLOAT_EQ(c.minDurationOff, 0.5f);
  EXPECT_EQ(c.medianWindow, 11);
  EXPECT_EQ(c.chunkLen, -1);
  EXPECT_EQ(c.rightContext, -1);
  EXPECT_EQ(c.fifoLen, -1);
  EXPECT_EQ(c.latencyPreset, "");
}

TEST(DiarizationStreamingInitResolve, DefaultsComeFromTheSingleSource) {
  using D = sherpaonnx::StreamingDiarizationInitDefaults;
  EXPECT_EQ(D::kNumThreads, 1);
  EXPECT_STREQ(D::kProvider, "cpu");
  EXPECT_FLOAT_EQ(D::kOnset, 0.5f);
  EXPECT_FLOAT_EQ(D::kOffset, 0.5f);
  EXPECT_EQ(D::kPadOnsetUs, 0);
  EXPECT_EQ(D::kMinDurationOnMs, 0);
  EXPECT_EQ(D::kMinDurationOffMs, 500);
  EXPECT_EQ(D::kMedianWindow, 11);
  EXPECT_EQ(D::kChunkLen, -1);
}

TEST(DiarizationStreamingInitResolve, OptionRows) {
  StreamingDiarizationEngineConfig c;
  SoInitError e = ResolveStreamingDiarizationInit(
      Str({{"metadata", S(" /m/meta.json ")},
           {"numThreads", N(2)},
           {"provider", S("coreml")},
           {"debug", B(true)},
           {"onset", N(0.6)},
           {"offset", N(0.4)},
           {"padOnsetUs", N(250000)},
           {"padOffsetUs", N(120000)},
           {"minDurationOnMs", N(200)},
           {"minDurationOffMs", N(900)},
           {"medianWindow", N(5)},
           {"chunkLen", N(6)},
           {"rightContext", N(7)},
           {"fifoLen", N(40)},
           {"latencyPreset", S(" low ")}}),
      &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.metadataPath, "/m/meta.json");
  EXPECT_EQ(c.numThreads, 2);
  EXPECT_EQ(c.provider, "coreml");
  EXPECT_TRUE(c.debug);
  EXPECT_FLOAT_EQ(c.onset, 0.6f);
  EXPECT_FLOAT_EQ(c.offset, 0.4f);
  // The padding stays in microseconds in the config (the wrapper converts for the post-processor).
  EXPECT_EQ(c.padOnsetUs, 250000);
  EXPECT_EQ(c.padOffsetUs, 120000);
  EXPECT_FLOAT_EQ(c.minDurationOn, 0.2f);
  EXPECT_FLOAT_EQ(c.minDurationOff, 0.9f);
  EXPECT_EQ(c.medianWindow, 5);
  EXPECT_EQ(c.chunkLen, 6);
  EXPECT_EQ(c.rightContext, 7);
  EXPECT_EQ(c.fifoLen, 40);
  EXPECT_EQ(c.latencyPreset, "low");
}

TEST(DiarizationStreamingInitResolve, MedianWindowBelowOneTakesTheDefault) {
  StreamingDiarizationEngineConfig c;
  for (double below : {0.0, -4.0}) {
    ASSERT_FALSE(ResolveStreamingDiarizationInit(Str({{"medianWindow", N(below)}}), &c).failed());
    EXPECT_EQ(c.medianWindow, 11);
  }
  ASSERT_FALSE(ResolveStreamingDiarizationInit(Str({{"medianWindow", N(1)}}), &c).failed());
  EXPECT_EQ(c.medianWindow, 1);
  EXPECT_EQ(ResolveStreamingDiarizationInit(Str({{"medianWindow", N(2.5)}}), &c).key, "medianWindow");
  // chunkLen / fifoLen below 1 and rightContext below 0 take the model's own value.
  ASSERT_FALSE(ResolveStreamingDiarizationInit(Str({{"chunkLen", N(0)}, {"fifoLen", N(-2)}, {"rightContext", N(-3)}}), &c).failed());
  EXPECT_EQ(c.chunkLen, -1);
  EXPECT_EQ(c.fifoLen, -1);
  EXPECT_EQ(c.rightContext, -1);
  ASSERT_FALSE(ResolveStreamingDiarizationInit(Str({{"rightContext", N(0)}}), &c).failed());
  EXPECT_EQ(c.rightContext, 0);
}

TEST(DiarizationStreamingInitResolve, InvalidOptionsNameTheKey) {
  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"numThreads not whole", Str({{"numThreads", N(1.5)}}), "numThreads"},
      {"NaN", Str({{"onset", N(kNaN)}}), "onset"},
      {"onset above 1", Str({{"onset", N(1.5)}}), "onset"},
      {"offset negative", Str({{"offset", N(-0.1)}}), "offset"},
      {"pad negative", Str({{"padOnsetUs", N(-1)}}), "padOnsetUs"},
      {"min duration on negative", Str({{"minDurationOnMs", N(-1)}}), "minDurationOnMs"},
      {"min duration off negative", Str({{"minDurationOffMs", N(-1)}}), "minDurationOffMs"},
      {"pad not whole", Str({{"padOffsetUs", N(1.5)}}), "padOffsetUs"},
      {"infinity", Str({{"minDurationOffMs", N(kInf)}}), "minDurationOffMs"},
      {"wrong type", Str({{"debug", S("yes")}}), "debug"},
      {"preset type", Str({{"latencyPreset", N(1)}}), "latencyPreset"},
      {"unsupported", Str({{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  StreamingDiarizationEngineConfig c;
  for (const Bad& b : bad) {
    const SoInitError e = ResolveStreamingDiarizationInit(b.options, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kDiarizationCodes.codeFor(e.kind), "DIARIZATION_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
  }
}

TEST(DiarizationStreamingInitResolve, MissingModelIsAnInvalidOption) {
  StreamingDiarizationEngineConfig c;
  SoInitError e = ResolveStreamingDiarizationInit({}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "model");
  EXPECT_EQ(e.message, "streaming diarization: missing required paths in options: model");
  e = ResolveStreamingDiarizationInit(Opts({{"model", S("  ")}}), &c);
  EXPECT_EQ(e.key, "model");
}

TEST(DiarizationStreamingInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kStreamingDiarizationInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"model", "metadata", "numThreads", "provider", "debug", "onset", "offset",
                                            "padOnsetUs", "padOffsetUs", "minDurationOnMs", "minDurationOffMs",
                                            "medianWindow", "chunkLen", "rightContext", "fifoLen", "latencyPreset"}));
}

TEST(DiarizationStreamingInitResolve, EngineConfigInvariants) {
  std::string error;
  StreamingDiarizationEngineConfig c;
  EXPECT_FALSE(sherpaonnx::StreamingDiarizationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("model path"), std::string::npos) << error;
  c.modelPath = "/m/sortformer.onnx";
  EXPECT_TRUE(sherpaonnx::StreamingDiarizationEngineConfigInvariants(c, &error));
  c.medianWindow = 0;
  EXPECT_FALSE(sherpaonnx::StreamingDiarizationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("medianWindow >= 1"), std::string::npos) << error;
  c.medianWindow = 11;
  c.onset = 2.f;
  EXPECT_FALSE(sherpaonnx::StreamingDiarizationEngineConfigInvariants(c, &error));
  c.onset = 0.5f;
  c.padOffsetUs = -1;
  EXPECT_FALSE(sherpaonnx::StreamingDiarizationEngineConfigInvariants(c, &error));
  c.padOffsetUs = 0;
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::StreamingDiarizationEngineConfigInvariants(c, &error));
  c.numThreads = 1;
  // A wrapper rejects a config that breaks one (no clamping), without touching the model.
  c.medianWindow = 0;
  sherpaonnx::StreamingDiarizationWrapper wrapper;
  const auto r = wrapper.initialize(c);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.invalidArgument);
  EXPECT_FALSE(wrapper.isInitialized());
  EXPECT_EQ(sherpaonnx::StreamingDiarizationLoadError(r).kind, SoInitErrorKind::kInvalidOption);
}

TEST(DiarizationStreamingInitResolve, LoadErrorKinds) {
  sherpaonnx::StreamingDiarizationInitResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::StreamingDiarizationLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::StreamingDiarizationLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::StreamingDiarizationLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::StreamingDiarizationLoadError(r).message, "Streaming diarization engine load failed");
}
