#include <gtest/gtest.h>

#include "diarization-session.h"
#include "sherpa-onnx-diarization-wrapper.h"

// A single successful window with no between-window cancellation poll.
namespace sherpaonnx::diarization {
class PyannoteSegmentationModel::Impl {};
PyannoteSegmentationModel::PyannoteSegmentationModel() = default;
PyannoteSegmentationModel::~PyannoteSegmentationModel() = default;
DiarizationSession::DiarizationSession() = default;
DiarizationSession::~DiarizationSession() = default;
void DiarizationSession::Release() {}
bool DiarizationSession::isInitialized() const { return true; }
int32_t DiarizationSession::sampleRate() const { return 16000; }
Status DiarizationSession::Initialize(const DiarizationInitConfig&) { return {}; }
std::vector<ClusterEmbedding> DiarizationSession::getClusterEmbeddings() const { return {}; }
ProcessResult DiarizationSession::Recluster(int32_t, float, bool) { return {}; }

ProcessResult DiarizationSession::Process(const float*, int32_t, int32_t, const ProcessOptions& opts) {
  if (opts.on_progress) opts.on_progress({1.f, "segmentation", 1, 1});
  ProcessResult result;
  result.segments.push_back({});
  return result;
}

TEST(DiarizationCancel, StopDuringOnlyWindowDiscardsSuccessfulResult) {
  DiarizationWrapper wrapper;
  auto& tracker = DiarizationRuns();
  so_run::RunGuard first(tracker, "id", "a"), sibling(tracker, "id", "b");
  const float samples[2] = {};
  const auto cancelled = wrapper.processMonoSamples(
      samples, 2, 16000, false, [&](const auto&) { tracker.StopOperation("id", "a"); },
      [&] { return first.IsStopped(); });
  EXPECT_FALSE(cancelled.success);
  EXPECT_EQ(cancelled.errorCode, kErrCancelled);
  EXPECT_TRUE(cancelled.segments.empty());
  const auto success = wrapper.processMonoSamples(
      samples, 2, 16000, false, {}, [&] { return sibling.IsStopped(); });
  EXPECT_TRUE(success.success);
  EXPECT_EQ(success.segments.size(), 1u);
}
}  // namespace sherpaonnx::diarization
