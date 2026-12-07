// The init attempt list of the SDK's own diarization sessions (Sortformer, pyannote
// segmentation): out of memory ends the list and keeps the module's code; a provider no engine
// knows is an unavailable attempt, never cpu. The OOM injection point sits inside the ladder's
// build step, so this is the path a real std::bad_alloc from session creation takes.

#include <gtest/gtest.h>

#include <string>

#include "diarization-types.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"
#include "pyannote-segmentation-model.h"
#include "sortformer-streaming-model.h"

namespace sherpaonnx::diarization {
namespace {

struct ScopedOomInjection {
  explicit ScopedOomInjection(const char* spec) { SetOomInjectionOverride(spec); }
  ~ScopedOomInjection() { SetOomInjectionOverride(nullptr); }
};

size_t Count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
  return n;
}

TEST(DiarizationProviderInit, SortformerOutOfMemoryEndsTheListAndKeepsItsCode) {
  ScopedOomInjection injection("diarization:init");
  sherpa_onnx::ClearProviderReport();
  SortformerStreamingModel model;
  StreamingDiarizerConfig config;
  config.model_path = "/nonexistent/sortformer.onnx";
  config.provider = "cpu\ncpu";
  const Status st = model.Initialize(config);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrOutOfMemory) << st.message;
  const std::string report = sherpa_onnx::TakeProviderReport();
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  EXPECT_EQ(Count(report, "\"outcome\""), 1u) << report;
}

TEST(DiarizationProviderInit, PyannoteOutOfMemoryEndsTheListAndKeepsItsCode) {
  ScopedOomInjection injection("diarization:init");
  sherpa_onnx::ClearProviderReport();
  PyannoteSegmentationModel model;
  PyannoteLoadOptions options;
  options.model_path = "/nonexistent/segmentation.onnx";
  options.provider = "cpu\ncpu";
  const Status st = model.Load(options);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrOutOfMemory) << st.message;
  const std::string report = sherpa_onnx::TakeProviderReport();
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  EXPECT_EQ(Count(report, "\"outcome\""), 1u) << report;
}

TEST(DiarizationProviderInit, AnUnknownProviderIsAProviderFailureWithoutACpuAttempt) {
  sherpa_onnx::ClearProviderReport();
  SortformerStreamingModel model;
  StreamingDiarizerConfig config;
  config.model_path = "/nonexistent/sortformer.onnx";
  config.provider = "no-such-provider";
  const Status st = model.Initialize(config);
  EXPECT_FALSE(st.ok);
  const std::string report = sherpa_onnx::TakeProviderReport();
  EXPECT_NE(report.find("\"kind\":\"provider_failed\""), std::string::npos) << report;
  EXPECT_NE(report.find("\"reason\":\"unknown_provider\""), std::string::npos) << report;
  EXPECT_EQ(Count(report, "\"outcome\""), 1u) << report;
}

}  // namespace
}  // namespace sherpaonnx::diarization
